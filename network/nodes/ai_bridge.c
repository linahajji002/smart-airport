#define _POSIX_C_SOURCE 200809L

#include "ai_bridge.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int payload_number(const char *payload, const char *key, int *value)
{
    char field[32];
    const char *start;
    char *end;
    long parsed;
    int length = snprintf(field, sizeof(field), "%s=", key);
    if (length <= 0 || length >= (int)sizeof(field)) return -1;
    start = strstr(payload, field);
    if (start == NULL) return -1;
    start += (size_t)length;
    errno = 0;
    parsed = strtol(start, &end, 10);
    if (end == start || errno == ERANGE || parsed < 0) return -1;
    *value = (int)parsed;
    return 0;
}

int ai_message_to_request(const message_t *message, char *line, size_t capacity)
{
    int delay = 20;
    int connections = 35;
    int time_left = 35;
    int gate_distance = 600;
    int security_wait = 18;
    int length;
    if (message == NULL || line == NULL || capacity == 0) return -EINVAL;
    (void)payload_number(message->payload, "delay", &delay);
    (void)payload_number(message->payload, "connections", &connections);
    (void)payload_number(message->payload, "time_left", &time_left);
    (void)payload_number(message->payload, "gate_distance", &gate_distance);
    (void)payload_number(message->payload, "security_wait", &security_wait);
    length = snprintf(line, capacity,
        "{\"id\":%d,\"flight\":\"%s\",\"delay\":%d,\"connections\":%d,"
        "\"time_left\":%d,\"gate_distance\":%d,\"security_wait\":%d}\n",
        message->id, message->flight, delay, connections, time_left,
        gate_distance, security_wait);
    if (length <= 0) return -EIO;
    if ((size_t)length >= capacity) return -EMSGSIZE;
    return length;
}

static int json_int(const char *line, const char *key, int *value)
{
    char field[32];
    const char *start;
    char *end;
    long parsed;
    int length = snprintf(field, sizeof(field), "\"%s\":", key);
    if (length <= 0 || length >= (int)sizeof(field)) return -1;
    start = strstr(line, field);
    if (start == NULL) return -1;
    start += (size_t)length;
    errno = 0;
    parsed = strtol(start, &end, 10);
    if (end == start || errno == ERANGE) return -1;
    *value = (int)parsed;
    return 0;
}

static int json_long_long(const char *line, const char *key, long long *value)
{
    char field[32];
    const char *start;
    char *end;
    long long parsed;
    int length = snprintf(field, sizeof(field), "\"%s\":", key);
    if (length <= 0 || length >= (int)sizeof(field)) return -1;
    start = strstr(line, field);
    if (start == NULL) return -1;
    start += (size_t)length;
    errno = 0;
    parsed = strtoll(start, &end, 10);
    if (end == start || errno == ERANGE) return -1;
    *value = parsed;
    return 0;
}

static int json_double(const char *line, const char *key, double *value)
{
    char field[32];
    const char *start;
    char *end;
    int length = snprintf(field, sizeof(field), "\"%s\":", key);
    if (length <= 0 || length >= (int)sizeof(field)) return -1;
    start = strstr(line, field);
    if (start == NULL) return -1;
    start += (size_t)length;
    errno = 0;
    *value = strtod(start, &end);
    if (end == start || errno == ERANGE) return -1;
    return 0;
}

static int json_string(const char *line, const char *key,
                       char *value, size_t capacity)
{
    char field[32];
    const char *start;
    const char *end;
    size_t length;
    int field_length = snprintf(field, sizeof(field), "\"%s\":\"", key);
    if (field_length <= 0 || field_length >= (int)sizeof(field)) return -1;
    start = strstr(line, field);
    if (start == NULL) return -1;
    start += (size_t)field_length;
    end = strchr(start, '"');
    if (end == NULL) return -1;
    length = (size_t)(end - start);
    if (length >= capacity) length = capacity - 1;
    memcpy(value, start, length);
    value[length] = '\0';
    return 0;
}

int ai_response_to_message(const char *line, message_t *message)
{
    int id;
    double risk;
    double inference_ms;
    long long ts = 0;
    char flight[8];
    if (line == NULL || message == NULL) return -EINVAL;
    if (strchr(line, '\n') != NULL) return -EINVAL;
    if (strlen(line) > 4095) return -EMSGSIZE;
    if (json_int(line, "id", &id) != 0 ||
        json_string(line, "flight", flight, sizeof(flight)) != 0 ||
        json_double(line, "risk", &risk) != 0 ||
        json_double(line, "inference_ms", &inference_ms) != 0 ||
        risk < 0.0 || risk > 1.0 || inference_ms < 0.0) {
        return -EBADMSG;
    }
    (void)json_long_long(line, "ts", &ts);
    memset(message, 0, sizeof(*message));
    message->id = id;
    message->type = EV_AI_RESULT;
    snprintf(message->origin, sizeof(message->origin), "%s", "AI");
    snprintf(message->flight, sizeof(message->flight), "%s", flight);
    message->timestamp_us = ts;
    snprintf(message->payload, sizeof(message->payload),
             "risk=%.4f;inference_ms=%.4f;source=server",
             risk, inference_ms);
    return 0;
}
