#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1

#include "../common/common.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef SYNC
#define SYNC 1
#endif

/* P6's logger is optional here: core/Makefile builds this file alone, while
   resources/Makefile also links common/log.c. The weak reference lets both
   builds work; the dedicated CSV below is always written as proof. */
extern int log_event(node_id_t node, const message_t *msg) __attribute__((weak));

/* This demo mirrors the allocation policy of resources.c on a single gate:
   G15 is the preferred gate for both flights, G18 is the fallback. It widens
   the check-to-take window on purpose so the unprotected race is visible. */
#define PRIMARY_GATE "G15"
#define FALLBACK_GATE "G18"

typedef struct {
  const char *flight;
  char gate[8];
  char outcome[32];
  int claimed;
  long long lock_wait_us;
} claim_t;

static claim_t claims[2] = {
  {"TU701", "", "", 0, 0},
  {"TU702", "", "", 0, 0}
};
static volatile int primary_busy;
#if SYNC
static pthread_mutex_t claim_mutex = PTHREAD_MUTEX_INITIALIZER;
#endif
static pthread_barrier_t start_barrier;
static long long demo_start_us;

static long long monotonic_us(void)
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

static void short_delay(long long microseconds)
{
  struct timespec delay;
  delay.tv_sec = microseconds / 1000000LL;
  delay.tv_nsec = (microseconds % 1000000LL) * 1000LL;
  (void)nanosleep(&delay, NULL);
}

static void ensure_results_dir(void)
{
  struct stat st;
  if (stat("results", &st) != 0) (void)mkdir("results", 0755);
}

static void append_csv(const char *path, const char *header, const char *row)
{
  FILE *file = fopen(path, "a+");
  if (file == NULL) {
    fprintf(stderr, "warning: cannot open %s (%s)\n", path, strerror(errno));
    return;
  }
  if (fseek(file, 0, SEEK_END) == 0 && ftell(file) == 0) {
    fputs(header, file);
  }
  fputs(row, file);
  fclose(file);
}

static void emit(int index)
{
  message_t msg;
  char row[256];
  long long now = monotonic_us();

  memset(&msg, 0, sizeof(msg));
  msg.id = 30000 + index;
  msg.type = EV_DECISION;
  snprintf(msg.origin, sizeof(msg.origin), "%s", "RESOURCE_DEMO");
  snprintf(msg.flight, sizeof(msg.flight), "%s", claims[index].flight);
  msg.timestamp_us = now;
  snprintf(msg.payload, sizeof(msg.payload), "sync=%d;gate=%s;outcome=%s;lock_wait_us=%lld",
           SYNC, claims[index].gate, claims[index].outcome, claims[index].lock_wait_us);
  if (log_event != NULL) (void)log_event(NODE_DECISION_C, &msg);

  printf("[+%lld.%03lld ms] %s -> %s (%s, lock wait %lld us)\n",
         (now - demo_start_us) / 1000LL, (now - demo_start_us) % 1000LL,
         claims[index].flight, claims[index].gate,
         claims[index].outcome, claims[index].lock_wait_us);
  snprintf(row, sizeof(row), "%lld,%d,%s,%s,%lld,%s\n",
           now, SYNC, claims[index].flight, claims[index].gate,
           claims[index].lock_wait_us, claims[index].outcome);
  append_csv("results/resource_race.csv",
             "ts_us,sync,flight,gate,lock_wait_us,outcome\n", row);
}

static void *claim_gate(void *arg)
{
  int index = (int)(intptr_t)arg;
  int available;
  long long wait_us = 0;

  /* Both threads reach the check together, so SYNC=0 really overlaps. */
  (void)pthread_barrier_wait(&start_barrier);

#if SYNC
  /* Deterministic demo: TU701 is the high-priority flight and takes the
     mutex first, TU702 arrives slightly later and sees the gate occupied. */
  if (index == 1) short_delay(500);
  wait_us = monotonic_us();
  pthread_mutex_lock(&claim_mutex);
  wait_us = monotonic_us() - wait_us;
#endif

  available = (primary_busy == 0);
  if (available) {
    short_delay(300); /* check -> take window, the race window */
    primary_busy = 1;
    claims[index].claimed = 1;
    snprintf(claims[index].gate, sizeof(claims[index].gate), "%s", PRIMARY_GATE);
    snprintf(claims[index].outcome, sizeof(claims[index].outcome), "%s", "claimed_G15");
  } else {
    snprintf(claims[index].gate, sizeof(claims[index].gate), "%s", FALLBACK_GATE);
    snprintf(claims[index].outcome, sizeof(claims[index].outcome), "%s", "reassigned_G18");
  }
  claims[index].lock_wait_us = wait_us;

#if SYNC
  pthread_mutex_unlock(&claim_mutex);
#endif
  emit(index);
  return NULL;
}

static int count_gate(const char *gate)
{
  int count = 0;
  if (strcmp(claims[0].gate, gate) == 0) count++;
  if (strcmp(claims[1].gate, gate) == 0) count++;
  return count;
}

int main(void)
{
  pthread_t threads[2];
  int g15;
  int g18;
  int race_reproduced;
  char row[256];
  long long now;

  demo_start_us = monotonic_us();
  ensure_results_dir();
  if (pthread_barrier_init(&start_barrier, NULL, 2) != 0) return 1;
  if (pthread_create(&threads[0], NULL, claim_gate, (void *)(intptr_t)0) != 0) return 1;
  if (pthread_create(&threads[1], NULL, claim_gate, (void *)(intptr_t)1) != 0) return 1;
  pthread_join(threads[0], NULL);
  pthread_join(threads[1], NULL);
  pthread_barrier_destroy(&start_barrier);

  g15 = count_gate(PRIMARY_GATE);
  g18 = count_gate(FALLBACK_GATE);
#if SYNC
  race_reproduced = (g15 == 1 && g18 == 1);
  printf("SYNC=1: mutex serialised the check-and-set; TU701 -> G15, TU702 -> G18.\n");
#else
  race_reproduced = (g15 == 2);
  printf("SYNC=0: no mutex; both flights read G15 free and both claimed G15.\n");
#endif
  printf("G15 claims=%d G18 claims=%d -> %s\n", g15, g18,
         race_reproduced ? "EXPECTED RESULT" : "UNEXPECTED RESULT");

  now = monotonic_us();
  snprintf(row, sizeof(row), "%lld,%d,%d,%d,%lld,%lld,%s\n",
           now, SYNC, g15, g18, claims[0].lock_wait_us, claims[1].lock_wait_us,
           race_reproduced ? "expected" : "unexpected");
  append_csv("results/resource_race_summary.csv",
             "ts_us,sync,g15_claims,g18_claims,wait_tu701_us,wait_tu702_us,verdict\n", row);
  return race_reproduced ? 0 : 1;
}
