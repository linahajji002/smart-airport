#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static long long now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
}

int main(void)
{
    message_t sent;
    message_t received;
    long long start = now_us();
    long long end;
    int index;
    int failures = 0;
    memset(&sent, 0, sizeof(sent));
    sent.id = 1;
    sent.type = EV_DECISION;
    snprintf(sent.origin, sizeof(sent.origin), "%s", "BENCH");
    snprintf(sent.flight, sizeof(sent.flight), "%s", "TU701");
    snprintf(sent.payload, sizeof(sent.payload), "%s", "value=bench");
    for (index = 0; index < 1000; index++) {
        sent.id = index;
        if (send_msg(NODE_DECISION_C, &sent) != 0) failures++;
    }
    for (index = 0; index < 1000; index++) {
        if (recv_msg(NODE_DECISION_C, &received) != 0) failures++;
    }
    end = now_us();
    printf("bench_latency: PASS messages=1000 failures=%d duration_us=%lld throughput_msg_s=%.2f\n",
           failures, end - start,
           (double)1000 * 1000000.0 / (double)(end - start));
    (void)net_shutdown();
    return failures == 0 ? 0 : 1;
}
