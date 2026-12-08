#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    int id;
    const char *flight;
    int status;
} request_t;

static long long monotonic_us(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
    return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
}

static void sleep_ms(long milliseconds)
{
    struct timespec delay = {
        milliseconds / 1000,
        (milliseconds % 1000) * 1000000L
    };
    while (nanosleep(&delay, &delay) != 0) {
    }
}

static void fill_request(message_t *message, const request_t *request)
{
    memset(message, 0, sizeof(*message));
    message->id = request->id;
    message->type = EV_FLIGHT_DELAY;
    snprintf(message->origin, sizeof(message->origin), "%s", "FLIGHTS");
    snprintf(message->flight, sizeof(message->flight), "%s", request->flight);
    snprintf(message->payload, sizeof(message->payload),
             "value=20;delay=20;connections=35;time_left=35;"
             "gate_distance=600;security_wait=18");
}

static void *send_request(void *argument)
{
    request_t *request = argument;
    message_t message;
    fill_request(&message, request);
    request->status = send_msg(NODE_AI_B, &message);
    return NULL;
}

int main(int argc, char **argv)
{
    request_t requests[3] = {
        {701, "TU701", -1},
        {702, "TU702", -1},
        {703, "TU703", -1}
    };
    pthread_t threads[3];
    int failures = 0;
    int index;
    if (argc != 2) return 2;
    (void)setenv("NET_MODE", "tcp", 1);
    (void)setenv("NET_NODE", "0", 1);

    if (strcmp(argv[1], "down") == 0) {
        long long duration_us = -1;
        int attempt;
        message_t warmup;
        fill_request(&warmup, &requests[0]);
        (void)send_msg(NODE_AI_B, &warmup);
        sleep_ms(10);
        for (attempt = 0; attempt < 1000; attempt++) {
            message_t message;
            long long started;
            fill_request(&message, &requests[0]);
            started = monotonic_us();
            requests[0].status = send_msg(NODE_AI_B, &message);
            duration_us = monotonic_us() - started;
            if (requests[0].status == -EHOSTUNREACH) break;
            sleep_ms(1);
        }
        if (requests[0].status != -EHOSTUNREACH ||
            duration_us < 0 || duration_us >= 1000) failures++;
        printf("ai_client_test down: %s status=%d send_msg_us=%lld "
               "threshold_us=1000\n",
               failures == 0 ? "PASS" : "FAIL",
               requests[0].status, duration_us);
        (void)net_shutdown();
        return failures == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "malformed") == 0) {
        long long dropped = 0;
        int attempt;
        for (attempt = 0; attempt < 2000; attempt++) {
            send_request(&requests[0]);
            if (requests[0].status == 0) break;
            sleep_ms(1);
        }
        if (requests[0].status != 0) failures++;
        for (attempt = 0; attempt < 2000 && dropped == 0; attempt++) {
            (void)net_get_stats(NULL, &dropped, NULL, NULL);
            if (dropped == 0) sleep_ms(1);
        }
        if (dropped == 0) failures++;
        printf("ai_client_test malformed: %s send_status=%d async_drops=%lld\n",
               failures == 0 ? "PASS" : "FAIL",
               requests[0].status, dropped);
        (void)net_shutdown();
        return failures == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "reconnect") == 0) {
        int attempt;
        send_request(&requests[0]);
        sleep_ms(100);
        printf("ai_client_test reconnect: waiting for peer restart "
               "initial_send_status=%d\n", requests[0].status);
        (void)fflush(stdout);
        if (requests[0].status != 0) {
            for (attempt = 0; attempt < 5000; attempt++) {
                send_request(&requests[0]);
                if (requests[0].status == 0) break;
                sleep_ms(1);
            }
            if (requests[0].status != 0) failures++;
        }
        {
            message_t response;
            if (recv_msg(NODE_DECISION_C, &response) != 0 ||
                response.id != requests[0].id) failures++;
            printf("ai_client_test reconnect: %s failures=%d response_id=%d\n",
                   failures == 0 ? "PASS" : "FAIL", failures,
                   failures == 0 ? response.id : -1);
        }
        (void)net_shutdown();
        return failures == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "single") == 0) {
        message_t response;
        send_request(&requests[0]);
        if (requests[0].status != 0 ||
            recv_msg(NODE_DECISION_C, &response) != 0 ||
            response.id != requests[0].id) failures++;
        printf("ai_client_test restarted: %s failures=%d id=%d\n",
               failures == 0 ? "PASS" : "FAIL", failures,
               failures == 0 ? response.id : -1);
        (void)net_shutdown();
        return failures == 0 ? 0 : 1;
    }

    for (index = 0; index < 3; index++) {
        if (pthread_create(&threads[index], NULL, send_request,
                           &requests[index]) != 0) return 1;
    }
    for (index = 0; index < 3; index++) {
        pthread_join(threads[index], NULL);
        if (requests[index].status != 0) failures++;
    }
    for (index = 0; index < 3; index++) {
        message_t response;
        int status = recv_msg(NODE_DECISION_C, &response);
        if (status != 0) {
            failures++;
            continue;
        }
        if (response.type != EV_AI_RESULT ||
            (response.id != 701 && response.id != 702 && response.id != 703)) {
            failures++;
        }
        printf("ai_client_test response: id=%d flight=%s\n",
               response.id, response.flight);
    }
    printf("ai_client_test concurrent: %s failures=%d flights=TU701,TU702,TU703\n",
           failures == 0 ? "PASS" : "FAIL", failures);
    (void)net_shutdown();
    return failures == 0 ? 0 : 1;
}
