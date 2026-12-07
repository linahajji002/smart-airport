#ifndef SMART_AIRPORT_RESOURCES_H
#define SMART_AIRPORT_RESOURCES_H

#include <stddef.h>
#include <time.h>

/* Frozen contract v1 signatures (unchanged). */
int reserve_gate(const char *flight, char *gate_out, size_t gate_size);
int release_gate(const char *gate);
int acquire_bus(void);
int release_bus(void);

/* P3 additive helpers. These extend the API without changing any v1 signature.
   Please announce them as v1.1 through P6 before other modules use them. */

/* Wait for one of the 5 bus permits until an absolute CLOCK_MONOTONIC timeout.
   Returns 0 on success, -ETIMEDOUT on timeout, other negative errno on error. */
int acquire_bus_timed(const struct timespec *abs_timeout);

/* Number of free bus permits (0..5) or a negative errno-style value. */
int buses_available(void);

/* 1 = free, 0 = occupied/blocked, negative errno-style value on error. */
int gate_available(const char *gate);

/* Lock-contention counters, in microseconds. Waiting time is measured with
   CLOCK_MONOTONIC around pthread_mutex_lock / sem_wait / sem_timedwait only. */
typedef struct {
  long long gate_wait_samples;
  long long gate_wait_total_us;
  long long gate_wait_max_us;
  long long bus_wait_samples;
  long long bus_wait_total_us;
  long long bus_wait_max_us;
  long long bus_timeouts;
  long long gate_reservations;
  long long gate_releases;
  long long bus_acquisitions;
  long long bus_releases;
} resource_stats_t;

void resource_stats(resource_stats_t *out);
void resource_stats_reset(void);

#endif
