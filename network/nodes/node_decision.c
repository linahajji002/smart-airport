#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    setenv("NET_NODE", "2", 1);
    printf("[P5 Node C] waiting on NODE_C_PORT=%s\n",
           getenv("NODE_C_PORT") != NULL ? getenv("NODE_C_PORT") : "5070");
    for (;;) {
        message_t event;
        int result = recv_msg(NODE_DECISION_C, &event);
        if (result == -ESHUTDOWN) break;
        if (result != 0) {
            fprintf(stderr, "[P5 Node C] recv failed: %d\n", result);
            continue;
        }
        printf("[P5 Node C] received id=%d type=%d flight=%s payload=%s\n",
               event.id, (int)event.type, event.flight, event.payload);
        (void)fflush(stdout);
        if (event.type == EV_FLIGHT_DELAY) {
            message_t ai_result;
            result = send_msg(NODE_AI_B, &event);
            if (result == 0) {
                result = recv_msg(NODE_DECISION_C, &ai_result);
                if (result == 0) {
                    printf("[P5 Node C] AI result id=%d payload=%s\n",
                           ai_result.id, ai_result.payload);
                }
            }
            if (result != 0) {
                fprintf(stderr, "[P5 Node C] AI unavailable; fallback risk=0.87\n");
            }
        }
        if (event.id == -1) break;
    }
    {
        long long received;
        long long dropped;
        long long latency_sum;
        long long latency_max;
        if (net_get_stats(&received, &dropped, &latency_sum, &latency_max) == 0) {
            printf("[P5 Node C] metrics received=%lld dropped=%lld recv_latency_sum_us=%lld recv_latency_max_us=%lld\n",
                   received, dropped, latency_sum, latency_max);
        }
    }
    (void)net_shutdown();
    return 0;
}
