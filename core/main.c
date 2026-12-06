#define _POSIX_C_SOURCE 200809L
#include "rt.h"
#include "decision.h"
#include "../common/log.h"
#include "../common/util.h"
#include "../events/events.h"
#include "../network/net.h"
#include "../resources/resources.h"
#include "../scheduler/scheduler.h"

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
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
#define STOP_MESSAGE_ID (-1)

#if 0
typedef struct {
  long long timestamp_us;
  char step[32];
  char details[128];
} timeline_step_t;

static timeline_step_t timeline_steps[MAX_TIMELINE_STEPS];
static size_t timeline_step_count;
static long long first_event_us = -1;
static long long final_decision_us = -1;
static char reserved_gate[16] = "UNAVAILABLE";
static char passenger_path[96] = "not calculated";
static int decision_worker_status;

static void add_timeline_step(const char *step, const char *details, long long timestamp_us)
{
  timeline_step_t *entry;
  if (timeline_step_count >= MAX_TIMELINE_STEPS) return;
  if (first_event_us < 0) first_event_us = timestamp_us;
  entry = &timeline_steps[timeline_step_count++];
  entry->timestamp_us = timestamp_us;
  snprintf(entry->step, sizeof(entry->step), "%s", step);
  snprintf(entry->details, sizeof(entry->details), "%s", details);
}

static void add_event_received(const message_t *event)
{
  char details[128];
  long long received_us = now_us();
  if (first_event_us < 0) first_event_us = received_us;
  snprintf(details, sizeof(details), "%s %s", event_type_name(event->type), event->flight);
  add_timeline_step("event received", details, received_us);
  (void)log_event(NODE_DECISION_C, event);
}

static void sleep_ms(long milliseconds)
{
  struct timespec duration = {milliseconds / 1000, (milliseconds % 1000) * 1000000L};
  while (nanosleep(&duration, &duration) != 0 && errno == EINTR) {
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
    if (attempt < 19) sleep_ms(50);
  }
  return -1;
}

static int send_all(int socket_fd, const char *data, size_t length)
{
  size_t sent = 0;
  while (sent < length) {
    ssize_t count = send(socket_fd, data + sent, length - sent, MSG_NOSIGNAL);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return -1;
    sent += (size_t)count;
  }
  return 0;
}

static int receive_line(int socket_fd, char *line, size_t capacity)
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
  if (used + 1 >= capacity) return -1;
  line[used] = '\0';
  return used == 0 ? -1 : 0;
}

static int parse_json_number(const char *json, const char *key, double *value)
{
  char field[32];
  const char *start;
  char *end;
  if (snprintf(field, sizeof(field), "\"%s\":", key) >= (int)sizeof(field)) return -1;
  start = strstr(json, field);
  if (start == NULL) return -1;
  start += strlen(field);
  *value = strtod(start, &end);
  return end == start || errno == ERANGE ? -1 : 0;
}

static int request_ai_risk(const message_t *event, double *risk, double *inference_ms)
{
  char request[256];
  char response[512];
  int request_length;
  int socket_fd = connect_ai_server();
  int result = -1;

  if (socket_fd < 0) {
    fprintf(stderr, "warning: AI server at 127.0.0.1:%d is unavailable; using risk=0.87\n", PORT_AI);
    add_timeline_step("AI request sent", "server unavailable; fixed fallback used", now_us());
    *risk = 0.87;
    *inference_ms = 0.0;
    return 0;
  }

  request_length = snprintf(request, sizeof(request),
      "{\"id\":%d,\"flight\":\"%s\",\"delay\":20,\"connections\":35,\"time_left\":35,\"gate_distance\":600,\"security_wait\":18}\n",
      event->id, event->flight);
  if (request_length > 0 && request_length < (int)sizeof(request) &&
      send_all(socket_fd, request, (size_t)request_length) == 0) {
    add_timeline_step("AI request sent", "TU701 delay=20 connections=35 time_left=35 gate_distance=600 security_wait=18", now_us());
    if (receive_line(socket_fd, response, sizeof(response)) == 0 &&
        parse_json_number(response, "risk", risk) == 0 &&
        parse_json_number(response, "inference_ms", inference_ms) == 0 &&
        *risk >= 0.0 && *risk <= 1.0 && *inference_ms >= 0.0) {
      result = 0;
    }
  }
  close(socket_fd);

  if (result != 0) {
    fprintf(stderr, "warning: invalid or unavailable AI response; using risk=0.87\n");
    *risk = 0.87;
    *inference_ms = 0.0;
    if (request_length <= 0 || request_length >= (int)sizeof(request)) {
      add_timeline_step("AI request sent", "request failed; fixed fallback used", now_us());
    }
  }
  return 0;
}

static int parse_payload_number(const char *payload, const char *key, double *value)
{
  char field[32];
  const char *start;
  char *end;
  if (snprintf(field, sizeof(field), "%s=", key) >= (int)sizeof(field)) return -1;
  start = strstr(payload, field);
  if (start == NULL) return -1;
  start += strlen(field);
  *value = strtod(start, &end);
  return end == start || errno == ERANGE ? -1 : 0;
}

static void queue_ai_result(const message_t *request_event)
{
  static int next_ai_message_id = 10000;
  message_t result = {0};
  double risk;
  double inference_ms;

  (void)request_ai_risk(request_event, &risk, &inference_ms);
  result.id = next_ai_message_id++;
  result.type = EV_AI_RESULT;
  snprintf(result.origin, sizeof(result.origin), "%s", "AI");
  snprintf(result.flight, sizeof(result.flight), "%s", request_event->flight);
  result.timestamp_us = now_us();
  snprintf(result.payload, sizeof(result.payload), "risk=%.4f;inference_ms=%.4f;source=ai_tcp", risk, inference_ms);
  if (send_msg(NODE_DECISION_C, &result) != 0) {
    fprintf(stderr, "warning: could not queue AI result for %s\n", request_event->flight);
  }
}

static int find_gate_task(void)
{
  message_t gate_event = {0};
  int result = reserve_gate("TU701", reserved_gate, sizeof(reserved_gate));
  if (result != 0) {
    snprintf(reserved_gate, sizeof(reserved_gate), "%s", "UNAVAILABLE");
    return result;
  }
  gate_event.id = 20001;
  gate_event.type = EV_DECISION;
  snprintf(gate_event.origin, sizeof(gate_event.origin), "%s", "DECISION");
  snprintf(gate_event.flight, sizeof(gate_event.flight), "%s", "TU701");
  gate_event.timestamp_us = now_us();
  snprintf(gate_event.payload, sizeof(gate_event.payload), "action=GATE_RESERVED;gate=%s", reserved_gate);
  (void)log_event(NODE_DECISION_C, &gate_event);
  add_timeline_step("gate reserved", "TU701 gate=G15", gate_event.timestamp_us);
  printf("gate reserved: flight=TU701 gate=%s\n", reserved_gate);
  return 0;
}

static void compute_passenger_path_task(void)
{
  snprintf(passenger_path, sizeof(passenger_path), "gate %s to connection transfer", reserved_gate);
}

static int submit_and_run_decision_tasks(double risk, double inference_ms)
{
  task_t tasks[] = {
    {.name = "find_gate", .C_us = 5000, .T_us = 20000, .D_us = 20000, .critical = 1, .kind = SPORADIC},
    {.name = "compute_path", .C_us = 10000, .T_us = 50000, .D_us = 50000, .critical = 0, .kind = SPORADIC},
    {.name = "notify", .C_us = 20000, .T_us = 100000, .D_us = 100000, .critical = 1, .kind = SPORADIC}
  };
  message_t final_decision = {0};
  int index;
  int gate_result;
  int urgent = risk > 0.8;

  if (set_policy(AI) != 0) return -1;
  for (index = 0; index < (int)(sizeof(tasks) / sizeof(tasks[0])); index++) {
    if (submit_task(&tasks[index]) != 0) return -1;
  }
  add_timeline_step("tasks submitted", "find_gate compute_path notify", now_us());
  if (run() != 0) return -1;

  gate_result = find_gate_task();
  if (gate_result != 0) fprintf(stderr, "warning: no gate available for TU701\n");
  compute_passenger_path_task();

  final_decision.id = 20002;
  final_decision.type = EV_DECISION;
  snprintf(final_decision.origin, sizeof(final_decision.origin), "%s", "DECISION");
  snprintf(final_decision.flight, sizeof(final_decision.flight), "%s", "TU701");
  final_decision.timestamp_us = now_us();
  snprintf(final_decision.payload, sizeof(final_decision.payload),
           "risk=%.4f;inference_ms=%.4f;gate=%s;urgent=%s;path=%s",
           risk, inference_ms, reserved_gate, urgent ? "yes" : "no", passenger_path);
  if (log_event(NODE_DECISION_C, &final_decision) != 0) {
    fprintf(stderr, "warning: failed to append final decision event\n");
  }
  final_decision_us = final_decision.timestamp_us;
  {
    char details[128];
    snprintf(details, sizeof(details), "flight=TU701 risk=%.4f gate=%s urgent=%s",
             risk, reserved_gate, urgent ? "yes" : "no");
    add_timeline_step("final decision", details, final_decision_us);
  }
  printf("FINAL DECISION: flight=TU701 risk=%.4f gate=%s urgent=%s\n",
         risk, reserved_gate, urgent ? "yes" : "no");
  return 0;
}

static void *decision_node_worker(void *unused)
{
  (void)unused;
  for (;;) {
    message_t event;
    if (recv_msg(NODE_DECISION_C, &event) != 0) {
      decision_worker_status = -1;
      break;
    }
    if (event.id == STOP_MESSAGE_ID) break;
    add_event_received(&event);
    if (event.type == EV_FLIGHT_DELAY) {
      queue_ai_result(&event);
    } else if (event.type == EV_AI_RESULT) {
      double risk;
      double inference_ms;
      if (parse_payload_number(event.payload, "risk", &risk) == 0 &&
          parse_payload_number(event.payload, "inference_ms", &inference_ms) == 0) {
        char details[128];
        snprintf(details, sizeof(details), "risk=%.4f inference_ms=%.4f", risk, inference_ms);
        add_timeline_step("AI result received", details, now_us());
        if (submit_and_run_decision_tasks(risk, inference_ms) != 0) decision_worker_status = -1;
      }
    }
  }
  return NULL;
}

void print_timeline(void)
{
  FILE *file;
  size_t index;
  long length;
  double end_to_end_ms = 0.0;

  if (first_event_us >= 0 && final_decision_us >= first_event_us) {
    end_to_end_ms = (double)(final_decision_us - first_event_us) / 1000.0;
  }
  printf("timeline:\n");
  file = fopen("results/timeline.csv", "a+");
  if (file != NULL) {
    if (fseek(file, 0, SEEK_END) == 0) {
      length = ftell(file);
      if (length == 0) fputs("offset_ms,step,details\n", file);
    }
  }
  for (index = 0; index < timeline_step_count; index++) {
    double offset_ms = (double)(timeline_steps[index].timestamp_us - first_event_us) / 1000.0;
    if (offset_ms < 0.0) offset_ms = 0.0;
    printf("%.3f ms: %s - %s\n", offset_ms, timeline_steps[index].step, timeline_steps[index].details);
    if (file != NULL) fprintf(file, "%.3f,%s,%s\n", offset_ms, timeline_steps[index].step, timeline_steps[index].details);
  }
  printf("end-to-end: %.3f ms (event -> decision)\n", end_to_end_ms);
  if (file != NULL) {
    fprintf(file, "%.3f,end-to-end,event -> decision\n", end_to_end_ms);
    if (fclose(file) != 0) fprintf(stderr, "warning: failed to close results/timeline.csv\n");
  } else {
    fprintf(stderr, "warning: could not append results/timeline.csv\n");
  }
}
#endif

static int decision_worker_status;

static void *decision_node_worker(void *unused)
{
  (void)unused;
  for (;;) {
    message_t event;
    int result = recv_msg(NODE_DECISION_C, &event);
    if (result != 0) {
      decision_worker_status = result;
      break;
    }
    if (event.id == STOP_MESSAGE_ID) break;
    result = decision_handle_event(&event);
    if (result != 0) {
      fprintf(stderr, "decision node event failed: type=%s error=%d\n",
              event_type_name(event.type), result);
      decision_worker_status = result;
    }
  }
  return NULL;
}

int main(void)
{
  const char *metrics_path = getenv("RT_METRICS_FILE");
  const char *timeline_path = getenv("RT_TIMELINE_FILE");
  const char *scenario_path = getenv("RT_SCENARIO_FILE");
  pthread_t decision_thread;
  message_t start_event = {0};
  message_t stop_event = {0};
  int result;
  int scenario_result;
  int join_result;
  int shutdown_result;

  if (metrics_path == NULL) metrics_path = "results/task_metrics.csv";
  if (timeline_path == NULL) timeline_path = "results/timeline.csv";
  if (scenario_path == NULL) scenario_path = "events/scenarios/normal.txt";
  result = rt_set_metrics_path(metrics_path);
  if (result == 0) result = decision_set_timeline_path(timeline_path);
  if (result == 0) result = rt_init();
  if (result != 0) {
    fprintf(stderr, "runtime initialization failed: %d\n", result);
    return 1;
  }

  printf("RT_PRIORITY: default Linux scheduler; no real-time priority guarantees (SCHED_FIFO disabled).\n");
  start_event.id = 0;
  start_event.type = EV_DECISION;
  snprintf(start_event.origin, sizeof(start_event.origin), "%s", "RUNTIME");
  snprintf(start_event.flight, sizeof(start_event.flight), "%s", "NONE");
  start_event.timestamp_us = now_us();
  snprintf(start_event.payload, sizeof(start_event.payload), "%s", "runtime_started");
  (void)log_event(NODE_DECISION_C, &start_event);

  result = start_project_tasks();
  if (result != 0) {
    fprintf(stderr, "task startup failed: %d\n", result);
    (void)rt_shutdown();
    return 1;
  }
  result = pthread_create(&decision_thread, NULL, decision_node_worker, NULL);
  if (result != 0) {
    fprintf(stderr, "decision node startup failed: %d\n", result);
    (void)rt_shutdown();
    return 1;
  }

  scenario_result = load_scenario(scenario_path);
  stop_event.id = STOP_MESSAGE_ID;
  if (send_msg(NODE_DECISION_C, &stop_event) != 0) {
    fprintf(stderr, "failed to stop decision node\n");
    decision_worker_status = -1;
  }
  join_result = pthread_join(decision_thread, NULL);
  shutdown_result = rt_shutdown();
  decision_print_timeline();
  rt_print_summary();

  if (scenario_result != 0) fprintf(stderr, "scenario load failed: %d\n", scenario_result);
  if (join_result != 0) fprintf(stderr, "decision node join failed: %d\n", join_result);
  if (shutdown_result != 0) fprintf(stderr, "real-time shutdown failed: %d\n", shutdown_result);
  return scenario_result == 0 && join_result == 0 && shutdown_result == 0 && decision_worker_status == 0 ? 0 : 1;
}