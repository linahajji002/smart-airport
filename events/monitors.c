#define _POSIX_C_SOURCE 200809L
/*
 * P2 - monitor threads T1 (flight monitor, T=D=100 ms) and T2 (queue
 * monitor, T=D=500 ms). They are started by P6 with start_periodic().
 *
 * The injector writes sensor readings into a table protected by one mutex.
 * Each job scans the table, decides under the lock, and sends the detected
 * events through inject() (log_event + send_msg) after releasing it, so no
 * I/O ever happens with the lock held.
 *
 * Rules:
 *   T1: raise FLIGHT_DELAY when delay >= DELAY_THRESHOLD_MIN (default 10)
 *       and the value differs from the last one reported for that flight
 *       (20 -> 25 is raised again; 20 -> 20 is not).
 *   T2: raise QUEUE_SPIKE on the rising edge of queue >= QUEUE_THRESHOLD
 *       (default 100), re-arm below 80 % of it (hysteresis), and re-raise
 *       when the queue grows by QUEUE_ESCALATION_STEP since the last alert.
 * Detection delay = detection time - time the reading was stored.
 * A job does no I/O when nothing changed: an idle T1 job costs a lock and
 * a short loop.
 */
#include "events.h"
#include "events_internal.h"
#include "../common/log.h"
#include "../common/util.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RECORDS 4096

typedef struct {
  int used;
  char flight[8];
  int value;                 /* latest reading */
  int pending;               /* reading not yet processed by a scan */
  long long first_pending_us;
  long long coalesced;       /* readings overwritten before the scan */
  int has_reported;
  int reported;              /* last value sent to the decision node */
  int armed;                 /* T2 hysteresis */
} sensor_t;

typedef enum { ACT_RAISED, ACT_BELOW, ACT_SUPPRESSED, ACT_SEND_FAILED } action_t;

typedef struct {
  monitor_kind_t kind;
  char flight[8];
  int value;
  long long sensor_us;
  long long detected_us;
  long long coalesced;
  action_t action;
  const char *by;
} record_t;

static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static sensor_t sensors[2][EVENTS_MAX_SENSORS];
static events_stats_t stats;
static record_t records[MAX_RECORDS];
static size_t record_count;
static long long records_dropped;
static int delay_threshold_min = DEFAULT_DELAY_THRESHOLD_MIN;
static int queue_threshold = DEFAULT_QUEUE_THRESHOLD;

static const char *const monitor_names[2] = {"T1_flight", "T2_queue"};
static const long long monitor_periods_us[2] = {FLIGHT_MONITOR_PERIOD_US, QUEUE_MONITOR_PERIOD_US};

static int env_int(const char *name, int fallback, int minimum, int maximum)
{
  const char *text = getenv(name);
  char *end;
  long value;
  if (text == NULL || *text == '\0') return fallback;
  errno = 0;
  value = strtol(text, &end, 10);
  if (errno != 0 || *end != '\0' || value < minimum || value > maximum) {
    fprintf(stderr, "[P2] warning: ignoring %s=%s (expected %d..%d)\n", name, text, minimum, maximum);
    return fallback;
  }
  return (int)value;
}

void monitors_reset(void)
{
  pthread_mutex_lock(&state_mutex);
  memset(sensors, 0, sizeof(sensors));
  memset(&stats, 0, sizeof(stats));
  record_count = 0;
  records_dropped = 0;
  delay_threshold_min = env_int("DELAY_THRESHOLD_MIN", DEFAULT_DELAY_THRESHOLD_MIN, 0, 1440);
  queue_threshold = env_int("QUEUE_THRESHOLD", DEFAULT_QUEUE_THRESHOLD, 1, 100000);
  pthread_mutex_unlock(&state_mutex);
}

static sensor_t *find_or_add(monitor_kind_t kind, const char *flight)
{
  int index;
  sensor_t *free_slot = NULL;
  for (index = 0; index < EVENTS_MAX_SENSORS; index++) {
    sensor_t *sensor = &sensors[kind][index];
    if (sensor->used && strcmp(sensor->flight, flight) == 0) return sensor;
    if (!sensor->used && free_slot == NULL) free_slot = sensor;
  }
  if (free_slot != NULL) {
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->used = 1;
    free_slot->armed = 1;
    snprintf(free_slot->flight, sizeof(free_slot->flight), "%s", flight);
  }
  return free_slot;
}

int monitors_sensor_update(monitor_kind_t kind, const char *flight, int value, long long timestamp_us)
{
  sensor_t *sensor;
  if ((kind != MON_FLIGHT && kind != MON_QUEUE) || flight == NULL || value < 0) return -EINVAL;
  pthread_mutex_lock(&state_mutex);
  sensor = find_or_add(kind, flight);
  if (sensor == NULL) {
    pthread_mutex_unlock(&state_mutex);
    return -ENOSPC;
  }
  if (sensor->pending) {
    sensor->coalesced++;            /* previous reading never seen by a monitor */
    stats.coalesced[kind]++;
  } else {
    sensor->pending = 1;
    sensor->first_pending_us = timestamp_us;
  }
  sensor->value = value;
  stats.readings[kind]++;
  pthread_mutex_unlock(&state_mutex);
  return 0;
}

int monitors_pending(void)
{
  int kind;
  int index;
  int pending = 0;
  pthread_mutex_lock(&state_mutex);
  for (kind = 0; kind < 2; kind++) {
    for (index = 0; index < EVENTS_MAX_SENSORS; index++) {
      if (sensors[kind][index].used && sensors[kind][index].pending) pending++;
    }
  }
  pthread_mutex_unlock(&state_mutex);
  return pending;
}

/* Threshold rules; called with state_mutex held. */
static action_t decide(monitor_kind_t kind, sensor_t *sensor)
{
  if (kind == MON_FLIGHT) {
    if (sensor->value < delay_threshold_min) {
      sensor->has_reported = 0;     /* back to normal: a later delay is raised again */
      return ACT_BELOW;
    }
    if (sensor->has_reported && sensor->reported == sensor->value) return ACT_SUPPRESSED;
  } else {
    int rearm_level = queue_threshold * QUEUE_REARM_PERCENT / 100;
    if (sensor->value < queue_threshold) {
      if (sensor->value < rearm_level) sensor->armed = 1;
      return ACT_BELOW;
    }
    if (!sensor->armed && sensor->value < sensor->reported + QUEUE_ESCALATION_STEP) return ACT_SUPPRESSED;
    sensor->armed = 0;
  }
  sensor->has_reported = 1;
  sensor->reported = sensor->value;
  return ACT_RAISED;
}

static void store_record(const record_t *record)
{
  long long delay_us = record->detected_us - record->sensor_us;
  monitor_kind_t kind = record->kind;
  if (delay_us < 0) delay_us = 0;
  stats.detections[kind]++;
  stats.detect_sum_us[kind] += delay_us;
  if (delay_us > stats.detect_max_us[kind]) stats.detect_max_us[kind] = delay_us;
  switch (record->action) {
    case ACT_RAISED: stats.raised[kind]++; break;
    case ACT_BELOW: stats.below_threshold[kind]++; break;
    case ACT_SUPPRESSED: stats.suppressed[kind]++; break;
    case ACT_SEND_FAILED: stats.send_failures++; break;
  }
  if (record_count < MAX_RECORDS) records[record_count++] = *record;
  else records_dropped++;
}

static int send_detection(const record_t *record)
{
  message_t event;
  memset(&event, 0, sizeof(event));
  event.id = events_next_id();
  event.type = record->kind == MON_FLIGHT ? EV_FLIGHT_DELAY : EV_QUEUE_SPIKE;
  snprintf(event.origin, sizeof(event.origin), "%s", "FLIGHTS");
  snprintf(event.flight, sizeof(event.flight), "%s", record->flight);
  event.timestamp_us = now_us();
  snprintf(event.payload, sizeof(event.payload),
           "value=%d;stage=detected;monitor=%s;detect_delay_us=%lld;coalesced=%lld",
           record->value, record->by, record->detected_us - record->sensor_us, record->coalesced);
  return inject(&event);
}

/*
 * One scan of one sensor table. stale_us < 0: process every pending reading
 * (a monitor job). stale_us >= 0: only readings pending for at least stale_us
 * (watchdog).
 */
static void scan(monitor_kind_t kind, const char *by, long long now, long long stale_us)
{
  record_t found[EVENTS_MAX_SENSORS];
  int found_count = 0;
  int index;

  pthread_mutex_lock(&state_mutex);
  if (stale_us < 0) stats.scans[kind]++;
  for (index = 0; index < EVENTS_MAX_SENSORS; index++) {
    sensor_t *sensor = &sensors[kind][index];
    record_t *record;
    if (!sensor->used || !sensor->pending) continue;
    if (stale_us >= 0 && now - sensor->first_pending_us < stale_us) continue;
    record = &found[found_count++];
    record->kind = kind;
    snprintf(record->flight, sizeof(record->flight), "%s", sensor->flight);
    record->value = sensor->value;
    record->sensor_us = sensor->first_pending_us;
    record->detected_us = now;
    record->coalesced = sensor->coalesced;
    record->by = by;
    record->action = decide(kind, sensor);
    sensor->pending = 0;
    sensor->coalesced = 0;
    if (stale_us >= 0) stats.by_watchdog[kind]++;
  }
  pthread_mutex_unlock(&state_mutex);

  /* I/O (log + send) outside the lock. */
  for (index = 0; index < found_count; index++) {
    if (found[index].action == ACT_RAISED && send_detection(&found[index]) != 0) {
      found[index].action = ACT_SEND_FAILED;
    }
  }
  if (found_count > 0) {
    pthread_mutex_lock(&state_mutex);
    for (index = 0; index < found_count; index++) store_record(&found[index]);
    pthread_mutex_unlock(&state_mutex);
  }
}

void flight_monitor(void)
{
  scan(MON_FLIGHT, monitor_names[MON_FLIGHT], now_us(), -1);
}

void queue_monitor(void)
{
  scan(MON_QUEUE, monitor_names[MON_QUEUE], now_us(), -1);
}

int monitors_watchdog(long long now, int force)
{
  int kind;
  for (kind = 0; kind < 2; kind++) {
    long long stale = force ? 0 : WATCHDOG_PERIODS * monitor_periods_us[kind];
    scan((monitor_kind_t)kind, "watchdog", now, stale);
  }
  return monitors_pending();
}

void events_stats_note_replay(long long lateness_us, int direct, int send_failed)
{
  pthread_mutex_lock(&state_mutex);
  if (lateness_us < 0) lateness_us = 0;
  stats.replayed++;
  stats.lateness_sum_us += lateness_us;
  if (lateness_us > stats.lateness_max_us) stats.lateness_max_us = lateness_us;
  if (direct) stats.direct_events++;
  if (send_failed) stats.send_failures++;
  pthread_mutex_unlock(&state_mutex);
}

void events_stats_get(events_stats_t *out)
{
  if (out == NULL) return;
  pthread_mutex_lock(&state_mutex);
  *out = stats;
  out->delay_threshold_min = delay_threshold_min;
  out->queue_threshold = queue_threshold;
  pthread_mutex_unlock(&state_mutex);
}

int events_write_detection_csv(const char *path)
{
  static const char *const actions[] = {"raised", "below_threshold", "suppressed", "send_failed"};
  FILE *file;
  size_t index;
  if (path == NULL) return -EINVAL;
  file = fopen(path, "w");
  if (file == NULL) return -errno;
  fputs("monitor,flight,value,sensor_us,detected_us,detection_delay_us,coalesced,action,detected_by\n", file);
  pthread_mutex_lock(&state_mutex);
  for (index = 0; index < record_count; index++) {
    const record_t *record = &records[index];
    fprintf(file, "%s,%s,%d,%lld,%lld,%lld,%lld,%s,%s\n", monitor_names[record->kind], record->flight,
            record->value, record->sensor_us, record->detected_us, record->detected_us - record->sensor_us,
            record->coalesced, actions[record->action], record->by);
  }
  if (records_dropped > 0) fprintf(stderr, "[P2] warning: %lld detection records not stored\n", records_dropped);
  pthread_mutex_unlock(&state_mutex);
  return fclose(file) == 0 ? 0 : -EIO;
}
