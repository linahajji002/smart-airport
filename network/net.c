#define _POSIX_C_SOURCE 200809L

#include "net.h"
#include "nodes/ai_bridge.c"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define QUEUE_CAPACITY_DEFAULT 1024
#define SOCKET_TIMEOUT_MS 150
#define WIRE_BODY_SIZE 296
#define FRAME_HEADER_SIZE 4
#define WIRE_ID_OFFSET 0
#define WIRE_TYPE_OFFSET 4
#define WIRE_ORIGIN_OFFSET 8
#define WIRE_FLIGHT_OFFSET 24
#define WIRE_TIMESTAMP_OFFSET 32
#define WIRE_PAYLOAD_OFFSET 40
#define MAX_AI_LINE 4096
#define AI_RESULT_CAPACITY 16
#define RECEIVE_SAMPLE_CAPACITY 65536
#define RECONNECT_INITIAL_MS 50
#define RECONNECT_MAX_MS 1000

typedef enum {
    PEER_CONNECTING,
    PEER_UP,
    PEER_DOWN
} peer_state_t;

typedef struct {
    message_t messages[QUEUE_CAPACITY_DEFAULT];
    size_t head;
    size_t count;
    pthread_cond_t available;
} message_queue_t;

static message_queue_t queues[NODE_COUNT];
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t queues_once = PTHREAD_ONCE_INIT;
static pthread_once_t init_once = PTHREAD_ONCE_INIT;
static pthread_t listener_thread;
static int listener_started;
static int listener_fd = -1;
static atomic_int shutting_down;
static atomic_int outbound_stopping;
static atomic_int shutdown_complete;
static size_t queue_capacity = QUEUE_CAPACITY_DEFAULT;
static long long drop_count;
static long long received_count;
static long long queued_count;
static long long receive_latency_sum_us;
static long long receive_latency_max_us;
static long long reconnect_count;
static struct {
    int occupied;
    unsigned long long sequence;
    message_t message;
} pending_ai_results[AI_RESULT_CAPACITY];
static unsigned long long ai_result_sequence;
static struct {
    int valid;
    int message_id;
    long long timestamp_us;
} receive_samples[RECEIVE_SAMPLE_CAPACITY];
static size_t receive_sample_cursor;
static pthread_mutex_t outbound_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct {
    node_id_t node;
    message_t messages[QUEUE_CAPACITY_DEFAULT];
    size_t head;
    size_t count;
    peer_state_t state;
    unsigned int retry_ms;
    unsigned int scheduled_retry_ms;
    struct timespec retry_at;
    pthread_cond_t available;
    pthread_t thread;
    int started;
} outbound_peers[NODE_COUNT];

static void net_shutdown_at_exit(void);

static long long now_us(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -errno;
    return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
}

static const char *node_env_host(node_id_t node)
{
    const char *value;
    if (node == NODE_FLIGHTS_A) value = getenv("NODE_A_HOST");
    else if (node == NODE_AI_B) value = getenv("NODE_B_HOST");
    else if (node == NODE_DECISION_C) value = getenv("NODE_C_HOST");
    else value = NULL;
    return value != NULL && value[0] != '\0' ? value : "127.0.0.1";
}

static uint16_t node_env_port(node_id_t node)
{
    const char *value;
    char *end;
    long parsed;
    if (node == NODE_FLIGHTS_A) value = getenv("NODE_A_PORT");
    else if (node == NODE_AI_B) value = getenv("NODE_B_PORT");
    else if (node == NODE_DECISION_C) value = getenv("NODE_C_PORT");
    else value = NULL;
    if (value == NULL || value[0] == '\0') {
        if (node == NODE_FLIGHTS_A) return 5060;
        if (node == NODE_AI_B) return 5050;
        if (node == NODE_DECISION_C) return 5070;
        return 0;
    }
    errno = 0;
    parsed = strtol(value, &end, 10);
    if (errno != 0 || *end != '\0' || parsed < 1 || parsed > 65535) return 0;
    return (uint16_t)parsed;
}

static int tcp_mode_enabled(void)
{
    const char *mode = getenv("NET_MODE");
    return mode != NULL && strcmp(mode, "tcp") == 0;
}

static node_id_t own_node(void)
{
    const char *value = getenv("NET_NODE");
    char *end;
    long parsed;
    if (value == NULL || value[0] == '\0') return NODE_DECISION_C;
    errno = 0;
    parsed = strtol(value, &end, 10);
    if (errno != 0 || *end != '\0' || parsed < NODE_FLIGHTS_A ||
        parsed >= NODE_COUNT) return NODE_DECISION_C;
    return (node_id_t)parsed;
}

static void initialize_queues(void)
{
    size_t index;
    const char *capacity_text = getenv("NET_QUEUE_CAPACITY");
    char *end;
    if (capacity_text != NULL && capacity_text[0] != '\0') {
        errno = 0;
        long parsed = strtol(capacity_text, &end, 10);
        if (errno == 0 && *end == '\0' && parsed > 0 &&
            parsed <= (long)QUEUE_CAPACITY_DEFAULT) {
            queue_capacity = (size_t)parsed;
        } else {
            fprintf(stderr, "[P5] warning: invalid NET_QUEUE_CAPACITY=%s; using %d\n",
                    capacity_text, QUEUE_CAPACITY_DEFAULT);
        }
    }
    for (index = 0; index < NODE_COUNT; index++) {
        queues[index].head = 0;
        queues[index].count = 0;
        pthread_cond_init(&queues[index].available, NULL);
        outbound_peers[index].node = (node_id_t)index;
        outbound_peers[index].head = 0;
        outbound_peers[index].count = 0;
        outbound_peers[index].state = PEER_CONNECTING;
        outbound_peers[index].retry_ms = RECONNECT_INITIAL_MS;
        pthread_cond_init(&outbound_peers[index].available, NULL);
    }
}

static void put_u32(unsigned char *out, uint32_t value)
{
    out[0] = (unsigned char)(value >> 24);
    out[1] = (unsigned char)(value >> 16);
    out[2] = (unsigned char)(value >> 8);
    out[3] = (unsigned char)value;
}

static void put_u64(unsigned char *out, uint64_t value)
{
    int index;
    for (index = 7; index >= 0; index--) {
        out[index] = (unsigned char)value;
        value >>= 8;
    }
}

static uint32_t get_u32(const unsigned char *in)
{
    return ((uint32_t)in[0] << 24) |
           ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8) |
           (uint32_t)in[3];
}

static uint64_t get_u64(const unsigned char *in)
{
    uint64_t value = 0;
    int index;
    for (index = 0; index < 8; index++) value = (value << 8) | in[index];
    return value;
}

static int encode_message(const message_t *message,
                          unsigned char body[WIRE_BODY_SIZE])
{
    if (message == NULL) return -EINVAL;
    if (message->origin[sizeof(message->origin) - 1] != '\0' ||
        message->flight[sizeof(message->flight) - 1] != '\0' ||
        message->payload[sizeof(message->payload) - 1] != '\0') {
        return -EMSGSIZE;
    }
    if (message->type < EV_FLIGHT_DELAY || message->type > EV_DECISION) {
        return -EINVAL;
    }
    memset(body, 0, WIRE_BODY_SIZE);
    put_u32(body + WIRE_ID_OFFSET, (uint32_t)(int32_t)message->id);
    put_u32(body + WIRE_TYPE_OFFSET, (uint32_t)(int32_t)message->type);
    memcpy(body + WIRE_ORIGIN_OFFSET, message->origin, sizeof(message->origin));
    memcpy(body + WIRE_FLIGHT_OFFSET, message->flight, sizeof(message->flight));
    put_u64(body + WIRE_TIMESTAMP_OFFSET, (uint64_t)message->timestamp_us);
    memcpy(body + WIRE_PAYLOAD_OFFSET, message->payload, sizeof(message->payload));
    return 0;
}

static int decode_message(const unsigned char body[WIRE_BODY_SIZE],
                          message_t *message)
{
    if (body == NULL || message == NULL) return -EINVAL;
    memset(message, 0, sizeof(*message));
    message->id = (int32_t)get_u32(body + WIRE_ID_OFFSET);
    message->type = (event_type_t)(int32_t)get_u32(body + WIRE_TYPE_OFFSET);
    if (message->type < EV_FLIGHT_DELAY || message->type > EV_DECISION) {
        return -EINVAL;
    }
    memcpy(message->origin, body + WIRE_ORIGIN_OFFSET, sizeof(message->origin));
    memcpy(message->flight, body + WIRE_FLIGHT_OFFSET, sizeof(message->flight));
    memcpy(message->payload, body + WIRE_PAYLOAD_OFFSET, sizeof(message->payload));
    message->origin[sizeof(message->origin) - 1] = '\0';
    message->flight[sizeof(message->flight) - 1] = '\0';
    message->payload[sizeof(message->payload) - 1] = '\0';
    message->timestamp_us = (long long)(int64_t)get_u64(body + WIRE_TIMESTAMP_OFFSET);
    return 0;
}

static int set_socket_timeout(int socket_fd)
{
    struct timeval timeout;
    timeout.tv_sec = SOCKET_TIMEOUT_MS / 1000;
    timeout.tv_usec = (SOCKET_TIMEOUT_MS % 1000) * 1000;
    if (setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO,
                   &timeout, sizeof(timeout)) != 0) return -errno;
    if (setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout)) != 0) return -errno;
    (void)setsockopt(socket_fd, IPPROTO_TCP, TCP_NODELAY,
                     &(int){1}, sizeof(int));
    return 0;
}

static void set_send_timeout(int socket_fd)
{
    struct timeval timeout;
    timeout.tv_sec = SOCKET_TIMEOUT_MS / 1000;
    timeout.tv_usec = (SOCKET_TIMEOUT_MS % 1000) * 1000;
    (void)setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                     &timeout, sizeof(timeout));
    (void)setsockopt(socket_fd, IPPROTO_TCP, TCP_NODELAY,
                     &(int){1}, sizeof(int));
}

static int send_all(int socket_fd, const unsigned char *data, size_t length)
{
    size_t sent = 0;
    while (sent < length) {
        ssize_t count = send(socket_fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return -ETIMEDOUT;
            return -errno;
        }
        if (count == 0) return -EPIPE;
        sent += (size_t)count;
    }
    return 0;
}

static int recv_all(int socket_fd, unsigned char *data, size_t length)
{
    size_t received = 0;
    while (received < length) {
        ssize_t count = recv(socket_fd, data + received, length - received, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return -ETIMEDOUT;
            return -errno;
        }
        if (count == 0) return -ECONNRESET;
        received += (size_t)count;
    }
    return 0;
}

static int send_frame(int socket_fd, const message_t *message)
{
    unsigned char header[FRAME_HEADER_SIZE];
    unsigned char body[WIRE_BODY_SIZE];
    int result = encode_message(message, body);
    if (result != 0) return result;
    put_u32(header, WIRE_BODY_SIZE);
    result = send_all(socket_fd, header, sizeof(header));
    if (result != 0) return result;
    return send_all(socket_fd, body, sizeof(body));
}

static int recv_frame(int socket_fd, message_t *message)
{
    unsigned char header[FRAME_HEADER_SIZE];
    unsigned char body[WIRE_BODY_SIZE];
    uint32_t body_size;
    int result = recv_all(socket_fd, header, sizeof(header));
    if (result != 0) return result;
    body_size = get_u32(header);
    if (body_size != WIRE_BODY_SIZE) return -EMSGSIZE;
    result = recv_all(socket_fd, body, sizeof(body));
    if (result != 0) return result;
    return decode_message(body, message);
}

static int enqueue_message(node_id_t node, const message_t *message)
{
    size_t tail;
    message_queue_t *queue;
    if (node < NODE_FLIGHTS_A || node >= NODE_COUNT || message == NULL) {
        return -EINVAL;
    }
    pthread_once(&queues_once, initialize_queues);
    pthread_mutex_lock(&queue_mutex);
    if (atomic_load(&shutting_down)) {
        pthread_mutex_unlock(&queue_mutex);
        return -ESHUTDOWN;
    }
    queue = &queues[node];
    if (queue->count >= queue_capacity) {
        drop_count++;
        fprintf(stderr, "[P5] drop node=%d count=%lld: inbound queue full\n",
                (int)node, drop_count);
        pthread_mutex_unlock(&queue_mutex);
        return -EAGAIN;
    }
    tail = (queue->head + queue->count) % QUEUE_CAPACITY_DEFAULT;
    memcpy(&queue->messages[tail], message, sizeof(*message));
    queue->count++;
    pthread_cond_signal(&queue->available);
    pthread_mutex_unlock(&queue_mutex);
    return 0;
}

static int connect_tcp(const char *host, uint16_t port)
{
    struct sockaddr_in address;
    int socket_fd;
    int flags;
    if (host == NULL || host[0] == '\0' || port == 0) return -EINVAL;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &address.sin_addr) != 1) return -EINVAL;
    socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0) return -errno;
    if (set_socket_timeout(socket_fd) != 0) {
        int result = -errno;
        close(socket_fd);
        return result;
    }
    flags = fcntl(socket_fd, F_GETFL, 0);
    if (flags < 0 || fcntl(socket_fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        int result = -errno;
        close(socket_fd);
        return result;
    }
    if (connect(socket_fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        struct pollfd poll_fd;
        int poll_result;
        int socket_error = 0;
        socklen_t error_size = sizeof(socket_error);
        if (errno != EINPROGRESS) {
            int result = -errno;
            close(socket_fd);
            return result;
        }
        poll_fd.fd = socket_fd;
        poll_fd.events = POLLOUT;
        poll_fd.revents = 0;
        do {
            poll_result = poll(&poll_fd, 1, SOCKET_TIMEOUT_MS);
        } while (poll_result < 0 && errno == EINTR);
        if (poll_result <= 0 ||
            getsockopt(socket_fd, SOL_SOCKET, SO_ERROR,
                       &socket_error, &error_size) != 0 ||
            socket_error != 0) {
            int result = poll_result == 0 ? -ETIMEDOUT :
                (poll_result < 0 ? -errno :
                 (socket_error != 0 ? -socket_error : -errno));
            close(socket_fd);
            return result;
        }
    }
    if (fcntl(socket_fd, F_SETFL, flags) != 0) {
        int result = -errno;
        close(socket_fd);
        return result;
    }
    return socket_fd;
}

static int store_ai_result(const message_t *response)
{
    size_t index;
    size_t free_index = AI_RESULT_CAPACITY;
    size_t start_index = (size_t)(uint32_t)response->id %
                         AI_RESULT_CAPACITY;
    for (index = 0; index < AI_RESULT_CAPACITY; index++) {
        size_t slot = (start_index + index) % AI_RESULT_CAPACITY;
        if (pending_ai_results[slot].occupied &&
            pending_ai_results[slot].message.id == response->id) {
            return -EEXIST;
        }
        if (!pending_ai_results[slot].occupied &&
            free_index == AI_RESULT_CAPACITY) {
            free_index = slot;
        }
    }
    if (free_index == AI_RESULT_CAPACITY) return -EAGAIN;
    pending_ai_results[free_index].occupied = 1;
    pending_ai_results[free_index].sequence = ++ai_result_sequence;
    pending_ai_results[free_index].message = *response;
    pthread_cond_signal(&queues[NODE_DECISION_C].available);
    return 0;
}

static int ai_request(const message_t *request, message_t *response)
{
    char line[MAX_AI_LINE];
    int length = ai_message_to_request(request, line, sizeof(line));
    int socket_fd;
    size_t used = 0;
    if (length < 0) return length;
    socket_fd = connect_tcp(node_env_host(NODE_AI_B), node_env_port(NODE_AI_B));
    if (socket_fd < 0) return socket_fd;
    if (send_all(socket_fd, (const unsigned char *)line, (size_t)length) != 0) {
        int result = -EIO;
        close(socket_fd);
        return result;
    }
    for (;;) {
        char byte;
        ssize_t count;
        if (used + 1 >= sizeof(line)) {
            close(socket_fd);
            return -EMSGSIZE;
        }
        count = recv(socket_fd, &byte, 1, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            int result = (errno == EAGAIN || errno == EWOULDBLOCK) ? -ETIMEDOUT : -errno;
            close(socket_fd);
            return result;
        }
        if (count == 0) {
            close(socket_fd);
            return -ECONNRESET;
        }
        if (byte == '\n') break;
        line[used++] = byte;
    }
    line[used] = '\0';
    close(socket_fd);
    if (ai_response_to_message(line, response) != 0) return -EBADMSG;
    if (response->id != request->id) return -EBADMSG;
    return 0;
}

static void record_drop(const char *reason, node_id_t node, int message_id)
{
    long long total;
    pthread_mutex_lock(&queue_mutex);
    total = ++drop_count;
    pthread_mutex_unlock(&queue_mutex);
    fprintf(stderr, "[P5] drop node=%d id=%d count=%lld: %s\n",
            (int)node, message_id, total, reason);
}

static void schedule_peer_retry(node_id_t node)
{
    outbound_peers[node].scheduled_retry_ms =
        outbound_peers[node].retry_ms;
    outbound_peers[node].state = PEER_DOWN;
    clock_gettime(CLOCK_REALTIME, &outbound_peers[node].retry_at);
    outbound_peers[node].retry_at.tv_sec +=
        (time_t)(outbound_peers[node].retry_ms / 1000U);
    outbound_peers[node].retry_at.tv_nsec +=
        (long)(outbound_peers[node].retry_ms % 1000U) * 1000000L;
    if (outbound_peers[node].retry_at.tv_nsec >= 1000000000L) {
        outbound_peers[node].retry_at.tv_sec++;
        outbound_peers[node].retry_at.tv_nsec -= 1000000000L;
    }
    if (outbound_peers[node].retry_ms < RECONNECT_MAX_MS) {
        outbound_peers[node].retry_ms *= 2U;
        if (outbound_peers[node].retry_ms > RECONNECT_MAX_MS) {
            outbound_peers[node].retry_ms = RECONNECT_MAX_MS;
        }
    }
}

static int peer_process_message(node_id_t node, int *socket_fd,
                                const message_t *message)
{
    int result;
    if (node == NODE_AI_B) {
        message_t response;
        result = ai_request(message, &response);
        if (result != 0) {
            fprintf(stderr, "[P5] AI request id=%d failed: %d\n",
                    message->id, result);
            return result;
        }
        response.timestamp_us = now_us();
        pthread_mutex_lock(&queue_mutex);
        result = store_ai_result(&response);
        pthread_mutex_unlock(&queue_mutex);
        return result;
    }
    return send_frame(*socket_fd, message);
}

static void *outbound_worker(void *argument)
{
    node_id_t node = (node_id_t)(intptr_t)argument;
    int socket_fd = -1;
    unsigned int shutdown_connect_attempts = 0;
    for (;;) {
        message_t message;
        int should_connect = 0;
        int have_message = 0;
        int stopping;
        pthread_mutex_lock(&outbound_mutex);
        stopping = atomic_load(&outbound_stopping);
        if (stopping && outbound_peers[node].state == PEER_DOWN &&
            (outbound_peers[node].count == 0 ||
             shutdown_connect_attempts >= 2U)) {
            while (outbound_peers[node].count > 0) {
                size_t head = outbound_peers[node].head;
                int dropped_id = outbound_peers[node].messages[head].id;
                outbound_peers[node].head =
                    (head + 1) % QUEUE_CAPACITY_DEFAULT;
                outbound_peers[node].count--;
                pthread_mutex_unlock(&outbound_mutex);
                record_drop("shutdown while peer unavailable", node, dropped_id);
                pthread_mutex_lock(&outbound_mutex);
            }
            pthread_mutex_unlock(&outbound_mutex);
            break;
        }
        if (outbound_peers[node].state != PEER_UP) {
            struct timespec now;
            clock_gettime(CLOCK_REALTIME, &now);
            if (stopping && outbound_peers[node].count > 0) {
                outbound_peers[node].state = PEER_CONNECTING;
                should_connect = 1;
            } else if (outbound_peers[node].state == PEER_CONNECTING ||
                now.tv_sec > outbound_peers[node].retry_at.tv_sec ||
                (now.tv_sec == outbound_peers[node].retry_at.tv_sec &&
                 now.tv_nsec >= outbound_peers[node].retry_at.tv_nsec)) {
                outbound_peers[node].state = PEER_CONNECTING;
                should_connect = 1;
            } else {
                (void)pthread_cond_timedwait(&outbound_peers[node].available,
                                             &outbound_mutex,
                                             &outbound_peers[node].retry_at);
            }
        } else if (outbound_peers[node].count > 0) {
            size_t head = outbound_peers[node].head;
            message = outbound_peers[node].messages[head];
            outbound_peers[node].head =
                (head + 1) % QUEUE_CAPACITY_DEFAULT;
            outbound_peers[node].count--;
            have_message = 1;
        } else if (stopping) {
            pthread_mutex_unlock(&outbound_mutex);
            break;
        } else {
            pthread_cond_wait(&outbound_peers[node].available,
                              &outbound_mutex);
        }
        pthread_mutex_unlock(&outbound_mutex);

        if (should_connect) {
            int connected = connect_tcp(node_env_host(node), node_env_port(node));
            int connect_error = connected < 0 ? connected : 0;
            if (node == NODE_AI_B && connected >= 0) {
                close(connected);
                connected = -1;
            } else if (connected >= 0) {
                set_send_timeout(connected);
            }
            pthread_mutex_lock(&outbound_mutex);
            if (connect_error == 0) {
                socket_fd = connected;
                outbound_peers[node].state = PEER_UP;
                outbound_peers[node].retry_ms = RECONNECT_INITIAL_MS;
                reconnect_count++;
                fprintf(stderr, "[P5] peer node=%d reconnected\n", (int)node);
                pthread_cond_broadcast(&outbound_peers[node].available);
            } else {
                schedule_peer_retry(node);
                if (atomic_load(&outbound_stopping)) {
                    shutdown_connect_attempts++;
                    if (shutdown_connect_attempts < 2U) {
                        outbound_peers[node].state = PEER_CONNECTING;
                    }
                }
                if (!atomic_load(&shutting_down)) {
                    fprintf(stderr,
                            "[P5] peer node=%d unavailable (%d); reconnect in %u ms\n",
                            (int)node, connect_error,
                            outbound_peers[node].scheduled_retry_ms);
                }
            }
            pthread_mutex_unlock(&outbound_mutex);
            if (atomic_load(&outbound_stopping) &&
                shutdown_connect_attempts < 2U && connect_error != 0) {
                struct timespec pause = {0, 50000000L};
                nanosleep(&pause, NULL);
            }
            continue;
        }

        if (have_message) {
            int result = peer_process_message(node, &socket_fd, &message);
            if (result != 0) {
                int connection_failed = result != -EBADMSG &&
                    result != -EMSGSIZE && result != -EINVAL &&
                    result != -EEXIST && result != -EAGAIN;
                record_drop("asynchronous send failed", node, message.id);
                if (connection_failed) {
                    if (socket_fd >= 0) {
                        close(socket_fd);
                        socket_fd = -1;
                    }
                    pthread_mutex_lock(&outbound_mutex);
                    schedule_peer_retry(node);
                    pthread_cond_broadcast(&outbound_peers[node].available);
                    pthread_mutex_unlock(&outbound_mutex);
                }
            }
        }
    }
    if (socket_fd >= 0) close(socket_fd);
    return NULL;
}

static void start_outbound_workers(void)
{
    node_id_t node;
    for (node = NODE_FLIGHTS_A; node <= NODE_DECISION_C; node++) {
        if (pthread_create(&outbound_peers[node].thread, NULL,
                           outbound_worker, (void *)(intptr_t)node) == 0) {
            outbound_peers[node].started = 1;
        } else {
            outbound_peers[node].state = PEER_DOWN;
            fprintf(stderr, "[P5] could not start peer worker node=%d\n",
                    (int)node);
        }
    }
}

static int tcp_send_msg(node_id_t node, const message_t *message)
{
    unsigned char body[WIRE_BODY_SIZE];
    int result = encode_message(message, body);
    if (result != 0) return result;
    if (node > NODE_DECISION_C) return -EINVAL;
    pthread_mutex_lock(&outbound_mutex);
    if (atomic_load(&shutting_down) || atomic_load(&outbound_stopping)) {
        pthread_mutex_unlock(&outbound_mutex);
        return -ESHUTDOWN;
    }
    if (outbound_peers[node].state == PEER_DOWN) {
        pthread_mutex_unlock(&outbound_mutex);
        return -EHOSTUNREACH;
    }
    if (outbound_peers[node].count >= queue_capacity) {
        pthread_mutex_unlock(&outbound_mutex);
        record_drop("outbound queue full", node, message->id);
        return -EAGAIN;
    }
    {
        size_t tail = (outbound_peers[node].head +
                       outbound_peers[node].count) % QUEUE_CAPACITY_DEFAULT;
        outbound_peers[node].messages[tail] = *message;
        outbound_peers[node].count++;
    }
    pthread_cond_signal(&outbound_peers[node].available);
    pthread_mutex_unlock(&outbound_mutex);
    return 0;
}

static void *connection_thread(void *argument)
{
    intptr_t socket_fd = (intptr_t)argument;
    for (;;) {
        message_t message;
        int result = recv_frame((int)socket_fd, &message);
        long long received_us = now_us();
        if (result != 0) {
            if (result != -ECONNRESET && result != -ESHUTDOWN) {
                fprintf(stderr, "[P5] receive failed: %d\n", result);
            }
            break;
        }
        {
            long long latency_us;
            pthread_mutex_lock(&queue_mutex);
            received_count++;
            if (message.timestamp_us > 0 &&
                received_us >= message.timestamp_us) {
                latency_us = received_us - message.timestamp_us;
                receive_latency_sum_us += latency_us;
                if (latency_us > receive_latency_max_us) {
                    receive_latency_max_us = latency_us;
                }
            }
            receive_samples[receive_sample_cursor].valid = 1;
            receive_samples[receive_sample_cursor].message_id = message.id;
            receive_samples[receive_sample_cursor].timestamp_us = received_us;
            receive_sample_cursor = (receive_sample_cursor + 1) %
                                   RECEIVE_SAMPLE_CAPACITY;
            pthread_mutex_unlock(&queue_mutex);
        }
        if (enqueue_message(own_node(), &message) != 0) continue;
    }
    close((int)socket_fd);
    return NULL;
}

static void *listener_worker(void *argument)
{
    int server_fd = (int)(intptr_t)argument;
    for (;;) {
        int client_fd;
        pthread_t thread;
        client_fd = accept(server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            if (atomic_load(&shutting_down)) break;
            fprintf(stderr, "[P5] accept failed: %d\n", -errno);
            break;
        }
        (void)setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY,
                         &(int){1}, sizeof(int));
        if (pthread_create(&thread, NULL, connection_thread,
                           (void *)(intptr_t)client_fd) != 0) {
            fprintf(stderr, "[P5] could not create receiver thread\n");
            close(client_fd);
        } else {
            pthread_detach(thread);
        }
    }
    return NULL;
}

static void start_listener(void)
{
    struct sockaddr_in address;
    node_id_t node = own_node();
    uint16_t port;
    int reuse = 1;
    if (node == NODE_AI_B) return;
    port = node_env_port(node);
    listener_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listener_fd < 0) {
        fprintf(stderr, "[P5] listener socket failed: %d\n", -errno);
        return;
    }
    (void)setsockopt(listener_fd, SOL_SOCKET, SO_REUSEADDR,
                     &reuse, sizeof(reuse));
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (inet_pton(AF_INET, node_env_host(node), &address.sin_addr) != 1 ||
        bind(listener_fd, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(listener_fd, 16) != 0) {
        fprintf(stderr, "[P5] listener startup failed: %d\n", -errno);
        close(listener_fd);
        listener_fd = -1;
        return;
    }
    if (pthread_create(&listener_thread, NULL, listener_worker,
                       (void *)(intptr_t)listener_fd) == 0) {
        listener_started = 1;
        printf("[P5] TCP listener node=%d host=%s port=%u\n",
               (int)node, node_env_host(node), (unsigned)port);
        (void)fflush(stdout);
    } else {
        close(listener_fd);
        listener_fd = -1;
    }
}

static void initialize_network(void)
{
    (void)initialize_queues;
    if (atexit(net_shutdown_at_exit) != 0) {
        fprintf(stderr, "[P5] warning: could not register shutdown metrics\n");
    }
    if (tcp_mode_enabled()) {
        start_listener();
        start_outbound_workers();
    }
}

/* NET_MODE=local keeps A<->C in-process, but P1 is always a separate TCP
 * process. A request to NODE_AI_B is therefore bridged to P1 synchronously and
 * its result is queued for NODE_DECISION_C exactly as in TCP mode. If P1 is
 * down the error is returned to the caller immediately (no blocked recv_msg). */
static int local_ai_send(const message_t *request)
{
    message_t response;
    int result = ai_request(request, &response);
    if (result != 0) return result;
    response.timestamp_us = now_us();
    pthread_mutex_lock(&queue_mutex);
    result = store_ai_result(&response);
    pthread_mutex_unlock(&queue_mutex);
    return result;
}

int send_msg(node_id_t node, const message_t *msg)
{
    int result;
    if (node < NODE_FLIGHTS_A || node >= NODE_COUNT || msg == NULL) {
        return -EINVAL;
    }
    pthread_once(&queues_once, initialize_queues);
    pthread_once(&init_once, initialize_network);
    if (tcp_mode_enabled()) result = tcp_send_msg(node, msg);
    else if (node == NODE_AI_B) result = local_ai_send(msg);
    else result = enqueue_message(node, msg);
    if (result == 0) {
        pthread_mutex_lock(&queue_mutex);
        queued_count++;
        pthread_mutex_unlock(&queue_mutex);
    }
    return result;
}

int recv_msg(node_id_t node, message_t *msg)
{
    message_queue_t *queue;
    size_t index;
    size_t result_index = AI_RESULT_CAPACITY;
    unsigned long long result_sequence = 0;
    if (node < NODE_FLIGHTS_A || node >= NODE_COUNT || msg == NULL) {
        return -EINVAL;
    }
    pthread_once(&queues_once, initialize_queues);
    pthread_once(&init_once, initialize_network);
    pthread_mutex_lock(&queue_mutex);
    queue = &queues[node];
    for (index = 0; index < AI_RESULT_CAPACITY; index++) {
        if (pending_ai_results[index].occupied &&
            (result_index == AI_RESULT_CAPACITY ||
             pending_ai_results[index].sequence < result_sequence)) {
            result_index = index;
            result_sequence = pending_ai_results[index].sequence;
        }
    }
    while (queue->count == 0 &&
           !(node == NODE_DECISION_C && result_index < AI_RESULT_CAPACITY) &&
           !atomic_load(&shutting_down)) {
        pthread_cond_wait(&queue->available, &queue_mutex);
        result_index = AI_RESULT_CAPACITY;
        result_sequence = 0;
        for (index = 0; index < AI_RESULT_CAPACITY; index++) {
            if (pending_ai_results[index].occupied &&
                (result_index == AI_RESULT_CAPACITY ||
                 pending_ai_results[index].sequence < result_sequence)) {
                result_index = index;
                result_sequence = pending_ai_results[index].sequence;
            }
        }
    }
    if (atomic_load(&shutting_down) || atomic_load(&outbound_stopping)) {
        pthread_mutex_unlock(&queue_mutex);
        return -ESHUTDOWN;
    }
    if (node == NODE_DECISION_C && result_index < AI_RESULT_CAPACITY) {
        memcpy(msg, &pending_ai_results[result_index].message, sizeof(*msg));
        pending_ai_results[result_index].occupied = 0;
        pthread_mutex_unlock(&queue_mutex);
        return 0;
    }
    memcpy(msg, &queue->messages[queue->head], sizeof(*msg));
    queue->head = (queue->head + 1) % QUEUE_CAPACITY_DEFAULT;
    queue->count--;
    pthread_mutex_unlock(&queue_mutex);
    return 0;
}

int net_shutdown(void)
{
    size_t index;
    long long received;
    long long dropped;
    long long latency_sum;
    long long latency_max;
    long long queued;
    long long reconnects;
    if (atomic_exchange(&shutdown_complete, 1)) return 0;
    pthread_once(&queues_once, initialize_queues);
    if (tcp_mode_enabled()) {
        pthread_mutex_lock(&outbound_mutex);
        atomic_store(&outbound_stopping, 1);
        for (index = (size_t)NODE_FLIGHTS_A;
             index <= (size_t)NODE_DECISION_C; index++) {
            pthread_cond_broadcast(&outbound_peers[index].available);
        }
        pthread_mutex_unlock(&outbound_mutex);
        for (index = (size_t)NODE_FLIGHTS_A;
             index <= (size_t)NODE_DECISION_C; index++) {
            if (outbound_peers[index].started) {
                pthread_join(outbound_peers[index].thread, NULL);
                outbound_peers[index].started = 0;
            }
        }
    }
    pthread_mutex_lock(&queue_mutex);
    atomic_store(&shutting_down, 1);
    for (index = 0; index < NODE_COUNT; index++) {
        pthread_cond_broadcast(&queues[index].available);
    }
    pthread_mutex_unlock(&queue_mutex);
    if (listener_fd >= 0) {
        shutdown(listener_fd, SHUT_RDWR);
        close(listener_fd);
        listener_fd = -1;
    }
    if (listener_started) {
        pthread_join(listener_thread, NULL);
        listener_started = 0;
    }
    (void)net_get_stats(&received, &dropped, &latency_sum, &latency_max);
    pthread_mutex_lock(&queue_mutex);
    queued = queued_count;
    pthread_mutex_unlock(&queue_mutex);
    pthread_mutex_lock(&outbound_mutex);
    reconnects = reconnect_count;
    pthread_mutex_unlock(&outbound_mutex);
    printf("[P5] metrics queued=%lld received=%lld dropped=%lld reconnects=%lld "
           "recv_latency_sum_us=%lld recv_latency_max_us=%lld\n",
           queued, received, dropped, reconnects, latency_sum, latency_max);
    return 0;
}

static void net_shutdown_at_exit(void)
{
    (void)net_shutdown();
}

int net_get_stats(long long *received, long long *dropped,
                  long long *recv_latency_sum_us,
                  long long *recv_latency_max_us)
{
    pthread_once(&queues_once, initialize_queues);
    pthread_mutex_lock(&queue_mutex);
    if (received != NULL) *received = received_count;
    if (dropped != NULL) *dropped = drop_count;
    if (recv_latency_sum_us != NULL) *recv_latency_sum_us = receive_latency_sum_us;
    if (recv_latency_max_us != NULL) *recv_latency_max_us = receive_latency_max_us;
    pthread_mutex_unlock(&queue_mutex);
    return 0;
}

int net_get_receive_timestamp(int message_id, long long *timestamp_us)
{
    size_t index;
    int found = 0;
    if (timestamp_us == NULL) return -EINVAL;
    pthread_mutex_lock(&queue_mutex);
    for (index = 0; index < RECEIVE_SAMPLE_CAPACITY; index++) {
        if (receive_samples[index].valid &&
            receive_samples[index].message_id == message_id) {
            *timestamp_us = receive_samples[index].timestamp_us;
            receive_samples[index].valid = 0;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&queue_mutex);
    return found ? 0 : -ENOENT;
}
