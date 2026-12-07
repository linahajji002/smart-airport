#ifndef SMART_AIRPORT_EVENTS_INTERNAL_H
#define SMART_AIRPORT_EVENTS_INTERNAL_H

/*
 * P2 internal interface, shared by injector.c, monitors.c and the P2
 * test/bench programs only. The public contract stays in events.h.
 *
 * Data path:
 *   scenario file --parse--> scenario_t --replay (injector.c)-->
 *     DELAY / QUEUE_SPIKE         : written into the sensor table, then
 *                                   detected by T1 / T2 (monitors.c),
 *                                   which call inject() when a threshold
 *                                   is crossed.
 *     GATE_FAILURE / AI_RESULT /
 *     DECISION                    : pushed alarms, sent at once by inject().
 *   inject() = log_event(NODE_FLIGHTS_A) + send_msg(NODE_DECISION_C).
 */

#include "../common/common.h"

#include <stddef.h>

#define EVENTS_VALUE_LEN 32
#define EVENTS_MAX_SENSORS 16

#define FLIGHT_MONITOR_PERIOD_US 100000LL   /* T1: T = D = 100 ms */
#define QUEUE_MONITOR_PERIOD_US 500000LL    /* T2: T = D = 500 ms */
/* A reading not picked up by its monitor after 3 periods is detected by the
 * injector's watchdog, so an event is never lost when monitors are not
 * running (unit tests) or are starved. */
#define WATCHDOG_PERIODS 3LL

#define DEFAULT_DELAY_THRESHOLD_MIN 10      /* env DELAY_THRESHOLD_MIN */
#define DEFAULT_QUEUE_THRESHOLD 100         /* env QUEUE_THRESHOLD (people) */
#define QUEUE_REARM_PERCENT 80              /* re-arm below 80 % of threshold */
#define QUEUE_ESCALATION_STEP 25            /* re-raise if +25 people since last alert */

#define RATE_MULTIPLIER_MAX 1000.0

/* ---------- scenario (injector.c) ---------- */

typedef struct {
  long long t_ms;                    /* offset from the first event, before rate scaling */
  event_type_t type;
  char flight[8];
  char value[EVENTS_VALUE_LEN];
  int line;                          /* source line number, for error messages */
} scenario_event_t;

typedef struct {
  scenario_event_t *events;
  size_t count;
  size_t capacity;
  double file_rate;                  /* RATE_MULTIPLIER=N directive, 1.0 when absent */
} scenario_t;

/* Parses and validates the whole file before anything is replayed.
 * Returns 0, or a negative errno with a readable message in error. */
int scenario_parse(const char *path, scenario_t *scenario, char *error, size_t error_size);
void scenario_free(scenario_t *scenario);

int event_type_parse(const char *text, event_type_t *type);
const char *event_type_token(event_type_t type);

/* Effective rate: env RATE_MULTIPLIER if set (the single stress parameter),
 * otherwise the file directive. */
int rate_multiplier_resolve(double file_rate, double *rate, int *from_env);

/* Unique message id shared by the injector and the monitors. */
int events_next_id(void);

/* ---------- sensors and monitors (monitors.c) ---------- */

typedef enum { MON_FLIGHT = 0, MON_QUEUE = 1 } monitor_kind_t;

/* Stores a new reading (delay in minutes or queue length in people). */
int monitors_sensor_update(monitor_kind_t kind, const char *flight, int value, long long timestamp_us);

/* Detects readings older than WATCHDOG_PERIODS periods (or every pending
 * reading when force is non-zero). Returns the number still pending. */
int monitors_watchdog(long long now, int force);
int monitors_pending(void);

/* Clears sensor state, statistics and records; re-reads the thresholds. */
void monitors_reset(void);

typedef struct {
  long long readings[2];            /* sensor updates, per monitor kind */
  long long raised[2];              /* events sent to the decision node */
  long long below_threshold[2];
  long long suppressed[2];          /* above threshold but already reported */
  long long coalesced[2];           /* readings overwritten before a scan */
  long long by_watchdog[2];         /* detected by the injector watchdog */
  long long detect_sum_us[2];
  long long detect_max_us[2];
  long long detections[2];          /* readings processed (any action) */
  long long direct_events;          /* GATE_FAILURE / AI_RESULT / DECISION */
  long long send_failures;
  long long replayed;               /* scenario lines replayed */
  long long lateness_sum_us;        /* actual release - scheduled release */
  long long lateness_max_us;
  long long scans[2];               /* monitor job count */
  int delay_threshold_min;
  int queue_threshold;
} events_stats_t;

void events_stats_get(events_stats_t *out);
void events_stats_note_replay(long long lateness_us, int direct, int send_failed);
int events_write_detection_csv(const char *path);

#endif
