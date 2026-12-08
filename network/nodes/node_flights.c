#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long long send_timestamp_us(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
}

static char *trim(char *text)
{
    char *end;
    while (*text != '\0' && isspace((unsigned char)*text)) text++;
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    return text;
}

static int event_type(const char *text, event_type_t *type)
{
    if (strcmp(text, "DELAY") == 0) *type = EV_FLIGHT_DELAY;
    else if (strcmp(text, "GATE_FAILURE") == 0) *type = EV_GATE_FAILURE;
    else if (strcmp(text, "QUEUE_SPIKE") == 0) *type = EV_QUEUE_SPIKE;
    else if (strcmp(text, "AI_RESULT") == 0) *type = EV_AI_RESULT;
    else if (strcmp(text, "DECISION") == 0) *type = EV_DECISION;
    else return -EINVAL;
    return 0;
}

static void sleep_ms(int milliseconds)
{
    struct timespec delay = {
        milliseconds / 1000,
        (milliseconds % 1000) * 1000000L
    };
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
    }
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "events/scenarios/normal.txt";
    FILE *file = fopen(path, "r");
    char line[512];
    int line_number = 0;
    int message_id = 1;
    double multiplier = 1.0;
    const char *env_multiplier = getenv("RATE_MULTIPLIER");
    int result = 0;
    if (file == NULL) {
        fprintf(stderr, "node_flights: cannot open %s\n", path);
        return 1;
    }
    if (env_multiplier != NULL && env_multiplier[0] != '\0') {
        char *end;
        double parsed = strtod(env_multiplier, &end);
        if (parsed > 0.0 && *end == '\0') multiplier = parsed;
    }
    setenv("NET_NODE", "0", 1);
    printf("[P5 Node A] replay=%s rate=%.2f\n", path, multiplier);
    while (fgets(line, sizeof(line), file) != NULL) {
        char *cursor = trim(line);
        char *fields[4];
        char *separator;
        int field_index;
        int t_ms;
        event_type_t type;
        message_t message;
        if (*cursor == '\0' || *cursor == '#') continue;
        if (strncmp(cursor, "RATE_MULTIPLIER=", 16) == 0) continue;
        fields[0] = cursor;
        for (field_index = 1; field_index < 4; field_index++) {
            separator = strchr(fields[field_index - 1], ';');
            if (separator == NULL) break;
            *separator = '\0';
            fields[field_index] = separator + 1;
        }
        if (field_index != 4) {
            fprintf(stderr, "[P5 Node A] bad line %d\n", ++line_number);
            result = 1;
            break;
        }
        for (field_index = 0; field_index < 4; field_index++) {
            fields[field_index] = trim(fields[field_index]);
        }
        t_ms = atoi(fields[0]);
        if (event_type(fields[1], &type) != 0) {
            fprintf(stderr, "[P5 Node A] unknown event at line %d\n", ++line_number);
            result = 1;
            break;
        }
        if (type == EV_FLIGHT_DELAY) {
            int delay = atoi(fields[3]);
            int threshold = 10;
            const char *threshold_text = getenv("DELAY_THRESHOLD_MIN");
            char *end;
            if (threshold_text != NULL && threshold_text[0] != '\0') {
                long parsed = strtol(threshold_text, &end, 10);
                if (*end == '\0' && parsed >= 0) threshold = (int)parsed;
            }
            if (delay < threshold) continue;
        }
        memset(&message, 0, sizeof(message));
        message.id = message_id++;
        message.type = type;
        snprintf(message.origin, sizeof(message.origin), "%s", "FLIGHTS");
        snprintf(message.flight, sizeof(message.flight), "%s", fields[2]);
        message.timestamp_us = send_timestamp_us();
        snprintf(message.payload, sizeof(message.payload),
                 "value=%s;stage=direct", fields[3]);
        if (send_msg(NODE_DECISION_C, &message) != 0) {
            fprintf(stderr, "[P5 Node A] send failed id=%d\n", message.id);
            result = 1;
        } else {
            printf("[P5 Node A] sent id=%d type=%d flight=%s\n",
                   message.id, (int)message.type, message.flight);
        }
        sleep_ms((int)((double)t_ms / multiplier) > 0 ? 20 : 0);
        line_number++;
    }
    fclose(file);
    (void)net_shutdown();
    return result;
}
