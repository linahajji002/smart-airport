#define _POSIX_C_SOURCE 200809L

#include "../net.h"
#include "../../events/events.h"
#include "../../events/events_internal.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static volatile int running = 1;

static void sleep_ms(int milliseconds)
{
    struct timespec delay = {milliseconds / 1000, (milliseconds % 1000) * 1000000L};
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
}

static void *t1_thread(void *unused)
{
    (void)unused;
    while (running) {
        flight_monitor();
        sleep_ms(100);
    }
    return NULL;
}

static void *t2_thread(void *unused)
{
    (void)unused;
    while (running) {
        queue_monitor();
        sleep_ms(500);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    pthread_t t1;
    pthread_t t2;
    const char *scenario = argc > 1 ? argv[1] : "events/scenarios/normal.txt";
    int status;

    setenv("NET_NODE", "0", 1);
    printf("[P2 Node A] starting scenario=%s\n", scenario);
    fflush(stdout);

    status = pthread_create(&t1, NULL, t1_thread, NULL);
    if (status == 0) status = pthread_create(&t2, NULL, t2_thread, NULL);
    if (status != 0) {
        fprintf(stderr, "[P2 Node A] monitor startup failed: %d\n", status);
        return 1;
    }

    status = load_scenario(scenario);
    running = 0;
    (void)pthread_join(t1, NULL);
    (void)pthread_join(t2, NULL);

    if (status == 0) {
        events_stats_t stats;
        events_stats_get(&stats);
        printf("[P2 Node A] replayed=%lld T1_raised=%lld T2_raised=%lld direct=%lld send_failures=%lld\n",
               stats.replayed, stats.raised[MON_FLIGHT], stats.raised[MON_QUEUE],
               stats.direct_events, stats.send_failures);
    } else {
        fprintf(stderr, "[P2 Node A] load_scenario failed: %d\n", status);
    }

    {
        message_t stop = {0};
        stop.id = -1;
        stop.type = EV_DECISION;
        snprintf(stop.origin, sizeof(stop.origin), "%s", "FLIGHTS");
        snprintf(stop.flight, sizeof(stop.flight), "%s", "STOP");
        stop.timestamp_us = 0;
        (void)send_msg(NODE_DECISION_C, &stop);
    }
    (void)net_shutdown();
    return status == 0 ? 0 : 1;
}
