#define _POSIX_C_SOURCE 200809L
/*
 * P2 benchmark: event rate vs detection delay.
 *
 * Replays one scenario at several rate multipliers with T1 (100 ms) and
 * T2 (500 ms) in their own periodic threads and a consumer thread standing
 * in for the decision node. One row per multiplier is appended to
 * results/event_rate_bench.csv (same columns as event_summary.csv).
 *
 * Usage (from the repository root):
 *   ./events/build/events_bench [scenario] [multiplier ...]
 *   default: events/scenarios/rush_hour.txt 1 2 4 8 16
 */
#include "events.h"
#include "events_internal.h"
#include "../network/net.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define STOP_ID (-1)

static volatile int running = 1;
static long long consumed;

typedef struct {
  void (*job)(void);
  long period_ns;
} periodic_t;

static void *periodic_thread(void *argument)
{
  const periodic_t *task = argument;
  struct timespec next;
  clock_gettime(CLOCK_MONOTONIC, &next);
  while (running) {
    task->job();
    next.tv_nsec += task->period_ns;
    while (next.tv_nsec >= 1000000000L) {
      next.tv_nsec -= 1000000000L;
      next.tv_sec++;
    }
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
  }
  return NULL;
}

static void *consumer_thread(void *unused)
{
  (void)unused;
  for (;;) {
    message_t message;
    if (recv_msg(NODE_DECISION_C, &message) != 0 || message.id == STOP_ID) break;
    consumed++;
  }
  return NULL;
}

int main(int argc, char **argv)
{
  static const char *default_rates[] = {"1", "2", "4", "8", "16"};
  static periodic_t t1 = {flight_monitor, 100000000L};
  static periodic_t t2 = {queue_monitor, 500000000L};
  const char *scenario = argc > 1 ? argv[1] : "events/scenarios/rush_hour.txt";
  const char *const *rates = argc > 2 ? (const char *const *)&argv[2] : default_rates;
  int rate_count = argc > 2 ? argc - 2 : (int)(sizeof(default_rates) / sizeof(default_rates[0]));
  const char *output = "results/event_rate_bench.csv";
  pthread_t threads[3];
  message_t stop;
  int index;
  int failures = 0;

  remove(output);
  setenv("EVENTS_SUMMARY_FILE", output, 1);
  setenv("EVENTS_METRICS_FILE", "results/event_detection_bench.csv", 1);
  pthread_create(&threads[0], NULL, periodic_thread, &t1);
  pthread_create(&threads[1], NULL, periodic_thread, &t2);
  pthread_create(&threads[2], NULL, consumer_thread, NULL);

  for (index = 0; index < rate_count; index++) {
    setenv("RATE_MULTIPLIER", rates[index], 1);
    printf("=== %s at x%s\n", scenario, rates[index]);
    if (load_scenario(scenario) != 0) failures++;
  }

  running = 0;
  memset(&stop, 0, sizeof(stop));
  stop.id = STOP_ID;
  (void)send_msg(NODE_DECISION_C, &stop);
  for (index = 0; index < 3; index++) pthread_join(threads[index], NULL);
  printf("events_bench: %d run(s), %lld events consumed, results in %s\n", rate_count, consumed, output);
  return failures == 0 ? 0 : 1;
}
