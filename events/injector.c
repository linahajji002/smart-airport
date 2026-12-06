#define _POSIX_C_SOURCE 200809L
#include "events.h"
#include "../common/log.h"
#include "../common/util.h"
#include "../network/net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int next_message_id = 1;

static int parse_event_type(const char *text, event_type_t *type)
{
  if (strcmp(text, "DELAY") == 0) *type = EV_FLIGHT_DELAY;
  else if (strcmp(text, "GATE_FAILURE") == 0) *type = EV_GATE_FAILURE;
  else if (strcmp(text, "QUEUE_SPIKE") == 0) *type = EV_QUEUE_SPIKE;
  else if (strcmp(text, "AI_RESULT") == 0) *type = EV_AI_RESULT;
  else if (strcmp(text, "DECISION") == 0) *type = EV_DECISION;
  else return -EINVAL;
  return 0;
}

int inject(const message_t *event)
{
  int result;
  if (event == NULL) return -EINVAL;
  result = log_event(NODE_FLIGHTS_A, event);
  if (result != 0) return result;
  return send_msg(NODE_DECISION_C, event);
}

static int wait_until_us(long long target_us)
{
  struct timespec target;
  target.tv_sec = (time_t)(target_us / 1000000LL);
  target.tv_nsec = (long)(target_us % 1000000LL) * 1000L;
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target, NULL) == EINTR) {
  }
  return 0;
}

int load_scenario(const char *file_name)
{
  FILE *file;
  char line[512];
  long multiplier = 1;
  long long start_us;
  int result = 0;

  if (file_name == NULL) return -EINVAL;
  file = fopen(file_name, "r");
  if (file == NULL) return -errno;
  start_us = now_us();
  if (start_us < 0) {
    fclose(file);
    return -errno;
  }

  while (fgets(line, sizeof(line), file) != NULL) {
    char *fields[4];
    char *cursor;
    char *end;
    long long t_ms;
    event_type_t type;
    message_t event = {0};
    int index;

    line[strcspn(line, "\r\n")] = '\0';
    cursor = line;
    while (*cursor == ' ' || *cursor == '\t') cursor++;
    if (*cursor == '\0' || *cursor == '#') continue;
    if (strncmp(cursor, "RATE_MULTIPLIER=", 16) == 0) {
      multiplier = strtol(cursor + 16, &end, 10);
      if (*end != '\0' || multiplier < 1) { result = -EINVAL; break; }
      continue;
    }
    fields[0] = strtok(cursor, ";");
    for (index = 1; index < 4; index++) fields[index] = strtok(NULL, ";");
    if (fields[0] == NULL || fields[1] == NULL || fields[2] == NULL || fields[3] == NULL || strtok(NULL, ";") != NULL) {
      result = -EINVAL;
      break;
    }
    t_ms = strtoll(fields[0], &end, 10);
    if (*end != '\0' || t_ms < 0 || parse_event_type(fields[1], &type) != 0) { result = -EINVAL; break; }

    event.id = next_message_id++;
    event.type = type;
    snprintf(event.origin, sizeof(event.origin), "%s", type == EV_AI_RESULT ? "AI" : "FLIGHTS");
    snprintf(event.flight, sizeof(event.flight), "%s", fields[2]);
    snprintf(event.payload, sizeof(event.payload), "value=%s", fields[3]);
    event.timestamp_us = start_us + t_ms * 1000LL / multiplier;
    wait_until_us(event.timestamp_us);
    result = inject(&event);
    if (result != 0) break;
  }
  if (ferror(file) && result == 0) result = -EIO;
  fclose(file);
  return result;
}