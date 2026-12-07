#define _POSIX_C_SOURCE 200809L
/*
 * P2 - scenario injector.
 *
 * load_scenario(file): parse + validate the whole file first (nothing is sent
 * if one line is wrong), then replay it in real time with absolute
 * CLOCK_MONOTONIC sleeps, so lateness does not accumulate from line to line.
 *
 * Stress parameter: RATE_MULTIPLIER. The file directive RATE_MULTIPLIER=N
 * divides every offset by N; the environment variable of the same name
 * overrides it, so `RATE_MULTIPLIER=4 make -C core run` replays normal.txt
 * four times faster without editing any file.
 */
#include "events.h"
#include "events_internal.h"
#include "../common/log.h"
#include "../common/util.h"
#include "../network/net.h"

#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LINE_CAPACITY 512
#define WAIT_SLICE_US 50000LL        /* watchdog runs at least every 50 ms while waiting */
#define FLUSH_POLL_US 10000LL

static atomic_int next_message_id = ATOMIC_VAR_INIT(1);

int events_next_id(void)
{
  return atomic_fetch_add(&next_message_id, 1);
}

/* ---------------------------------------------------------------- parsing */

int event_type_parse(const char *text, event_type_t *type)
{
  if (text == NULL || type == NULL) return -EINVAL;
  if (strcmp(text, "DELAY") == 0) *type = EV_FLIGHT_DELAY;
  else if (strcmp(text, "GATE_FAILURE") == 0) *type = EV_GATE_FAILURE;
  else if (strcmp(text, "QUEUE_SPIKE") == 0) *type = EV_QUEUE_SPIKE;
  else if (strcmp(text, "AI_RESULT") == 0) *type = EV_AI_RESULT;
  else if (strcmp(text, "DECISION") == 0) *type = EV_DECISION;
  else return -EINVAL;
  return 0;
}

const char *event_type_token(event_type_t type)
{
  switch (type) {
    case EV_FLIGHT_DELAY: return "DELAY";
    case EV_GATE_FAILURE: return "GATE_FAILURE";
    case EV_QUEUE_SPIKE: return "QUEUE_SPIKE";
    case EV_AI_RESULT: return "AI_RESULT";
    case EV_DECISION: return "DECISION";
    default: return "UNKNOWN";
  }
}

static char *trim(char *text)
{
  char *end;
  while (*text != '\0' && isspace((unsigned char)*text)) text++;
  end = text + strlen(text);
  while (end > text && isspace((unsigned char)end[-1])) end--;
  *end = '\0';
  return text;
}

static int parse_long_long(const char *text, long long minimum, long long maximum, long long *value)
{
  char *end;
  long long parsed;
  if (*text == '\0') return -EINVAL;
  errno = 0;
  parsed = strtoll(text, &end, 10);
  if (errno != 0 || *end != '\0' || parsed < minimum || parsed > maximum) return -EINVAL;
  *value = parsed;
  return 0;
}

static int parse_double(const char *text, double minimum, double maximum, double *value)
{
  char *end;
  double parsed;
  if (*text == '\0') return -EINVAL;
  errno = 0;
  parsed = strtod(text, &end);
  if (errno != 0 || *end != '\0' || !(parsed >= minimum && parsed <= maximum)) return -EINVAL;
  *value = parsed;
  return 0;
}

static int valid_flight(const char *flight)
{
  size_t length = strlen(flight);
  size_t index;
  if (length == 0 || length >= sizeof(((message_t *)0)->flight)) return 0;
  for (index = 0; index < length; index++) {
    if (!isalnum((unsigned char)flight[index])) return 0;
  }
  return 1;
}

/* Per-type value rules. */
static int valid_value(event_type_t type, const char *value)
{
  long long integer;
  double real;
  size_t index;
  switch (type) {
    case EV_FLIGHT_DELAY:          /* minutes */
      return parse_long_long(value, 0, 1440, &integer) == 0;
    case EV_QUEUE_SPIKE:           /* people in the queue */
      return parse_long_long(value, 0, 100000, &integer) == 0;
    case EV_GATE_FAILURE:          /* gate name: G followed by 1-3 digits */
      if (value[0] != 'G' || strlen(value) < 2 || strlen(value) > 4) return 0;
      for (index = 1; value[index] != '\0'; index++) {
        if (!isdigit((unsigned char)value[index])) return 0;
      }
      return 1;
    case EV_AI_RESULT:             /* risk in [0,1] */
      return parse_double(value, 0.0, 1.0, &real) == 0;
    case EV_DECISION:              /* short free text */
      return value[0] != '\0';
    default:
      return 0;
  }
}

static int scenario_push(scenario_t *scenario, const scenario_event_t *event)
{
  if (scenario->count == scenario->capacity) {
    size_t capacity = scenario->capacity == 0 ? 32 : scenario->capacity * 2;
    scenario_event_t *grown = realloc(scenario->events, capacity * sizeof(*grown));
    if (grown == NULL) return -ENOMEM;
    scenario->events = grown;
    scenario->capacity = capacity;
  }
  scenario->events[scenario->count++] = *event;
  return 0;
}

void scenario_free(scenario_t *scenario)
{
  if (scenario == NULL) return;
  free(scenario->events);
  memset(scenario, 0, sizeof(*scenario));
}

#define PARSE_FAIL(code, ...)                                   \
  do {                                                          \
    if (error != NULL && error_size > 0) {                      \
      snprintf(error, error_size, __VA_ARGS__);                 \
    }                                                           \
    result = (code);                                            \
    goto done;                                                  \
  } while (0)

int scenario_parse(const char *path, scenario_t *scenario, char *error, size_t error_size)
{
  FILE *file;
  char line[LINE_CAPACITY];
  int line_number = 0;
  int result = 0;
  int directive_seen = 0;
  long long previous_t_ms = -1;

  if (path == NULL || scenario == NULL) return -EINVAL;
  memset(scenario, 0, sizeof(*scenario));
  scenario->file_rate = 1.0;
  if (error != NULL && error_size > 0) error[0] = '\0';

  file = fopen(path, "r");
  if (file == NULL) {
    int code = errno;
    if (error != NULL && error_size > 0) snprintf(error, error_size, "%s: %s", path, strerror(code));
    return -code;
  }

  while (fgets(line, sizeof(line), file) != NULL) {
    char *cursor;
    char *fields[4];
    char *separator;
    int index;
    scenario_event_t event;

    line_number++;
    if (strchr(line, '\n') == NULL && !feof(file)) {
      PARSE_FAIL(-EINVAL, "%s:%d: line longer than %d characters", path, line_number, LINE_CAPACITY - 2);
    }
    cursor = trim(line);
    if (*cursor == '\0' || *cursor == '#') continue;

    if (strncmp(cursor, "RATE_MULTIPLIER=", 16) == 0) {
      double rate;
      if (directive_seen) PARSE_FAIL(-EINVAL, "%s:%d: RATE_MULTIPLIER given twice", path, line_number);
      if (parse_double(trim(cursor + 16), 1e-6, RATE_MULTIPLIER_MAX, &rate) != 0 || rate <= 0.0) {
        PARSE_FAIL(-EINVAL, "%s:%d: RATE_MULTIPLIER must be a number in (0, %.0f]", path, line_number,
                   RATE_MULTIPLIER_MAX);
      }
      scenario->file_rate = rate;
      directive_seen = 1;
      continue;
    }

    /* Exactly four ';'-separated fields: t_ms;type;flight;value */
    fields[0] = cursor;
    for (index = 1; index < 4; index++) {
      separator = strchr(fields[index - 1], ';');
      if (separator == NULL) {
        PARSE_FAIL(-EINVAL, "%s:%d: expected t_ms;type;flight;value", path, line_number);
      }
      *separator = '\0';
      fields[index] = separator + 1;
    }
    if (strchr(fields[3], ';') != NULL) {
      PARSE_FAIL(-EINVAL, "%s:%d: too many fields (expected 4)", path, line_number);
    }
    for (index = 0; index < 4; index++) fields[index] = trim(fields[index]);

    memset(&event, 0, sizeof(event));
    event.line = line_number;
    if (parse_long_long(fields[0], 0, 365LL * 24 * 3600 * 1000, &event.t_ms) != 0) {
      PARSE_FAIL(-EINVAL, "%s:%d: bad t_ms '%s'", path, line_number, fields[0]);
    }
    if (event.t_ms < previous_t_ms) {
      PARSE_FAIL(-EINVAL, "%s:%d: t_ms %lld is before the previous line (%lld); times must be ascending",
                 path, line_number, event.t_ms, previous_t_ms);
    }
    if (event_type_parse(fields[1], &event.type) != 0) {
      PARSE_FAIL(-EINVAL, "%s:%d: unknown type '%s' (DELAY, GATE_FAILURE, QUEUE_SPIKE, AI_RESULT, DECISION)",
                 path, line_number, fields[1]);
    }
    if (!valid_flight(fields[2])) {
      PARSE_FAIL(-EINVAL, "%s:%d: bad flight '%s' (1-7 letters/digits)", path, line_number, fields[2]);
    }
    if (strlen(fields[3]) >= sizeof(event.value) || !valid_value(event.type, fields[3])) {
      PARSE_FAIL(-EINVAL, "%s:%d: bad value '%s' for %s", path, line_number, fields[3], fields[1]);
    }
    snprintf(event.flight, sizeof(event.flight), "%s", fields[2]);
    snprintf(event.value, sizeof(event.value), "%s", fields[3]);
    previous_t_ms = event.t_ms;
    if (scenario_push(scenario, &event) != 0) PARSE_FAIL(-ENOMEM, "%s: out of memory", path);
  }
  if (ferror(file)) PARSE_FAIL(-EIO, "%s: read error", path);
  if (scenario->count == 0) PARSE_FAIL(-EINVAL, "%s: no events", path);

done:
  fclose(file);
  if (result != 0) scenario_free(scenario);
  return result;
}

int rate_multiplier_resolve(double file_rate, double *rate, int *from_env)
{
  const char *text = getenv("RATE_MULTIPLIER");
  if (rate == NULL) return -EINVAL;
  if (from_env != NULL) *from_env = 0;
  if (text != NULL && *text != '\0') {
    char copy[64];
    double parsed;
    snprintf(copy, sizeof(copy), "%s", text);
    if (parse_double(trim(copy), 1e-6, RATE_MULTIPLIER_MAX, &parsed) != 0 || parsed <= 0.0) return -EINVAL;
    *rate = parsed;
    if (from_env != NULL) *from_env = 1;
    return 0;
  }
  *rate = file_rate > 0.0 ? file_rate : 1.0;
  return 0;
}

/* ---------------------------------------------------------------- inject */

int inject(const message_t *event)
{
  int log_result;
  int send_result;
  if (event == NULL) return -EINVAL;
  /* Logging problems must not drop a real-time event: always send, then
   * report the first error. */
  log_result = log_event(NODE_FLIGHTS_A, event);
  send_result = send_msg(NODE_DECISION_C, event);
  return send_result != 0 ? send_result : log_result;
}

/* ---------------------------------------------------------------- replay */

static void sleep_until_us(long long target_us)
{
  struct timespec target;
  target.tv_sec = (time_t)(target_us / 1000000LL);
  target.tv_nsec = (long)(target_us % 1000000LL) * 1000L;
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target, NULL) == EINTR) {
  }
}

/* Sleeps until target in slices, running the watchdog between slices. */
static void wait_until_with_watchdog(long long target_us)
{
  for (;;) {
    long long now = now_us();
    long long next;
    if (now >= target_us) return;
    next = now + WAIT_SLICE_US;
    if (next > target_us) next = target_us;
    sleep_until_us(next);
    (void)monitors_watchdog(now_us(), 0);
  }
}

static void fill_message(message_t *event, const scenario_event_t *line, const char *stage)
{
  memset(event, 0, sizeof(*event));
  event->id = events_next_id();
  event->type = line->type;
  snprintf(event->origin, sizeof(event->origin), "%s", line->type == EV_AI_RESULT ? "AI" : "FLIGHTS");
  snprintf(event->flight, sizeof(event->flight), "%s", line->flight);
  event->timestamp_us = now_us();
  snprintf(event->payload, sizeof(event->payload), "value=%s;stage=%s;t_ms=%lld", line->value, stage, line->t_ms);
}

static int replay_one(const scenario_event_t *line)
{
  message_t event;
  if (line->type == EV_FLIGHT_DELAY || line->type == EV_QUEUE_SPIKE) {
    /* Sensor reading: logged, then left to T1 / T2 to detect. */
    monitor_kind_t kind = line->type == EV_FLIGHT_DELAY ? MON_FLIGHT : MON_QUEUE;
    fill_message(&event, line, "sensor");
    (void)log_event(NODE_FLIGHTS_A, &event);
    return monitors_sensor_update(kind, line->flight, atoi(line->value), now_us());
  }
  /* Pushed alarm (equipment failure, external result): sent immediately. */
  fill_message(&event, line, "direct");
  return inject(&event);
}

static void scenario_basename(const char *path, char *out, size_t capacity)
{
  const char *base = path;
  const char *cursor;
  char *dot;
  for (cursor = path; *cursor != '\0'; cursor++) {
    if (*cursor == '/' || *cursor == '\\') base = cursor + 1;
  }
  snprintf(out, capacity, "%s", base);
  dot = strrchr(out, '.');
  if (dot != NULL) *dot = '\0';
}

static double mean_ms(long long sum_us, long long count)
{
  return count > 0 ? (double)sum_us / (double)count / 1000.0 : 0.0;
}

static void append_summary_csv(const char *name, double rate, const events_stats_t *stats,
                               long long duration_us)
{
  const char *path = getenv("EVENTS_SUMMARY_FILE");
  FILE *file;
  long long events = stats->replayed;
  if (path == NULL || *path == '\0') path = "results/event_summary.csv";
  file = fopen(path, "a+");
  if (file == NULL) {
    fprintf(stderr, "[P2] warning: cannot write %s\n", path);
    return;
  }
  if (fseek(file, 0, SEEK_END) == 0 && ftell(file) == 0) {
    fputs("scenario,rate_multiplier,events,duration_ms,event_rate_per_s,lateness_mean_us,lateness_max_us,"
          "flight_readings,flight_raised,flight_detect_mean_us,flight_detect_max_us,"
          "queue_readings,queue_raised,queue_detect_mean_us,queue_detect_max_us,"
          "coalesced,by_watchdog,direct_events,send_failures\n", file);
  }
  fprintf(file, "%s,%.3f,%lld,%.3f,%.4f,%.1f,%lld,%lld,%lld,%.1f,%lld,%lld,%lld,%.1f,%lld,%lld,%lld,%lld,%lld\n",
          name, rate, events, (double)duration_us / 1000.0,
          duration_us > 0 ? (double)events * 1e6 / (double)duration_us : 0.0,
          events > 0 ? (double)stats->lateness_sum_us / (double)events : 0.0, stats->lateness_max_us,
          stats->readings[MON_FLIGHT], stats->raised[MON_FLIGHT],
          stats->detections[MON_FLIGHT] > 0 ? (double)stats->detect_sum_us[MON_FLIGHT] / (double)stats->detections[MON_FLIGHT] : 0.0,
          stats->detect_max_us[MON_FLIGHT],
          stats->readings[MON_QUEUE], stats->raised[MON_QUEUE],
          stats->detections[MON_QUEUE] > 0 ? (double)stats->detect_sum_us[MON_QUEUE] / (double)stats->detections[MON_QUEUE] : 0.0,
          stats->detect_max_us[MON_QUEUE],
          stats->coalesced[MON_FLIGHT] + stats->coalesced[MON_QUEUE],
          stats->by_watchdog[MON_FLIGHT] + stats->by_watchdog[MON_QUEUE],
          stats->direct_events, stats->send_failures);
  fclose(file);
}

static void print_summary(const char *name, double rate, int rate_from_env, const events_stats_t *stats,
                          long long duration_us)
{
  static const char *labels[2] = {"T1_flight", "T2_queue"};
  int kind;
  printf("[P2] replay done: scenario=%s rate=x%.2f (%s) events=%lld duration=%.3f s event_rate=%.3f ev/s\n",
         name, rate, rate_from_env ? "env RATE_MULTIPLIER" : "file", stats->replayed,
         (double)duration_us / 1e6, duration_us > 0 ? (double)stats->replayed * 1e6 / (double)duration_us : 0.0);
  printf("[P2] injector lateness: mean=%.3f ms max=%.3f ms\n",
         mean_ms(stats->lateness_sum_us, stats->replayed), (double)stats->lateness_max_us / 1000.0);
  for (kind = 0; kind < 2; kind++) {
    printf("[P2] %s: readings=%lld raised=%lld below_threshold=%lld suppressed=%lld coalesced=%lld "
           "watchdog=%lld detection mean=%.3f ms max=%.3f ms\n",
           labels[kind], stats->readings[kind], stats->raised[kind], stats->below_threshold[kind],
           stats->suppressed[kind], stats->coalesced[kind], stats->by_watchdog[kind],
           mean_ms(stats->detect_sum_us[kind], stats->detections[kind]),
           (double)stats->detect_max_us[kind] / 1000.0);
  }
  printf("[P2] direct events=%lld send_failures=%lld thresholds: delay>=%d min, queue>=%d people\n",
         stats->direct_events, stats->send_failures, stats->delay_threshold_min, stats->queue_threshold);
  (void)fflush(stdout);
}

int load_scenario(const char *file_name)
{
  scenario_t scenario;
  char error[256];
  char name[64];
  char detection_path[256];
  const char *configured_path;
  double rate;
  int rate_from_env;
  int result;
  int first_error = 0;
  long long start_us;
  long long end_us;
  long long flush_deadline;
  size_t index;
  events_stats_t stats;

  if (file_name == NULL) return -EINVAL;
  result = scenario_parse(file_name, &scenario, error, sizeof(error));
  if (result != 0) {
    fprintf(stderr, "[P2] scenario rejected: %s\n", error);
    return result;
  }
  result = rate_multiplier_resolve(scenario.file_rate, &rate, &rate_from_env);
  if (result != 0) {
    fprintf(stderr, "[P2] RATE_MULTIPLIER must be a number in (0, %.0f]\n", RATE_MULTIPLIER_MAX);
    scenario_free(&scenario);
    return result;
  }

  scenario_basename(file_name, name, sizeof(name));
  monitors_reset();
  printf("[P2] scenario %s: %zu events, rate x%.2f (%s), span %.3f s\n", name, scenario.count, rate,
         rate_from_env ? "env RATE_MULTIPLIER" : "file",
         (double)scenario.events[scenario.count - 1].t_ms / 1000.0 / rate);
  (void)fflush(stdout);

  start_us = now_us();
  for (index = 0; index < scenario.count; index++) {
    const scenario_event_t *line = &scenario.events[index];
    long long target_us = start_us + (long long)((double)line->t_ms * 1000.0 / rate);
    long long released_us;
    int direct = line->type != EV_FLIGHT_DELAY && line->type != EV_QUEUE_SPIKE;
    wait_until_with_watchdog(target_us);
    released_us = now_us();
    result = replay_one(line);
    events_stats_note_replay(released_us - target_us, direct, result != 0);
    if (result != 0) {
      fprintf(stderr, "[P2] line %d (%s %s): send failed: %d\n", line->line, event_type_token(line->type),
              line->flight, result);
      if (first_error == 0) first_error = result;
    }
  }

  /* Let T1/T2 detect the last readings before the caller stops the system;
   * the watchdog covers the case where they are not running. */
  flush_deadline = now_us() + WATCHDOG_PERIODS * QUEUE_MONITOR_PERIOD_US + QUEUE_MONITOR_PERIOD_US;
  while (monitors_pending() > 0 && now_us() < flush_deadline) {
    sleep_until_us(now_us() + FLUSH_POLL_US);
    (void)monitors_watchdog(now_us(), 0);
  }
  (void)monitors_watchdog(now_us(), 1);
  end_us = now_us();

  events_stats_get(&stats);
  configured_path = getenv("EVENTS_METRICS_FILE");
  if (configured_path != NULL && *configured_path != '\0') {
    snprintf(detection_path, sizeof(detection_path), "%s", configured_path);
  } else {
    snprintf(detection_path, sizeof(detection_path), "results/event_detection_%s.csv", name);
  }
  if (events_write_detection_csv(detection_path) != 0) {
    fprintf(stderr, "[P2] warning: cannot write %s\n", detection_path);
  }
  append_summary_csv(name, rate, &stats, end_us - start_us);
  print_summary(name, rate, rate_from_env, &stats, end_us - start_us);
  if (stats.send_failures > 0 && first_error == 0) first_error = -EAGAIN;

  scenario_free(&scenario);
  return first_error;
}
