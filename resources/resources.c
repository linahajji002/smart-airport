#define _POSIX_C_SOURCE 200809L
#include "resources.h"

#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define BUS_COUNT 5

/* Shared resources (see common/CONTRACTS.md):
   gates G12, G15, G18 and a pool of 5 buses.
   G12 is blocked at startup (contract assumption line 51); TU701 prefers G15
   and TU702 prefers G18 (contract line 45). Other flights use G12/G15/G18
   order. A repeated reserve_gate() for the same flight is idempotent, which
   is required because both core/main.c and core/decision.c reserve TU701. */
typedef struct {
  const char *name;
  char flight[8];
  int available;
} gate_t;

static gate_t gates[] = {
  {"G12", "", 0},
  {"G15", "", 1},
  {"G18", "", 1}
};
static const size_t gate_count = sizeof(gates) / sizeof(gates[0]);

/* Mutexes are created with priority inheritance so a low-priority thread that
   holds a gate cannot cause unbounded priority inversion for a high-priority
   waiter. The lock order is always gate_mutex -> stats_mutex, never reversed;
   stats_mutex is never held while waiting on a gate lock or a semaphore. */
static pthread_mutex_t gate_mutex;
static pthread_once_t gate_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t stats_mutex;
static pthread_once_t stats_once = PTHREAD_ONCE_INIT;
static sem_t buses;
static pthread_once_t buses_once = PTHREAD_ONCE_INIT;
static resource_stats_t stats;

static long long monotonic_us(void)
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

static void init_mutex_with_pi(pthread_mutex_t *mutex)
{
  pthread_mutexattr_t attr;
  if (pthread_mutexattr_init(&attr) != 0) {
    (void)pthread_mutex_init(mutex, NULL);
    return;
  }
  (void)pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
  if (pthread_mutex_init(mutex, &attr) != 0) {
    (void)pthread_mutex_init(mutex, NULL);
  }
  (void)pthread_mutexattr_destroy(&attr);
}

static void init_gate_mutex(void) { init_mutex_with_pi(&gate_mutex); }
static void init_stats_mutex(void) { init_mutex_with_pi(&stats_mutex); }
static void init_buses(void) { (void)sem_init(&buses, 0, BUS_COUNT); }

/* Returns the time spent waiting for the gate mutex, or -1 on error. */
static long long lock_gate(void)
{
  long long start;
  pthread_once(&gate_once, init_gate_mutex);
  start = monotonic_us();
  if (pthread_mutex_lock(&gate_mutex) != 0) return -1;
  return monotonic_us() - start;
}

static void record_gate_wait(long long wait_us)
{
  pthread_once(&stats_once, init_stats_mutex);
  pthread_mutex_lock(&stats_mutex);
  stats.gate_wait_samples++;
  stats.gate_wait_total_us += wait_us;
  if (wait_us > stats.gate_wait_max_us) stats.gate_wait_max_us = wait_us;
  pthread_mutex_unlock(&stats_mutex);
}

static void record_gate_op(int acquired)
{
  pthread_once(&stats_once, init_stats_mutex);
  pthread_mutex_lock(&stats_mutex);
  if (acquired) stats.gate_reservations++;
  else stats.gate_releases++;
  pthread_mutex_unlock(&stats_mutex);
}

static void record_bus_wait(long long wait_us, int timed_out)
{
  pthread_once(&stats_once, init_stats_mutex);
  pthread_mutex_lock(&stats_mutex);
  stats.bus_wait_samples++;
  stats.bus_wait_total_us += wait_us;
  if (wait_us > stats.bus_wait_max_us) stats.bus_wait_max_us = wait_us;
  if (timed_out) stats.bus_timeouts++;
  pthread_mutex_unlock(&stats_mutex);
}

static void record_bus_op(int acquired)
{
  pthread_once(&stats_once, init_stats_mutex);
  pthread_mutex_lock(&stats_mutex);
  if (acquired) stats.bus_acquisitions++;
  else stats.bus_releases++;
  pthread_mutex_unlock(&stats_mutex);
}

static int copy_gate(size_t index, char *gate_out, size_t gate_size)
{
  if (strlen(gates[index].name) + 1 > gate_size) return -ENOSPC;
  snprintf(gate_out, gate_size, "%s", gates[index].name);
  return 0;
}

int reserve_gate(const char *flight, char *gate_out, size_t gate_size)
{
  size_t index;
  size_t preferred = gate_count;
  long long wait_us;
  int result = -ENOSPC;

  if (flight == NULL || flight[0] == '\0' || gate_out == NULL || gate_size == 0) {
    return -EINVAL;
  }
  wait_us = lock_gate();
  if (wait_us < 0) return -EAGAIN;
  record_gate_wait(wait_us);

  /* Idempotency: a flight already holding a gate gets the same gate back. */
  for (index = 0; index < gate_count; index++) {
    if (gates[index].flight[0] != '\0' && strcmp(gates[index].flight, flight) == 0) {
      result = copy_gate(index, gate_out, gate_size);
      pthread_mutex_unlock(&gate_mutex);
      return result;
    }
  }

  if (strcmp(flight, "TU701") == 0) preferred = 1;      /* G15 */
  else if (strcmp(flight, "TU702") == 0) preferred = 2; /* G18 */

  if (preferred < gate_count && gates[preferred].available) {
    index = preferred;
  } else {
    for (index = 0; index < gate_count; index++) {
      if (gates[index].available) break;
    }
  }

  if (index < gate_count && gates[index].available) {
    result = copy_gate(index, gate_out, gate_size);
    if (result == 0) {
      gates[index].available = 0;
      snprintf(gates[index].flight, sizeof(gates[index].flight), "%s", flight);
      record_gate_op(1);
    }
  }
  pthread_mutex_unlock(&gate_mutex);
  return result;
}

int release_gate(const char *gate)
{
  size_t index;
  long long wait_us;

  if (gate == NULL) return -EINVAL;
  wait_us = lock_gate();
  if (wait_us < 0) return -EAGAIN;
  record_gate_wait(wait_us);
  for (index = 0; index < gate_count; index++) {
    if (strcmp(gates[index].name, gate) == 0) {
      gates[index].flight[0] = '\0';
      gates[index].available = 1;
      record_gate_op(0);
      pthread_mutex_unlock(&gate_mutex);
      return 0;
    }
  }
  pthread_mutex_unlock(&gate_mutex);
  return -ENOENT;
}

static int bus_wait(const struct timespec *abs_timeout)
{
  long long start;
  long long end;
  int result;

  pthread_once(&buses_once, init_buses);
  start = monotonic_us();
  do {
    if (abs_timeout != NULL) result = sem_timedwait(&buses, abs_timeout);
    else result = sem_wait(&buses);
  } while (result != 0 && errno == EINTR);
  end = monotonic_us();

  if (result == 0) {
    record_bus_wait(end - start, 0);
    return 0;
  }
  if (errno == ETIMEDOUT) record_bus_wait(end - start, 1);
  return -errno;
}

int acquire_bus(void)
{
  int result = bus_wait(NULL);
  if (result == 0) record_bus_op(1);
  return result;
}

int acquire_bus_timed(const struct timespec *abs_timeout)
{
  int result;
  if (abs_timeout == NULL) return -EINVAL;
  result = bus_wait(abs_timeout);
  if (result == 0) record_bus_op(1);
  return result;
}

int release_bus(void)
{
  pthread_once(&buses_once, init_buses);
  if (sem_post(&buses) != 0) return -errno;
  record_bus_op(0);
  return 0;
}

int buses_available(void)
{
  int value;
  pthread_once(&buses_once, init_buses);
  if (sem_getvalue(&buses, &value) != 0) return -errno;
  return value;
}

int gate_available(const char *gate)
{
  size_t index;
  long long wait_us;
  int value = -ENOENT;

  if (gate == NULL) return -EINVAL;
  wait_us = lock_gate();
  if (wait_us < 0) return -EAGAIN;
  record_gate_wait(wait_us);
  for (index = 0; index < gate_count; index++) {
    if (strcmp(gates[index].name, gate) == 0) {
      value = gates[index].available ? 1 : 0;
      break;
    }
  }
  pthread_mutex_unlock(&gate_mutex);
  return value;
}

void resource_stats(resource_stats_t *out)
{
  if (out == NULL) return;
  pthread_once(&stats_once, init_stats_mutex);
  pthread_mutex_lock(&stats_mutex);
  *out = stats;
  pthread_mutex_unlock(&stats_mutex);
}

void resource_stats_reset(void)
{
  pthread_once(&stats_once, init_stats_mutex);
  pthread_mutex_lock(&stats_mutex);
  memset(&stats, 0, sizeof(stats));
  pthread_mutex_unlock(&stats_mutex);
}
