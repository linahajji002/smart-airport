#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int local_test(void)
{
    message_t sent;
    message_t received;
    memset(&sent, 0, sizeof(sent));
    sent.id = 99;
    sent.type = EV_GATE_FAILURE;
    snprintf(sent.origin, sizeof(sent.origin), "%s", "TEST");
    snprintf(sent.flight, sizeof(sent.flight), "%s", "TU701");
    snprintf(sent.payload, sizeof(sent.payload), "%s", "value=G12");
    if (send_msg(NODE_DECISION_C, &sent) != 0) return 1;
    if (recv_msg(NODE_DECISION_C, &received) != 0) return 1;
    if (received.id != sent.id || strcmp(received.payload, sent.payload) != 0) return 1;
    printf("net_tcp_test local: PASS id=%d\n", received.id);
    (void)net_shutdown();
    return 0;
}

static int server_test(void)
{
    message_t received;
    int result = recv_msg(NODE_DECISION_C, &received);
    if (result != 0) {
        fprintf(stderr, "net_tcp_test server recv failed: %d\n", result);
        return 1;
    }
    printf("net_tcp_test server: PASS id=%d flight=%s payload=%s\n",
           received.id, received.flight, received.payload);
    (void)net_shutdown();
    return 0;
}

static int client_test(void)
{
    message_t sent;
    memset(&sent, 0, sizeof(sent));
    sent.id = 100;
    sent.type = EV_FLIGHT_DELAY;
    snprintf(sent.origin, sizeof(sent.origin), "%s", "FLIGHTS");
    snprintf(sent.flight, sizeof(sent.flight), "%s", "TU701");
    sent.timestamp_us = 123456789;
    snprintf(sent.payload, sizeof(sent.payload), "%s", "value=20;stage=detected");
    if (send_msg(NODE_DECISION_C, &sent) != 0) {
        fprintf(stderr, "net_tcp_test client send failed\n");
        return 1;
    }
    printf("net_tcp_test client: PASS id=%d\n", sent.id);
    (void)net_shutdown();
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    if (strcmp(argv[1], "local") == 0) return local_test();
    if (strcmp(argv[1], "server") == 0) return server_test();
    if (strcmp(argv[1], "client") == 0) return client_test();
    return 2;
}
