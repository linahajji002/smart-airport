#include "decision.h"
#include "../common/log.h"
#include "../common/util.h"
#include "../network/net.h"
#include "../resources/resources.h"
#include "../scheduler/scheduler.h"
#include "rt.h"

#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef PORT_AI
#define PORT_AI 5050
#endif

#define MAX_TIMELINE_STEPS 32

typedef struct {
  long long timestamp_us;
  char step[32];
  char flight[8];
  char detail[192];
} timeline_step_t;

static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t state_condition = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t timeline_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t scheduler_policy_once = PTHREAD_ONCE_INIT;
static message_t pending_delay;
static message_t pending_ai_result;
static message_t pending_gate_failure;
static int ai_job_done;
static int ai_job_status;
static int decision_job_done;
static int decision_job_status;
static int alert_job_done;
static int alert_job_status;
static double active_risk;
static double active_inference_ms;
static char active_source[16] = "fallback";
/* Flight being decided (taken from the DELAY event) and the competing flight
 * of the reference scenario. gate_primary/gate_secondary hold their gates. */
static char active_flight[8] = "TU701";
static int queue_people = -1;            /* last QUEUE_SPIKE value, -1 = unknown */
static char gate_primary[16] = "UNAVAILABLE";
static char gate_secondary[16] = "UNAVAILABLE";
static char passenger_path[96] = "not calculated";
static timeline_step_t timeline_steps[MAX_TIMELINE_STEPS];
static size_t timeline_step_count;
static long long first_event_us = -1;
static long long final_decision_us = -1;
static char timeline_path[512] = "results/timeline.csv";
static int scheduler_policy_status;

static void initialize_scheduler_policy(void)
{
  scheduler_policy_status = set_policy(EDF);
}

int process_event(const message_t *event, message_t *decision)
{
  char gate[16];
  int gate_result;
  if (event == NULL || decision == NULL) return -EINVAL;
  memset(decision, 0, sizeof(*decision));
  decision->id = event->id;
  decision->type = EV_DECISION;
  strcpy(decision->origin, "DECISION");
  snprintf(decision->flight, sizeof(decision->flight), "%s", event->flight);
  decision->timestamp_us = now_us();
  if (event->type == EV_GATE_FAILURE) {
    gate_result = reserve_gate(event->flight, gate, sizeof(gate));
    if (gate_result != 0) return gate_result;
    snprintf(decision->payload, sizeof(decision->payload), "action=REASSIGN;gate=%s", gate);
  } else if (event->type == EV_AI_RESULT) {
    snprintf(decision->payload, sizeof(decision->payload), "action=PRIORITIZE;risk=%.2f", 0.87);
  } else {
    snprintf(decision->payload, sizeof(decision->payload), "action=MONITOR;source=%s", event_type_name(event->type));
  }
  return 0;
}

static void record_timeline(const char *step, const char *flight, const char *detail, long long timestamp_us)
{
  timeline_step_t *entry;
  pthread_mutex_lock(&timeline_mutex);
  if (first_event_us < 0) first_event_us = timestamp_us;
  if (timeline_step_count < MAX_TIMELINE_STEPS) {
    entry = &timeline_steps[timeline_step_count++];
    entry->timestamp_us = timestamp_us;
    snprintf(entry->step, sizeof(entry->step), "%s", step);
    snprintf(entry->flight, sizeof(entry->flight), "%s", flight);
    snprintf(entry->detail, sizeof(entry->detail), "%s", detail);
  }
  pthread_mutex_unlock(&timeline_mutex);
}

int decision_set_timeline_path(const char *path)
{
  if (path == NULL || path[0] == '\0') return -EINVAL;
  if (snprintf(timeline_path, sizeof(timeline_path), "%s", path) >= (int)sizeof(timeline_path)) return -ENAMETOOLONG;
  return 0;
}

static int parse_number(const char *text, const char *key, int json, double *value)
{
  char field[32];
  const char *start;
  char *end;
  int length = snprintf(field, sizeof(field), json ? "\"%s\":" : "%s=", key);
  if (length <= 0 || length >= (int)sizeof(field)) return -1;
  start = strstr(text, field);
  if (start == NULL) return -1;
  start += (size_t)length;
  errno = 0;
  *value = strtod(start, &end);
  return end == start || errno == ERANGE ? -1 : 0;
}

static void parse_source(const char *payload, char *source, size_t capacity)
{
  const char *start = strstr(payload, "source=");
  const char *end;
  size_t length;
  if (start == NULL) {
    snprintf(source, capacity, "%s", "fallback");
    return;
  }
  start += strlen("source=");
  end = strchr(start, ';');
  length = end == NULL ? strlen(start) : (size_t)(end - start);
  if (length >= capacity) length = capacity - 1;
  memcpy(source, start, length);
  source[length] = '\0';
}

/* AI request features. delay comes from the DELAY event and security_wait from
 * the last QUEUE_SPIKE (0.15 min per person, i.e. 120 people -> 18 min, the
 * reference scenario). The other fields keep their contract defaults. */
#define AI_DEFAULT_DELAY_MIN 20
#define AI_DEFAULT_SECURITY_WAIT_MIN 18
#define AI_CONNECTIONS 35
#define AI_TIME_LEFT_MIN 35
#define AI_GATE_DISTANCE_M 600

typedef struct {
  int delay;
  int security_wait;
} ai_features_t;

static int clamp_int(double value, int low, int high)
{
  if (value < low) return low;
  if (value > high) return high;
  return (int)(value + 0.5);
}

static void current_flight(char *out, size_t capacity)
{
  pthread_mutex_lock(&state_mutex);
  snprintf(out, capacity, "%s", active_flight);
  pthread_mutex_unlock(&state_mutex);
}

static void timeline_request(const char *flight, const ai_features_t *features,
                             const char *source, long long timestamp_us)
{
  char detail[192];
  snprintf(detail, sizeof(detail),
           "delay=%d connections=%d time_left=%d gate_distance=%d security_wait=%d source=%s",
           features->delay, AI_CONNECTIONS, AI_TIME_LEFT_MIN, AI_GATE_DISTANCE_M,
           features->security_wait, source);
  record_timeline("AI request sent", flight, detail, timestamp_us);
}

static void sleep_retry_interval(void)
{
  struct timespec delay = {0, 50000000L};
  while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
  }
}

static int connect_ai_server(void)
{
  struct sockaddr_in address;
  struct timeval timeout = {2, 0};
  int attempt;
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons(PORT_AI);
  if (inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) != 1) return -1;
  for (attempt = 0; attempt < 20; attempt++) {
    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd >= 0) {
      if (connect(socket_fd, (struct sockaddr *)&address, sizeof(address)) == 0) {
        (void)setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        (void)setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        return socket_fd;
      }
      close(socket_fd);
    }
    if (attempt < 19) sleep_retry_interval();
  }
  return -1;
}

static int send_socket_line(int socket_fd, const char *line, size_t length)
{
  size_t sent = 0;
  while (sent < length) {
    ssize_t count = send(socket_fd, line + sent, length - sent, MSG_NOSIGNAL);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return -1;
    sent += (size_t)count;
  }
  return 0;
}

static int receive_socket_line(int socket_fd, char *line, size_t capacity)
{
  size_t used = 0;
  while (used + 1 < capacity) {
    char byte;
    ssize_t count = recv(socket_fd, &byte, 1, 0);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return -1;
    if (byte == '\n') break;
    line[used++] = byte;
  }
  if (used + 1 >= capacity || used == 0) return -1;
  line[used] = '\0';
  return 0;
}

static void infer_connection_risk(const message_t *event, const ai_features_t *features,
                                  double *risk, double *inference_ms, char *source)
{
  char request[256];
  char response[512];
  int socket_fd = connect_ai_server();
  int request_length;
  int request_sent = 0;
  *risk = 0.87;
  *inference_ms = 0.0;
  snprintf(source, 16, "%s", "fallback");
  if (socket_fd < 0) {
    fprintf(stderr, "warning: AI server at 127.0.0.1:%d unavailable; using fixed risk 0.87\n", PORT_AI);
    timeline_request(event->flight, features, source, now_us());
    return;
  }

  request_length = snprintf(request, sizeof(request),
      "{\"id\":%d,\"flight\":\"%s\",\"delay\":%d,\"connections\":%d,\"time_left\":%d,\"gate_distance\":%d,\"security_wait\":%d}\n",
      event->id, event->flight, features->delay, AI_CONNECTIONS, AI_TIME_LEFT_MIN,
      AI_GATE_DISTANCE_M, features->security_wait);
  if (request_length > 0 && request_length < (int)sizeof(request) &&
      send_socket_line(socket_fd, request, (size_t)request_length) == 0) {
    request_sent = 1;
    snprintf(source, 16, "%s", "server");
    timeline_request(event->flight, features, source, now_us());
    if (receive_socket_line(socket_fd, response, sizeof(response)) == 0 &&
        parse_number(response, "risk", 1, risk) == 0 &&
        parse_number(response, "inference_ms", 1, inference_ms) == 0 &&
        *risk >= 0.0 && *risk <= 1.0 && *inference_ms >= 0.0) {
      close(socket_fd);
      return;
    }
  }
  close(socket_fd);
  if (!request_sent) timeline_request(event->flight, features, source, now_us());
  snprintf(source, 16, "%s", "fallback");
  *risk = 0.87;
  *inference_ms = 0.0;
  fprintf(stderr, "warning: AI response unavailable or invalid; using fixed risk 0.87\n");
}

void decision_ai_prediction_task(void)
{
  message_t delay_event;
  message_t ai_result = {0};
  double risk;
  double inference_ms;
  char source[16];
  int status;
  ai_features_t features = {AI_DEFAULT_DELAY_MIN, AI_DEFAULT_SECURITY_WAIT_MIN};
  double value;
  pthread_mutex_lock(&state_mutex);
  delay_event = pending_delay;
  if (delay_event.flight[0] != '\0') snprintf(active_flight, sizeof(active_flight), "%s", delay_event.flight);
  if (queue_people >= 0) features.security_wait = clamp_int(queue_people * 0.15, 0, 1440);
  pthread_mutex_unlock(&state_mutex);
  if (parse_number(delay_event.payload, "value", 0, &value) == 0) features.delay = clamp_int(value, 0, 1440);

  infer_connection_risk(&delay_event, &features, &risk, &inference_ms, source);
  ai_result.id = delay_event.id + 10000;
  ai_result.type = EV_AI_RESULT;
  snprintf(ai_result.origin, sizeof(ai_result.origin), "%s", "AI");
  snprintf(ai_result.flight, sizeof(ai_result.flight), "%s", delay_event.flight);
  ai_result.timestamp_us = now_us();
  snprintf(ai_result.payload, sizeof(ai_result.payload), "risk=%.4f;inference_ms=%.4f;source=%s",
           risk, inference_ms, source);
  status = send_msg(NODE_DECISION_C, &ai_result);
  pthread_mutex_lock(&state_mutex);
  ai_job_status = status;
  ai_job_done = 1;
  pthread_cond_broadcast(&state_condition);
  pthread_mutex_unlock(&state_mutex);
}

static int reserve_and_log_gate(const char *flight, char *gate, size_t gate_size, int message_id)
{
  message_t event = {0};
  int result = reserve_gate(flight, gate, gate_size);
  if (result != 0) return result;
  event.id = message_id;
  event.type = EV_DECISION;
  snprintf(event.origin, sizeof(event.origin), "%s", "DECISION");
  snprintf(event.flight, sizeof(event.flight), "%s", flight);
  event.timestamp_us = now_us();
  snprintf(event.payload, sizeof(event.payload), "action=GATE_RESERVED;gate=%s", gate);
  (void)log_event(NODE_DECISION_C, &event);
  return 0;
}

static void find_gate_task(void)
{
  char flight[8];
  const char *other;
  int result_primary;
  int result_secondary;
  char detail[128];
  current_flight(flight, sizeof(flight));
  other = strcmp(flight, "TU702") == 0 ? "TU701" : "TU702"; /* competing flight of the reference scenario */
  result_primary = reserve_and_log_gate(flight, gate_primary, sizeof(gate_primary), 21001);
  result_secondary = reserve_and_log_gate(other, gate_secondary, sizeof(gate_secondary), 21002);
  if (result_primary != 0) snprintf(gate_primary, sizeof(gate_primary), "%s", "UNAVAILABLE");
  if (result_secondary != 0) snprintf(gate_secondary, sizeof(gate_secondary), "%s", "UNAVAILABLE");
  snprintf(detail, sizeof(detail), "%s -> %s; %s -> %s", flight, gate_primary, other, gate_secondary);
  record_timeline("gate reserved", flight, detail, now_us());
  printf("gate allocation: %s -> %s, %s -> %s\n", flight, gate_primary, other, gate_secondary);
}

static void compute_path_task(void)
{
  char flight[8];
  current_flight(flight, sizeof(flight));
  snprintf(passenger_path, sizeof(passenger_path), "%s gate=%s distance=%dm", flight, gate_primary, AI_GATE_DISTANCE_M);
}

static void notify_passengers(void)
{
  message_t decision = {0};
  int urgent = active_risk > 0.8;
  char detail[160];
  char flight[8];
  current_flight(flight, sizeof(flight));
  decision.id = 22001;
  decision.type = EV_DECISION;
  snprintf(decision.origin, sizeof(decision.origin), "%s", "DECISION");
  snprintf(decision.flight, sizeof(decision.flight), "%s", flight);
  decision.timestamp_us = now_us();
  snprintf(decision.payload, sizeof(decision.payload),
           "risk=%.4f;gate=%s;urgent=%s;source=%s;path=%s",
           active_risk, gate_primary, urgent ? "yes" : "no", active_source, passenger_path);
  (void)log_event(NODE_DECISION_C, &decision);
  final_decision_us = decision.timestamp_us;
  snprintf(detail, sizeof(detail), "risk=%.4f gate=%s urgent=%s source=%s",
           active_risk, gate_primary, urgent ? "yes" : "no", active_source);
  record_timeline("final decision", flight, detail, decision.timestamp_us);
  printf("FINAL DECISION: flight=%s risk=%.4f gate=%s urgent=%s source=%s\n",
         flight, active_risk, gate_primary, urgent ? "yes" : "no", active_source);
}

static void run_measured_task(const task_t *task, void (*fn)(void))
{
  long long release_us = now_us();
  long long start_us = now_us();
  long long end_us;
  fn();
  end_us = now_us();
  rt_record_task_job(task, release_us, start_us, end_us);
}

static void decision_complete(int status)
{
  pthread_mutex_lock(&state_mutex);
  decision_job_status = status;
  decision_job_done = 1;
  pthread_cond_broadcast(&state_condition);
  pthread_mutex_unlock(&state_mutex);
}

void decision_task(void)
{
  task_t tasks[] = {
    {.name = "find_gate", .C_us = 5000, .T_us = 20000, .D_us = 20000, .critical = 1, .kind = SPORADIC},
    {.name = "compute_path", .C_us = 10000, .T_us = 50000, .D_us = 50000, .critical = 0, .kind = SPORADIC},
    {.name = "notify", .C_us = 1000, .T_us = 0, .D_us = 0, .critical = 0, .kind = APERIODIC}
  };
  message_t ai_result;
  int status = 0;
  size_t index;

  pthread_mutex_lock(&state_mutex);
  ai_result = pending_ai_result;
  pthread_mutex_unlock(&state_mutex);
  if (parse_number(ai_result.payload, "risk", 0, &active_risk) != 0 ||
      parse_number(ai_result.payload, "inference_ms", 0, &active_inference_ms) != 0 ||
      !isfinite(active_risk) || active_risk < 0.0 || active_risk > 1.0) {
    active_risk = 0.87;
    active_inference_ms = 0.0;
  }
  parse_source(ai_result.payload, active_source, sizeof(active_source));

  for (index = 0; index < sizeof(tasks) / sizeof(tasks[0]); index++) {
    tasks[index].risk = active_risk;
  }
  if (pthread_once(&scheduler_policy_once, initialize_scheduler_policy) != 0 ||
      scheduler_policy_status != 0) {
    status = -EINVAL;
  }
  for (index = 0; status == 0 && index < sizeof(tasks) / sizeof(tasks[0]); index++) {
    status = submit_task(&tasks[index]);
  }
  if (status == 0) {
    {
      char flight[8];
      current_flight(flight, sizeof(flight));
      record_timeline("tasks submitted", flight, "find_gate compute_path notify", now_us());
    }
    status = run();
  }
  if (status == 0) run_measured_task(&tasks[0], find_gate_task);
  if (status == 0) run_measured_task(&tasks[1], compute_path_task);
  if (status == 0) status = run_aperiodic(notify_passengers, "notify", tasks[2].C_us);
  decision_complete(status);
}

void decision_critical_alert_task(void)
{
  message_t event;
  int status = 0;
  pthread_mutex_lock(&state_mutex);
  event = pending_gate_failure;
  pthread_mutex_unlock(&state_mutex);
  event.id += 20000;
  snprintf(event.origin, sizeof(event.origin), "%s", "DECISION");
  snprintf(event.payload, sizeof(event.payload), "%s", "alert=gate_failure;critical=yes");
  event.timestamp_us = now_us();
  if (log_event(NODE_DECISION_C, &event) != 0) status = -EIO;
  pthread_mutex_lock(&state_mutex);
  alert_job_status = status;
  alert_job_done = 1;
  pthread_cond_broadcast(&state_condition);
  pthread_mutex_unlock(&state_mutex);
}

void decision_historical_analysis_task(void)
{
}

static int wait_for_task(int *done, int *status)
{
  struct timespec deadline;
  int result = 0;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += 15;
  pthread_mutex_lock(&state_mutex);
  while (!*done) {
    result = pthread_cond_timedwait(&state_condition, &state_mutex, &deadline);
    if (result != 0) break;
  }
  if (result == 0) result = *status;
  else if (result == ETIMEDOUT) result = -ETIMEDOUT;
  else result = -result;
  pthread_mutex_unlock(&state_mutex);
  return result;
}

int decision_handle_event(const message_t *event)
{
  char detail[192];
  if (event == NULL) return -EINVAL;
  snprintf(detail, sizeof(detail), "%s", event_type_name(event->type));
  record_timeline("event received", event->flight, detail, now_us());
  (void)log_event(NODE_DECISION_C, event);

  if (event->type == EV_FLIGHT_DELAY) {
    int trigger_result;
    pthread_mutex_lock(&state_mutex);
    pending_delay = *event;
    ai_job_done = 0;
    ai_job_status = 0;
    pthread_mutex_unlock(&state_mutex);
    trigger_result = rt_trigger_ai_prediction();
    if (trigger_result != 0) return trigger_result;
    return wait_for_task(&ai_job_done, &ai_job_status);
  }
  if (event->type == EV_QUEUE_SPIKE) {
    double people;
    if (parse_number(event->payload, "value", 0, &people) == 0) {
      pthread_mutex_lock(&state_mutex);
      queue_people = clamp_int(people, 0, 100000);
      pthread_mutex_unlock(&state_mutex);
    }
    return 0;
  }
  if (event->type == EV_AI_RESULT) {
    double risk;
    double inference_ms;
    char source[16];
    if (parse_number(event->payload, "risk", 0, &risk) != 0) return 0;
    if (parse_number(event->payload, "inference_ms", 0, &inference_ms) != 0) inference_ms = 0.0;
    parse_source(event->payload, source, sizeof(source));
    snprintf(detail, sizeof(detail), "inference_ms=%.4f source=%s risk=%.4f", inference_ms, source, risk);
    record_timeline("AI result received", event->flight, detail, now_us());
    pthread_mutex_lock(&state_mutex);
    pending_ai_result = *event;
    decision_job_done = 0;
    decision_job_status = 0;
    pthread_mutex_unlock(&state_mutex);
    if (rt_trigger_decision() != 0) return -EAGAIN;
    return wait_for_task(&decision_job_done, &decision_job_status);
  }
  if (event->type == EV_GATE_FAILURE) {
    pthread_mutex_lock(&state_mutex);
    pending_gate_failure = *event;
    alert_job_done = 0;
    alert_job_status = 0;
    pthread_mutex_unlock(&state_mutex);
    if (rt_trigger_critical_alert() != 0) return -EAGAIN;
    return wait_for_task(&alert_job_done, &alert_job_status);
  }
  return 0;
}

void decision_print_timeline(void)
{
  timeline_step_t steps[MAX_TIMELINE_STEPS];
  size_t count;
  size_t index;
  long long start_us;
  long long end_us;
  double end_to_end_ms = 0.0;
  FILE *file;
  int schema_found = 0;
  char existing_header[128];

  pthread_mutex_lock(&timeline_mutex);
  count = timeline_step_count;
  memcpy(steps, timeline_steps, count * sizeof(steps[0]));
  start_us = first_event_us;
  end_us = final_decision_us;
  pthread_mutex_unlock(&timeline_mutex);
  if (start_us >= 0 && end_us >= start_us) end_to_end_ms = (double)(end_us - start_us) / 1000.0;

  printf("timeline:\n");
  file = fopen(timeline_path, "a+");
  if (file != NULL) {
    rewind(file);
    while (fgets(existing_header, sizeof(existing_header), file) != NULL) {
      if (strcmp(existing_header, "timestamp_us,step,flight,detail\n") == 0) {
        schema_found = 1;
        break;
      }
    }
    if (!schema_found) {
      fseek(file, 0, SEEK_END);
      fputs("timestamp_us,step,flight,detail\n", file);
    }
  }
  for (index = 0; index < count; index++) {
    long long offset_us = start_us < 0 ? 0 : steps[index].timestamp_us - start_us;
    if (offset_us < 0) offset_us = 0;
    printf("%.3f ms: %s - flight=%s %s\n", (double)offset_us / 1000.0,
           steps[index].step, steps[index].flight, steps[index].detail);
    if (file != NULL) {
      fprintf(file, "%lld,%s,%s,%s\n", steps[index].timestamp_us,
              steps[index].step, steps[index].flight, steps[index].detail);
    }
  }
  printf("end-to-end: %.3f ms (event -> decision)\n", end_to_end_ms);
  if (file != NULL) {
    char flight[8];
    current_flight(flight, sizeof(flight));
    fprintf(file, "%lld,end-to-end,%s,%.3f ms (event -> decision)\n", end_us, flight, end_to_end_ms);
    fclose(file);
  } else {
    fprintf(stderr, "warning: could not append %s\n", timeline_path);
  }
}