#ifndef SMART_AIRPORT_COMMON_H
#define SMART_AIRPORT_COMMON_H

#include <stddef.h>

#define CONTRACT_VERSION "1.1"

typedef enum { EV_FLIGHT_DELAY, EV_GATE_FAILURE, EV_QUEUE_SPIKE, EV_AI_RESULT, EV_DECISION } event_type_t;

typedef struct {
  int id;                     /* unique message id; assigned by the sender; read by all receivers */
  event_type_t type;          /* event category; assigned by the sender; read by event handlers */
  char origin[16];            /* sender name; assigned by the sender; read by logging and routing */
  char flight[8];             /* flight identifier; assigned by the sender; read by event handlers */
  long long timestamp_us;     /* CLOCK_MONOTONIC microseconds; assigned by the sender; read for ordering and latency */
  char payload[256];          /* JSON or key=value text; assigned by the sender; read by the event handler */
} message_t;

typedef struct {
  char name[16];              /* task name; assigned by the task owner; read by the scheduler and metrics */
  int C_us, T_us, D_us;       /* execution time, period, deadline in microseconds; set by the task owner; read by the scheduler */
  int priority;               /* scheduler priority; filled by the scheduler; read by the runtime */
  int critical;               /* 1 = critical, 0 = non-critical; set by the task owner; read by the scheduler */
  enum { PERIODIC, SPORADIC, APERIODIC } kind; /* task kind; set by the task owner; read by the scheduler */
  double risk;                /* AI risk [0,1] for AI policy; default 0 */
} task_t;

typedef struct {
  size_t jobs;
  size_t misses;
  double average_response_us;
  long long max_response_us;
} sched_stats_t;

int sched_get_stats(sched_stats_t *stats);

typedef enum {
  NODE_FLIGHTS_A = 0,         /* Flights node A; used as sender/receiver identifier */
  NODE_AI_B = 1,              /* AI node B; used as sender/receiver identifier */
  NODE_DECISION_C = 2,        /* Decision/Scheduler node C; used as sender/receiver identifier */
  NODE_PASSENGERS = 3,        /* Optional Passengers node; used as sender/receiver identifier */
  NODE_COUNT = 4              /* Number of declared node identifiers; used for queue sizing */
} node_id_t;

#endif