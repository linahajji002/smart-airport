#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    message_t message;
    message_t received;
    int failures = 0;
    int index;
    long long dropped;

    memset(&message, 0, sizeof(message));
    message.id = 7;
    message.type = EV_DECISION;
    snprintf(message.origin, sizeof(message.origin), "%s", "TEST");
    snprintf(message.flight, sizeof(message.flight), "%s", "TU701");
    snprintf(message.payload, sizeof(message.payload), "%s", "value=ok");

    if (send_msg(NODE_FLIGHTS_A, NULL) != -EINVAL) failures++;
    if (recv_msg(NODE_COUNT, &received) != -EINVAL) failures++;

    for (index = 0; index < 16; index++) {
        if (send_msg(NODE_DECISION_C, &message) != 0) failures++;
    }
    if (send_msg(NODE_DECISION_C, &message) != -EAGAIN) failures++;
    if (net_get_stats(NULL, &dropped, NULL, NULL) != 0) failures++;
    if (dropped != 1) failures++;

    for (index = 0; index < 16; index++) {
        if (recv_msg(NODE_DECISION_C, &received) != 0) failures++;
        if (received.id != message.id || strcmp(received.payload, message.payload) != 0) {
            failures++;
        }
    }
    if (net_shutdown() != 0) failures++;
    if (recv_msg(NODE_DECISION_C, &received) != -ESHUTDOWN) failures++;

    printf("bad_input_test: %s failures=%d drop_count=%lld "
           "cases=invalid_arguments,queue_full,shutdown\n",
           failures == 0 ? "PASS" : "FAIL", failures, dropped);
    return failures == 0 ? 0 : 1;
}
