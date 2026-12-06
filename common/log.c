#define _POSIX_C_SOURCE 200809L
#include "log.h"
#include "util.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t log_start_once = PTHREAD_ONCE_INIT;
static long long log_start_us;

static void set_log_start(void)
{
  long long started = now_us();
  log_start_us = started < 0 ? 0 : started;
}

const char *node_name(node_id_t node)
{
  switch (node) {
    case NODE_FLIGHTS_A: return "FLIGHTS_A";
    case NODE_AI_B: return "AI_B";
    case NODE_DECISION_C: return "DECISION_C";
    case NODE_PASSENGERS: return "PASSENGERS";
    default: return "UNKNOWN";
  }
}

const char *event_type_name(event_type_t type)
{
  switch (type) {
    case EV_FLIGHT_DELAY: return "FLIGHT_DELAY";
    case EV_GATE_FAILURE: return "GATE_FAILURE";
    case EV_QUEUE_SPIKE: return "QUEUE_SPIKE";
    case EV_AI_RESULT: return "AI_RESULT";
    case EV_DECISION: return "DECISION";
    default: return "UNKNOWN";
  }
}

static void write_csv_field(FILE *file, const char *value)
{
  const unsigned char *cursor = (const unsigned char *)value;
  fputc('"', file);
  while (*cursor != '\0') {
    if (*cursor == '"') {
      fputc('"', file);
    }
    fputc(*cursor, file);
    cursor++;
  }
  fputc('"', file);
}

int log_event(node_id_t node, const message_t *msg)
{
  FILE *file;
  long long logged_at;
  int result = 0;

  if (msg == NULL || node < 0 || node >= NODE_COUNT) {
    return -EINVAL;
  }
  pthread_once(&log_start_once, set_log_start);
  logged_at = now_us();
  if (logged_at < 0) {
    return -errno;
  }

  pthread_mutex_lock(&log_mutex);
  {
    long long relative_us = logged_at - log_start_us;
    if (relative_us < 0) relative_us = 0;
    printf("[+%lld.%03lld ms] node=%s type=%s flight=%s id=%d payload=%s\n",
           relative_us / 1000LL, relative_us % 1000LL,
           node_name(node), event_type_name(msg->type), msg->flight, msg->id, msg->payload);
    (void)fflush(stdout);
  }
  file = fopen("results/events.csv", "a+");
  if (file == NULL) {
    result = -errno;
  } else {
    if (fseek(file, 0, SEEK_END) == 0 && ftell(file) == 0) {
      fputs("logged_at_us,message_timestamp_us,node,id,type,origin,flight,payload\n", file);
    }
    fprintf(file, "%lld,%lld,", logged_at, msg->timestamp_us);
    write_csv_field(file, node_name(node));
    fprintf(file, ",%d,", msg->id);
    write_csv_field(file, event_type_name(msg->type));
    fputc(',', file);
    write_csv_field(file, msg->origin);
    fputc(',', file);
    write_csv_field(file, msg->flight);
    fputc(',', file);
    write_csv_field(file, msg->payload);
    fputc('\n', file);
    if (fflush(file) != 0) {
      result = -errno;
    }
    fclose(file);
  }
  pthread_mutex_unlock(&log_mutex);
  return result;
}