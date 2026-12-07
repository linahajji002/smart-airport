#define _POSIX_C_SOURCE 200809L
/*
 * P2 standalone tests: parser validation, rate multiplier, T1/T2 threshold
 * rules, and a full replay with and without monitor threads.
 * Run from the repository root: make -C events run-test
 */
#include "events.h"
#include "events_internal.h"
#include "../common/util.h"
#include "../network/net.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define STOP_ID (-1)
#define MAX_DRAINED 256

static int failures;
static int checks;

#define CHECK(condition, ...)                       \
  do {                                              \
    checks++;                                       \
    if (!(condition)) {                             \
      failures++;                                   \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
      printf(__VA_ARGS__);                          \
      printf("\n");                                 \
    }                                               \
  } while (0)

static const char *write_temp(const char *name, const char *content)
{
  static char path[256];
  FILE *file;
  snprintf(path, sizeof(path), "/tmp/p2_test_%s.txt", name);
  file = fopen(path, "w");
  if (file == NULL) return NULL;
  fputs(content, file);
  fclose(file);
  return path;
}

/* Reads everything queued for the decision node, up to a stop marker. */
static int drain(message_t *out, int capacity)
{
  message_t stop;
  int count = 0;
  memset(&stop, 0, sizeof(stop));
  stop.id = STOP_ID;
  (void)send_msg(NODE_DECISION_C, &stop);
  for (;;) {
    message_t message;
    if (recv_msg(NODE_DECISION_C, &message) != 0 || message.id == STOP_ID) break;
    if (count < capacity) out[count] = message;
    count++;
  }
  return count;
}

static int count_type(const message_t *messages, int count, event_type_t type, const char *flight)
{
  int index;
  int found = 0;
  for (index = 0; index < count; index++) {
    if (messages[index].type == type && (flight == NULL || strcmp(messages[index].flight, flight) == 0)) found++;
  }
  return found;
}

static void test_parser(void)
{
  scenario_t scenario;
  char error[256];
  struct { const char *name; const char *content; } bad[] = {
    {"type", "0;LANDING;TU701;5\n"},
    {"fields", "0;DELAY;TU701\n"},
    {"extra", "0;DELAY;TU701;5;x\n"},
    {"order", "1000;DELAY;TU701;5\n500;DELAY;TU701;6\n"},
    {"delay", "0;DELAY;TU701;-3\n"},
    {"delay_text", "0;DELAY;TU701;abc\n"},
    {"risk", "0;AI_RESULT;TU701;1.5\n"},
    {"gate", "0;GATE_FAILURE;TU701;B7\n"},
    {"flight", "0;DELAY;TU701XYZ;5\n"},
    {"time", "-5;DELAY;TU701;5\n"},
    {"rate", "RATE_MULTIPLIER=0\n0;DELAY;TU701;5\n"},
    {"rate_twice", "RATE_MULTIPLIER=2\nRATE_MULTIPLIER=3\n0;DELAY;TU701;5\n"},
    {"empty", "# only a comment\n\n"},
  };
  size_t index;

  CHECK(scenario_parse("events/scenarios/normal.txt", &scenario, error, sizeof(error)) == 0, "normal.txt: %s", error);
  CHECK(scenario.count == 4, "normal.txt has 4 events, got %zu", scenario.count);
  CHECK(scenario.file_rate == 1.0, "normal.txt rate 1");
  CHECK(scenario.count == 4 && scenario.events[0].type == EV_FLIGHT_DELAY && scenario.events[0].t_ms == 0 &&
        strcmp(scenario.events[0].value, "20") == 0, "first normal event is DELAY TU701 20 at 0");
  CHECK(scenario.count == 4 && scenario.events[3].type == EV_AI_RESULT && scenario.events[3].t_ms == 180000,
        "last normal event is AI_RESULT at 180000");
  scenario_free(&scenario);

  CHECK(scenario_parse("events/scenarios/overload.txt", &scenario, error, sizeof(error)) == 0, "overload.txt: %s", error);
  CHECK(scenario.file_rate == 2.0, "overload.txt rate 2, got %.2f", scenario.file_rate);
  scenario_free(&scenario);

  CHECK(scenario_parse(write_temp("spaces", "# c\n  0 ; DELAY ; TU701 ; 20 \r\n\n10;QUEUE_SPIKE;TU702;5\n"),
                       &scenario, error, sizeof(error)) == 0, "spaces and CRLF accepted: %s", error);
  CHECK(scenario.count == 2 && strcmp(scenario.events[0].flight, "TU701") == 0, "trimmed fields");
  scenario_free(&scenario);

  for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
    int result = scenario_parse(write_temp(bad[index].name, bad[index].content), &scenario, error, sizeof(error));
    CHECK(result != 0, "bad scenario '%s' must be rejected", bad[index].name);
    CHECK(result == 0 || strstr(error, "p2_test_") != NULL, "error names the file: %s", error);
  }
  CHECK(scenario_parse("/tmp/p2_missing_file.txt", &scenario, error, sizeof(error)) != 0, "missing file rejected");
}

static void test_rate(void)
{
  double rate;
  int from_env;
  unsetenv("RATE_MULTIPLIER");
  CHECK(rate_multiplier_resolve(2.0, &rate, &from_env) == 0 && rate == 2.0 && !from_env, "file rate used");
  setenv("RATE_MULTIPLIER", "4", 1);
  CHECK(rate_multiplier_resolve(2.0, &rate, &from_env) == 0 && rate == 4.0 && from_env, "env overrides file");
  setenv("RATE_MULTIPLIER", "1.5", 1);
  CHECK(rate_multiplier_resolve(1.0, &rate, &from_env) == 0 && rate == 1.5, "decimal rate accepted");
  setenv("RATE_MULTIPLIER", "zero", 1);
  CHECK(rate_multiplier_resolve(1.0, &rate, &from_env) != 0, "bad env rate rejected");
  setenv("RATE_MULTIPLIER", "0", 1);
  CHECK(rate_multiplier_resolve(1.0, &rate, &from_env) != 0, "zero env rate rejected");
  unsetenv("RATE_MULTIPLIER");
}

static void test_flight_monitor(void)
{
  message_t out[MAX_DRAINED];
  events_stats_t stats;
  int count;
  long long t = now_us();

  unsetenv("DELAY_THRESHOLD_MIN");
  monitors_reset();
  (void)drain(out, MAX_DRAINED);

  monitors_sensor_update(MON_FLIGHT, "TU702", 5, t);
  flight_monitor();
  count = drain(out, MAX_DRAINED);
  CHECK(count == 0, "TU702 delay 5 < 10 not raised (got %d)", count);

  monitors_sensor_update(MON_FLIGHT, "TU701", 20, t);
  flight_monitor();
  count = drain(out, MAX_DRAINED);
  CHECK(count == 1 && out[0].type == EV_FLIGHT_DELAY && strcmp(out[0].flight, "TU701") == 0 &&
        strstr(out[0].payload, "value=20;") != NULL, "TU701 delay 20 raised once");

  flight_monitor();
  monitors_sensor_update(MON_FLIGHT, "TU701", 20, t);
  flight_monitor();
  CHECK(drain(out, MAX_DRAINED) == 0, "same delay 20 again is suppressed");

  monitors_sensor_update(MON_FLIGHT, "TU701", 22, t);
  monitors_sensor_update(MON_FLIGHT, "TU701", 25, t);   /* overwrites 22 before the scan */
  flight_monitor();
  count = drain(out, MAX_DRAINED);
  CHECK(count == 1 && strstr(out[0].payload, "value=25;") != NULL && strstr(out[0].payload, "coalesced=1") != NULL,
        "escalation 25 raised, 22 counted as coalesced");

  monitors_sensor_update(MON_FLIGHT, "TU701", 0, t);
  flight_monitor();
  monitors_sensor_update(MON_FLIGHT, "TU701", 25, t);
  flight_monitor();
  CHECK(drain(out, MAX_DRAINED) == 1, "delay back to 0 then 25 is raised again");

  events_stats_get(&stats);
  CHECK(stats.readings[MON_FLIGHT] == 7, "7 flight readings, got %lld", stats.readings[MON_FLIGHT]);
  CHECK(stats.raised[MON_FLIGHT] == 3, "3 raised, got %lld", stats.raised[MON_FLIGHT]);
  CHECK(stats.coalesced[MON_FLIGHT] == 1, "1 coalesced, got %lld", stats.coalesced[MON_FLIGHT]);

  setenv("DELAY_THRESHOLD_MIN", "3", 1);
  monitors_reset();
  monitors_sensor_update(MON_FLIGHT, "TU702", 5, t);
  flight_monitor();
  CHECK(drain(out, MAX_DRAINED) == 1, "DELAY_THRESHOLD_MIN=3 makes TU702 delay 5 visible");
  unsetenv("DELAY_THRESHOLD_MIN");
}

static void test_queue_monitor(void)
{
  static const struct { int people; int raised; const char *why; } steps[] = {
    {60, 0, "60 below threshold"},
    {120, 1, "120 rising edge"},
    {130, 0, "130 suppressed (+10)"},
    {150, 1, "150 escalation (+30)"},
    {90, 0, "90 below but not re-armed (>= 80)"},
    {110, 0, "110 suppressed: not re-armed and < 150 + 25"},
    {70, 0, "70 re-arms"},
    {105, 1, "105 raised after re-arm"},
  };
  message_t out[MAX_DRAINED];
  size_t index;
  long long t = now_us();

  unsetenv("QUEUE_THRESHOLD");
  monitors_reset();
  (void)drain(out, MAX_DRAINED);
  for (index = 0; index < sizeof(steps) / sizeof(steps[0]); index++) {
    int count;
    monitors_sensor_update(MON_QUEUE, "TU701", steps[index].people, t);
    queue_monitor();
    count = drain(out, MAX_DRAINED);
    CHECK(count == steps[index].raised, "queue %s: expected %d event(s), got %d", steps[index].why,
          steps[index].raised, count);
    CHECK(count == 0 || out[0].type == EV_QUEUE_SPIKE, "queue event type is QUEUE_SPIKE");
  }
  monitors_sensor_update(MON_QUEUE, "TU702", 200, t);
  flight_monitor();
  CHECK(drain(out, MAX_DRAINED) == 0, "T1 does not read the queue table");
}

static void test_watchdog(void)
{
  message_t out[MAX_DRAINED];
  long long t = now_us();
  monitors_reset();
  (void)drain(out, MAX_DRAINED);
  monitors_sensor_update(MON_FLIGHT, "TU701", 20, t);
  CHECK(monitors_watchdog(t + 1000, 0) == 1, "fresh reading left to T1");
  CHECK(monitors_watchdog(t + WATCHDOG_PERIODS * FLIGHT_MONITOR_PERIOD_US, 0) == 0, "stale reading taken by watchdog");
  CHECK(drain(out, MAX_DRAINED) == 1 && strstr(out[0].payload, "monitor=watchdog") != NULL, "watchdog sent it");
}

static volatile int monitors_running;

static void sleep_until(struct timespec *next, long period_ns)
{
  next->tv_nsec += period_ns;
  while (next->tv_nsec >= 1000000000L) {
    next->tv_nsec -= 1000000000L;
    next->tv_sec++;
  }
  clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, next, NULL);
}

/* Minimal periodic loop standing in for core/rt start_periodic. */
static void *monitor_thread(void *unused)
{
  struct timespec next;
  int tick = 0;
  (void)unused;
  clock_gettime(CLOCK_MONOTONIC, &next);
  while (monitors_running) {
    flight_monitor();
    if (tick % 5 == 0) queue_monitor();
    tick++;
    sleep_until(&next, 100000000L);
  }
  return NULL;
}

static void test_replay(int with_monitors)
{
  message_t out[MAX_DRAINED];
  events_stats_t stats;
  pthread_t thread;
  int count;
  long long start;
  long long elapsed;
  const char *path = write_temp("replay",
      "RATE_MULTIPLIER=10\n"
      "0;DELAY;TU701;20\n"
      "2000;GATE_FAILURE;TU701;G12\n"
      "4000;QUEUE_SPIKE;TU701;120\n"
      "6000;AI_RESULT;TU701;0.87\n");

  unsetenv("RATE_MULTIPLIER");
  setenv("EVENTS_METRICS_FILE", "/tmp/p2_test_detection.csv", 1);
  setenv("EVENTS_SUMMARY_FILE", "/tmp/p2_test_summary.csv", 1);
  (void)drain(out, MAX_DRAINED);
  if (with_monitors) {
    monitors_running = 1;
    pthread_create(&thread, NULL, monitor_thread, NULL);
  }
  start = now_us();
  CHECK(load_scenario(path) == 0, "replay returns 0");
  elapsed = now_us() - start;
  count = drain(out, MAX_DRAINED);
  events_stats_get(&stats);
  CHECK(count == 4, "replay (%s): 4 events reach the decision node, got %d",
        with_monitors ? "monitors" : "watchdog", count);
  CHECK(count_type(out, count, EV_FLIGHT_DELAY, "TU701") == 1, "one FLIGHT_DELAY");
  CHECK(count_type(out, count, EV_GATE_FAILURE, "TU701") == 1, "one GATE_FAILURE");
  CHECK(count_type(out, count, EV_QUEUE_SPIKE, "TU701") == 1, "one QUEUE_SPIKE");
  CHECK(count_type(out, count, EV_AI_RESULT, "TU701") == 1, "one AI_RESULT");
  CHECK(elapsed >= 600000 && elapsed < 2500000, "x10 replay of 6 s takes about 0.6 s (+flush), took %lld us", elapsed);
  CHECK(stats.lateness_max_us < 20000, "injector lateness < 20 ms, got %lld us", stats.lateness_max_us);
  if (with_monitors) {
    CHECK(stats.by_watchdog[MON_FLIGHT] + stats.by_watchdog[MON_QUEUE] == 0, "monitors detected everything");
    CHECK(stats.detect_max_us[MON_FLIGHT] <= FLIGHT_MONITOR_PERIOD_US + 20000, "T1 detection <= T + 20 ms (%lld us)",
          stats.detect_max_us[MON_FLIGHT]);
    CHECK(stats.detect_max_us[MON_QUEUE] <= QUEUE_MONITOR_PERIOD_US + 20000, "T2 detection <= T + 20 ms (%lld us)",
          stats.detect_max_us[MON_QUEUE]);
  } else {
    CHECK(stats.by_watchdog[MON_FLIGHT] == 1 && stats.by_watchdog[MON_QUEUE] == 1, "watchdog detected both readings");
  }

  /* The environment parameter overrides the file directive. */
  setenv("RATE_MULTIPLIER", "60", 1);
  start = now_us();
  CHECK(load_scenario(path) == 0, "replay at x60 returns 0");
  elapsed = now_us() - start;
  CHECK(elapsed < 600000 || !with_monitors, "env RATE_MULTIPLIER=60 shortens the replay (%lld us)", elapsed);
  unsetenv("RATE_MULTIPLIER");
  if (with_monitors) {
    monitors_running = 0;
    pthread_join(thread, NULL);
  }
  (void)drain(out, MAX_DRAINED);
  unsetenv("EVENTS_METRICS_FILE");
  unsetenv("EVENTS_SUMMARY_FILE");
}

int main(void)
{
  test_parser();
  test_rate();
  test_flight_monitor();
  test_queue_monitor();
  test_watchdog();
  test_replay(0);
  test_replay(1);
  printf("events_test: %d/%d checks passed\n", checks - failures, checks);
  return failures == 0 ? 0 : 1;
}
