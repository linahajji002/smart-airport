#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    int count;
    long long *rtt;
    size_t rtt_count;
    int receiver_received;
    int receiver_echo_queued;
    int receiver_echo_rejected;
    atomic_int summary_seen;
    int error;
    FILE *csv;
} sender_context_t;

static long long now_us(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -errno;
    return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
}

static int compare_long_long(const void *left, const void *right)
{
    long long a = *(const long long *)left;
    long long b = *(const long long *)right;
    return (a > b) - (a < b);
}

static void report(const char *label, long long *samples, size_t count)
{
    long long sum = 0;
    size_t index;
    if (count == 0) {
        printf("%s count=0\n", label);
        return;
    }
    qsort(samples, count, sizeof(samples[0]), compare_long_long);
    for (index = 0; index < count; index++) sum += samples[index];
    printf("%s count=%zu mean_us=%.2f min_us=%lld p50_us=%lld "
           "p95_us=%lld p99_us=%lld max_us=%lld\n",
           label, count, (double)sum / (double)count,
           samples[0], samples[(count - 1) * 50 / 100],
           samples[(count - 1) * 95 / 100],
           samples[(count - 1) * 99 / 100], samples[count - 1]);
}

static int parse_count(const char *text, int *count)
{
    char *end;
    long parsed;
    errno = 0;
    parsed = strtol(text, &end, 10);
    if (errno != 0 || *text == '\0' || *end != '\0' ||
        parsed < 1 || parsed > 10000) return -1;
    *count = (int)parsed;
    return 0;
}

static int parse_rate(const char *text, int *rate)
{
    char *end;
    long parsed;
    errno = 0;
    parsed = strtol(text, &end, 10);
    if (errno != 0 || *text == '\0' || *end != '\0' ||
        parsed < 0 || parsed > 100000) return -1;
    *rate = (int)parsed;
    return 0;
}

static int open_csv(const char *path, const char *role, int rate,
                    int trial, int count, FILE **file)
{
    if (path == NULL) {
        *file = NULL;
        return 0;
    }
    *file = fopen(path, "w");
    if (*file == NULL) return -errno;
    fprintf(*file, "# same-host WSL2 Linux; TCP; separate processes; "
            "body_bytes=296; length_prefix_bytes=4; configured_load_msg_s=%d; "
            "trial=%d; offered=%d; paced_by=sender\n", rate, trial, count);
    if (strcmp(role, "one_way") == 0) {
        fputs("message_id,one_way_us\n", *file);
    } else {
        fputs("message_id,rtt_us\n", *file);
    }
    return 0;
}

static void wait_for_release(long long release_us, int busy_wait)
{
    struct timespec release;
    if (busy_wait) {
        while (now_us() < release_us) {
        }
        return;
    }
    release.tv_sec = (time_t)(release_us / 1000000LL);
    release.tv_nsec = (long)(release_us % 1000000LL) * 1000L;
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME,
                           &release, NULL) == EINTR) {
    }
}

static int enqueue_with_retry(node_id_t node, const message_t *message)
{
    long long deadline = now_us() + 5000000LL;
    int result;
    struct timespec pause = {0, 1000000L};
    do {
        result = send_msg(node, message);
        if (result == 0) return 0;
        if (result != -EAGAIN && result != -EHOSTUNREACH) return result;
        nanosleep(&pause, NULL);
    } while (now_us() < deadline);
    return result;
}

static int receiver(int count, int rate, int trial, const char *csv_path)
{
    long long *one_way = calloc((size_t)count, sizeof(*one_way));
    FILE *csv;
    int received = 0;
    int echo_queued = 0;
    int echo_rejected = 0;
    int result = 0;
    long long dropped = 0;
    char metadata[128];
    if (one_way == NULL) return 1;
    if (open_csv(csv_path, "one_way", rate, trial, count, &csv) != 0) {
        free(one_way);
        return 1;
    }
    (void)setenv("NET_NODE", "2", 1);
    for (;;) {
        message_t message;
        int status = recv_msg(NODE_DECISION_C, &message);
        if (status != 0) {
            fprintf(stderr, "benchmark receiver recv failed: %d\n", status);
            result = 1;
            break;
        }
        if (message.id == -1) break;
        if (message.id <= 0 || message.id > count) {
            fprintf(stderr, "benchmark receiver invalid message id=%d\n",
                    message.id);
            result = 1;
            break;
        }
        {
            long long receive_us;
            if (net_get_receive_timestamp(message.id, &receive_us) != 0 ||
                receive_us < message.timestamp_us) {
                fprintf(stderr,
                        "benchmark receiver timestamp missing/invalid id=%d\n",
                        message.id);
                result = 1;
                break;
            }
            one_way[received++] = receive_us - message.timestamp_us;
            if (csv != NULL) {
                fprintf(csv, "%d,%lld\n", message.id,
                        one_way[received - 1]);
            }
        }
        status = send_msg(NODE_FLIGHTS_A, &message);
        if (status == 0) echo_queued++;
        else echo_rejected++;
    }
    if (result == 0) {
        message_t summary;
        memset(&summary, 0, sizeof(summary));
        summary.id = -2;
        summary.type = EV_DECISION;
        snprintf(summary.origin, sizeof(summary.origin), "%s", "BENCH");
        snprintf(summary.flight, sizeof(summary.flight), "%s", "TU701");
        snprintf(summary.payload, sizeof(summary.payload),
                 "received=%d;echo_queued=%d;echo_rejected=%d",
                 received, echo_queued, echo_rejected);
        if (enqueue_with_retry(NODE_FLIGHTS_A, &summary) != 0) {
            fprintf(stderr, "benchmark receiver could not queue summary\n");
            result = 1;
        } else {
            (void)net_shutdown();
            (void)net_get_stats(NULL, &dropped, NULL, NULL);
            snprintf(metadata, sizeof(metadata),
                     "# receiver_received=%d,receiver_echo_queued=%d,"
                     "receiver_echo_rejected=%d,network_drops=%lld\n",
                     received, echo_queued, echo_rejected, dropped);
            if (csv != NULL) fputs(metadata, csv);
        }
    }
    if (result == 0) {
        if (csv != NULL) fclose(csv);
        (void)net_get_stats(NULL, &dropped, NULL, NULL);
        report("one_way_send_to_recv", one_way, (size_t)received);
        printf("benchmark_receiver: PASS mode=tcp processes=separate "
               "configured_load_msg_s=%d trial=%d offered=%d received=%d "
               "echo_queued=%d echo_rejected=%d network_drops=%lld "
               "receive_timestamp=recv_frame_complete\n",
               rate, trial, count, received, echo_queued, echo_rejected,
               dropped);
    } else {
        (void)net_shutdown();
        if (csv != NULL) fclose(csv);
    }
    free(one_way);
    return result;
}

static void *sender_receiver(void *argument)
{
    sender_context_t *context = argument;
    for (;;) {
        message_t echoed;
        int status = recv_msg(NODE_FLIGHTS_A, &echoed);
        if (status != 0) {
            fprintf(stderr, "benchmark sender recv failed: %d\n", status);
            context->error = 1;
            break;
        }
        if (echoed.id == -2) {
            if (sscanf(echoed.payload,
                       "received=%d;echo_queued=%d;echo_rejected=%d",
                       &context->receiver_received,
                       &context->receiver_echo_queued,
                       &context->receiver_echo_rejected) != 3) {
                context->error = 1;
            }
            atomic_store(&context->summary_seen, 1);
            break;
        }
        if (echoed.id <= 0 || echoed.id > context->count ||
            context->rtt_count >= (size_t)context->count) {
            fprintf(stderr, "benchmark sender invalid echo id=%d\n",
                    echoed.id);
            context->error = 1;
            continue;
        }
        context->rtt[context->rtt_count++] = now_us() - echoed.timestamp_us;
        if (context->csv != NULL) {
            fprintf(context->csv, "%d,%lld\n", echoed.id,
                    context->rtt[context->rtt_count - 1]);
        }
    }
    return NULL;
}

static int sender(int count, int rate, int trial, const char *csv_path)
{
    long long *rtt = calloc((size_t)count, sizeof(*rtt));
    sender_context_t context;
    pthread_t receiver_thread;
    FILE *csv;
    long long started;
    long long elapsed;
    long long send_elapsed;
    int accepted = 0;
    int rejected = 0;
    int index;
    int busy_wait = 0;
    int result = 0;
    const char *wait_mode = getenv("BENCH_WAIT_MODE");
    char metadata[256];
    if (rtt == NULL) return 1;
    if (open_csv(csv_path, "rtt", rate, trial, count, &csv) != 0) {
        free(rtt);
        return 1;
    }
    if (wait_mode != NULL && strcmp(wait_mode, "busywait") == 0) {
        busy_wait = 1;
    }
    (void)setenv("NET_NODE", "0", 1);
    memset(&context, 0, sizeof(context));
    context.count = count;
    context.rtt = rtt;
    context.csv = csv;
    atomic_init(&context.summary_seen, 0);
    if (pthread_create(&receiver_thread, NULL, sender_receiver, &context) != 0) {
        if (csv != NULL) fclose(csv);
        free(rtt);
        return 1;
    }
    {
        struct timespec settle = {2, 0};
        nanosleep(&settle, NULL);
    }
    started = now_us();
    for (index = 0; index < count; index++) {
        message_t sent;
        int status;
        if (rate > 0) {
            long long release_us = started +
                (long long)index * 1000000LL / rate;
            wait_for_release(release_us, busy_wait);
        }
        memset(&sent, 0, sizeof(sent));
        sent.id = index + 1;
        sent.type = EV_DECISION;
        snprintf(sent.origin, sizeof(sent.origin), "%s", "BENCH");
        snprintf(sent.flight, sizeof(sent.flight), "%s", "TU701");
        sent.timestamp_us = now_us();
        snprintf(sent.payload, sizeof(sent.payload), "value=bench;seq=%d", index);
        status = send_msg(NODE_DECISION_C, &sent);
        if (status == 0) accepted++;
        else rejected++;
    }
    send_elapsed = now_us() - started;
    {
        message_t end_marker;
        long long deadline = now_us() + 10000000LL;
        memset(&end_marker, 0, sizeof(end_marker));
        end_marker.id = -1;
        end_marker.type = EV_DECISION;
        snprintf(end_marker.origin, sizeof(end_marker.origin), "%s", "BENCH");
        snprintf(end_marker.flight, sizeof(end_marker.flight), "%s", "TU701");
        if (enqueue_with_retry(NODE_DECISION_C, &end_marker) != 0) {
            fprintf(stderr, "benchmark sender could not queue end marker\n");
            result = 1;
        }
        while (!atomic_load(&context.summary_seen) && now_us() < deadline) {
            struct timespec pause = {0, 100000000L};
            nanosleep(&pause, NULL);
            if (!atomic_load(&context.summary_seen)) {
                (void)send_msg(NODE_DECISION_C, &end_marker);
            }
        }
        if (!atomic_load(&context.summary_seen)) {
            fprintf(stderr, "benchmark sender timed out waiting for summary\n");
            result = 1;
        }
    }
    pthread_join(receiver_thread, NULL);
    elapsed = now_us() - started;
    if (!atomic_load(&context.summary_seen) || context.error) result = 1;
    if (result == 0) {
        long long dropped = 0;
        double throughput = (double)accepted * 1000000.0 /
                            (double)send_elapsed;
        int end_to_end_drops = count - (int)context.rtt_count;
        (void)net_shutdown();
        (void)net_get_stats(NULL, &dropped, NULL, NULL);
        snprintf(metadata, sizeof(metadata),
                 "# offered=%d,accepted=%d,send_rejected=%d,echoes=%zu,"
                 "receiver_received=%d,receiver_echo_queued=%d,"
                 "receiver_echo_rejected=%d,network_drops=%lld,"
                 "elapsed_us=%lld,send_elapsed_us=%lld,wait_mode=%s\n",
                 count, accepted, rejected, context.rtt_count,
                 context.receiver_received, context.receiver_echo_queued,
                 context.receiver_echo_rejected, dropped, elapsed, send_elapsed,
                 busy_wait ? "busywait" : "sleep");
        if (csv != NULL) fputs(metadata, csv);
        report("rtt_send_to_echo_recv", rtt, context.rtt_count);
        printf("benchmark_sender: PASS mode=tcp processes=separate "
               "configured_load_msg_s=%d trial=%d offered=%d accepted=%d "
               "echoes=%zu end_to_end_drops=%d send_rejected=%d "
               "receiver_received=%d receiver_echo_rejected=%d "
               "network_drops=%lld send_elapsed_us=%lld "
               "throughput_msg_s=%.2f "
               "wait_mode=%s\n",
               rate, trial, count, accepted, context.rtt_count,
               end_to_end_drops, rejected, context.receiver_received,
               context.receiver_echo_rejected, dropped, send_elapsed,
               throughput,
               busy_wait ? "busywait" : "sleep");
    } else {
        (void)net_shutdown();
    }
    if (csv != NULL) fclose(csv);
    free(rtt);
    return result;
}

int main(int argc, char **argv)
{
    int count;
    int rate = 0;
    int trial = 1;
    const char *csv_path = argc == 6 ? argv[5] : NULL;
    if ((argc < 3 || argc > 6) ||
        parse_count(argv[2], &count) != 0 ||
        (argc >= 4 && parse_rate(argv[3], &rate) != 0) ||
        (argc >= 5 && parse_count(argv[4], &trial) != 0) ||
        getenv("NET_MODE") == NULL ||
        strcmp(getenv("NET_MODE"), "tcp") != 0) {
        fprintf(stderr,
                "usage: NET_MODE=tcp %s sender|receiver count "
                "[rate_msg_s] [trial] [csv_path]\n",
                argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "sender") == 0) {
        return sender(count, rate, trial, csv_path);
    }
    if (strcmp(argv[1], "receiver") == 0) {
        return receiver(count, rate, trial, csv_path);
    }
    return 2;
}
