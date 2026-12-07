#define _POSIX_C_SOURCE 200809L
#include "resources.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define THREADS 8
#define ITERATIONS 20000
#define BUS_TIMEOUT_MS 20

typedef struct {
  int id;
  long long calls;
  long long successes;
  long long no_space;
  long long other_errors;
  long long bus_ok;
  long long bus_timeouts;
  long long bus_other;
  long long reserve_total_us;
  long long reserve_max_us;
  long long bus_total_us;
  long long bus_max_us;
} worker_t;

static worker_t workers[THREADS];

static long long monotonic_us(void)
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

static void ensure_results_dir(void)
{
  struct stat st;
  if (stat("results", &st) != 0) (void)mkdir("results", 0755);
}

static void *worker(void *arg)
{
  worker_t *w = (worker_t *)arg;
  int iteration;
  char flight[16];
  char gate[16];
  struct timespec deadline;

  for (iteration = 0; iteration < ITERATIONS; iteration++) {
    long long start;
    long long end;
    int result;

    /* Distinct names on each pass keep the idempotency shortcut from hiding
       the allocation work; releases free the gate again immediately. */
    snprintf(flight, sizeof(flight), "B%02d", iteration % 40);
    start = monotonic_us();
    result = reserve_gate(flight, gate, sizeof(gate));
    end = monotonic_us();
    w->calls++;
    w->reserve_total_us += end - start;
    if (end - start > w->reserve_max_us) w->reserve_max_us = end - start;
    if (result == 0) {
      w->successes++;
      (void)release_gate(gate);
    } else if (result == -ENOSPC) {
      w->no_space++;
    } else {
      w->other_errors++;
    }

    if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0) {
      w->bus_other++;
      continue;
    }
    deadline.tv_sec += BUS_TIMEOUT_MS / 1000;
    deadline.tv_nsec += (long)(BUS_TIMEOUT_MS % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
      deadline.tv_sec++;
      deadline.tv_nsec -= 1000000000L;
    }
    start = monotonic_us();
    result = acquire_bus_timed(&deadline);
    end = monotonic_us();
    w->bus_total_us += end - start;
    if (end - start > w->bus_max_us) w->bus_max_us = end - start;
    if (result == 0) {
      w->bus_ok++;
      (void)release_bus();
    } else if (result == -ETIMEDOUT) {
      w->bus_timeouts++;
    } else {
      w->bus_other++;
    }
  }
  return NULL;
}

int main(void)
{
  pthread_t threads[THREADS];
  resource_stats_t stats;
  worker_t total;
  long long calls = 0;
  long long reserve_total_us = 0;
  long long bus_total_us = 0;
  long long reserve_max_us = 0;
  long long bus_max_us = 0;
  FILE *file;
  int index;

  ensure_results_dir();
  resource_stats_reset();
  memset(&total, 0, sizeof(total));
  for (index = 0; index < THREADS; index++) {
    workers[index].id = index;
    if (pthread_create(&threads[index], NULL, worker, &workers[index]) != 0) {
      fprintf(stderr, "pthread_create failed\n");
      return 1;
    }
  }
  for (index = 0; index < THREADS; index++) pthread_join(threads[index], NULL);

  for (index = 0; index < THREADS; index++) {
    calls += workers[index].calls;
    total.successes += workers[index].successes;
    total.no_space += workers[index].no_space;
    total.other_errors += workers[index].other_errors;
    total.bus_ok += workers[index].bus_ok;
    total.bus_timeouts += workers[index].bus_timeouts;
    total.bus_other += workers[index].bus_other;
    reserve_total_us += workers[index].reserve_total_us;
    bus_total_us += workers[index].bus_total_us;
    if (workers[index].reserve_max_us > reserve_max_us) {
      reserve_max_us = workers[index].reserve_max_us;
    }
    if (workers[index].bus_max_us > bus_max_us) bus_max_us = workers[index].bus_max_us;
  }
  resource_stats(&stats);

  printf("threads=%d iterations=%d calls=%lld\n", THREADS, ITERATIONS, calls);
  printf("gate: ok=%lld ENOSPC=%lld other=%lld | wait mean=%.3f us max=%lld us (n=%lld)\n",
         total.successes, total.no_space, total.other_errors,
         stats.gate_wait_samples ? (double)stats.gate_wait_total_us / stats.gate_wait_samples : 0.0,
         stats.gate_wait_max_us, stats.gate_wait_samples);
  printf("bus:  ok=%lld timeout=%lld other=%lld | wait mean=%.3f us max=%lld us (n=%lld)\n",
         total.bus_ok, total.bus_timeouts, total.bus_other,
         stats.bus_wait_samples ? (double)stats.bus_wait_total_us / stats.bus_wait_samples : 0.0,
         stats.bus_wait_max_us, stats.bus_wait_samples);
  printf("reserve call: mean=%.3f us max=%lld us\n",
         calls ? (double)reserve_total_us / calls : 0.0, reserve_max_us);

  file = fopen("results/resource_lock_wait.csv", "a+");
  if (file != NULL) {
    if (fseek(file, 0, SEEK_END) == 0 && ftell(file) == 0) {
      fputs("threads,iterations,calls,gate_ok,gate_enospc,gate_other,bus_ok,bus_timeout,bus_other,"
            "gate_wait_mean_us,gate_wait_max_us,gate_wait_samples,bus_wait_mean_us,bus_wait_max_us,"
            "bus_wait_samples,reserve_call_mean_us,reserve_call_max_us\n", file);
    }
    fprintf(file, "%d,%d,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%.3f,%lld,%lld,%.3f,%lld,%lld,%.3f,%lld\n",
            THREADS, ITERATIONS, calls, total.successes, total.no_space, total.other_errors,
            total.bus_ok, total.bus_timeouts, total.bus_other,
            stats.gate_wait_samples ? (double)stats.gate_wait_total_us / stats.gate_wait_samples : 0.0,
            stats.gate_wait_max_us, stats.gate_wait_samples,
            stats.bus_wait_samples ? (double)stats.bus_wait_total_us / stats.bus_wait_samples : 0.0,
            stats.bus_wait_max_us, stats.bus_wait_samples,
            calls ? (double)reserve_total_us / calls : 0.0, reserve_max_us);
    fclose(file);
  } else {
    fprintf(stderr, "warning: cannot write results/resource_lock_wait.csv\n");
  }
  return 0;
}
