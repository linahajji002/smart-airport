#define _POSIX_C_SOURCE 200809L

#include "../../common/common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define WIRE_ID_OFFSET 0
#define WIRE_TYPE_OFFSET 4
#define WIRE_ORIGIN_OFFSET 8
#define WIRE_FLIGHT_OFFSET 24
#define WIRE_TIMESTAMP_OFFSET 32
#define WIRE_PAYLOAD_OFFSET 40
#define WIRE_BODY_SIZE 296
#define FRAME_HEADER_SIZE 4
#define SOCKET_TIMEOUT_MS 150

static long long now_us(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -errno;
    return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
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
    for (index = 0; index < 8; index++) {
        value = (value << 8) | in[index];
    }
    return value;
}

static int set_socket_timeout(int socket_fd)
{
    struct timeval timeout;
    timeout.tv_sec = SOCKET_TIMEOUT_MS / 1000;
    timeout.tv_usec = (SOCKET_TIMEOUT_MS % 1000) * 1000;
    if (setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0) return -errno;
    if (setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) return -errno;
    (void)setsockopt(socket_fd, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
    return 0;
}

static int send_all(int socket_fd, const unsigned char *data, size_t length)
{
    size_t sent = 0;
    while (sent < length) {
        ssize_t count = send(socket_fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return -errno;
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
        if (count < 0) return -errno;
        if (count == 0) return -ECONNRESET;
        received += (size_t)count;
    }
    return 0;
}

static int encode_message(const message_t *message, unsigned char body[WIRE_BODY_SIZE])
{
    if (message == NULL || body == NULL) return -EINVAL;
    if (message->origin[sizeof(message->origin) - 1] != '\0' ||
        message->flight[sizeof(message->flight) - 1] != '\0' ||
        message->payload[sizeof(message->payload) - 1] != '\0') {
        return -EMSGSIZE;
    }
    if (message->type < EV_FLIGHT_DELAY || message->type > EV_DECISION) return -EINVAL;

    memset(body, 0, WIRE_BODY_SIZE);
    put_u32(body + WIRE_ID_OFFSET, (uint32_t)(int32_t)message->id);
    put_u32(body + WIRE_TYPE_OFFSET, (uint32_t)(int32_t)message->type);
    memcpy(body + WIRE_ORIGIN_OFFSET, message->origin, sizeof(message->origin));
    memcpy(body + WIRE_FLIGHT_OFFSET, message->flight, sizeof(message->flight));
    put_u64(body + WIRE_TIMESTAMP_OFFSET, (uint64_t)message->timestamp_us);
    memcpy(body + WIRE_PAYLOAD_OFFSET, message->payload, sizeof(message->payload));
    return 0;
}

static int decode_message(const unsigned char body[WIRE_BODY_SIZE], message_t *message)
{
    if (body == NULL || message == NULL) return -EINVAL;
    memset(message, 0, sizeof(*message));
    message->id = (int32_t)get_u32(body + WIRE_ID_OFFSET);
    message->type = (event_type_t)(int32_t)get_u32(body + WIRE_TYPE_OFFSET);
    if (message->type < EV_FLIGHT_DELAY || message->type > EV_DECISION) return -EINVAL;

    memcpy(message->origin, body + WIRE_ORIGIN_OFFSET, sizeof(message->origin));
    memcpy(message->flight, body + WIRE_FLIGHT_OFFSET, sizeof(message->flight));
    message->origin[sizeof(message->origin) - 1] = '\0';
    message->flight[sizeof(message->flight) - 1] = '\0';
    message->timestamp_us = (long long)(int64_t)get_u64(body + WIRE_TIMESTAMP_OFFSET);
    memcpy(message->payload, body + WIRE_PAYLOAD_OFFSET, sizeof(message->payload));
    message->payload[sizeof(message->payload) - 1] = '\0';
    return 0;
}

static int send_frame(int socket_fd, const message_t *message)
{
    unsigned char header[FRAME_HEADER_SIZE];
    unsigned char body[WIRE_BODY_SIZE];
    int result = encode_message(message, body);
    if (result != 0) return result;
    put_u32(header, WIRE_BODY_SIZE);
    if ((result = send_all(socket_fd, header, sizeof(header))) != 0) return result;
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

static int resolve_host_port(char *host, size_t host_size, uint16_t *port)
{
    const char *host_value = getenv("NODE_A_HOST");
    const char *port_value = getenv("NODE_A_PORT");
    char *end;
    long parsed;

    if (host_value == NULL || host_value[0] == '\0') host_value = "127.0.0.1";
    if (snprintf(host, host_size, "%s", host_value) >= (int)host_size) return -ENAMETOOLONG;
    if (port_value == NULL || port_value[0] == '\0') port_value = "5060";
    errno = 0;
    parsed = strtol(port_value, &end, 10);
    if (errno != 0 || *end != '\0' || parsed < 1 || parsed > 65535) return -EINVAL;
    *port = (uint16_t)parsed;
    return 0;
}

static int connect_server(const char *host, uint16_t port)
{
    struct sockaddr_in address;
    int socket_fd;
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
    if (connect(socket_fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        int result = -errno;
        close(socket_fd);
        return result;
    }
    return socket_fd;
}

static int run_server(const char *host, uint16_t port)
{
    struct sockaddr_in address;
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int client_fd;
    int reuse = 1;
    message_t message;
    long long received_us;
    int result;

    if (server_fd < 0) return -errno;
    (void)setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &address.sin_addr) != 1) {
        close(server_fd);
        return -EINVAL;
    }
    if (bind(server_fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        result = -errno;
        close(server_fd);
        return result;
    }
    if (listen(server_fd, 1) != 0) {
        result = -errno;
        close(server_fd);
        return result;
    }
    printf("echo server listening host=%s port=%u\n", host, (unsigned)port);
    (void)fflush(stdout);

    client_fd = accept(server_fd, NULL, NULL);
    if (client_fd < 0) {
        result = -errno;
        close(server_fd);
        return result;
    }
    (void)set_socket_timeout(client_fd);
    result = recv_frame(client_fd, &message);
    received_us = now_us();
    if (result == 0) {
        long long one_way_us = received_us - message.timestamp_us;
        printf("echo server received id=%d type=%d flight=%s one_way_us=%lld payload=%s\n",
               message.id, (int)message.type, message.flight,
               one_way_us < 0 ? 0 : one_way_us, message.payload);
        (void)fflush(stdout);
        result = send_frame(client_fd, &message);
    } else {
        fprintf(stderr, "echo server receive failed: %d\n", result);
    }
    close(client_fd);
    close(server_fd);
    return result;
}

static int run_client(const char *host, uint16_t port)
{
    message_t sent;
    message_t received;
    long long started_us = now_us();
    int socket_fd = connect_server(host, port);
    int result;
    long long received_us;
    long long rtt_us;

    if (socket_fd < 0) return socket_fd;
    memset(&sent, 0, sizeof(sent));
    sent.id = 42;
    sent.type = EV_FLIGHT_DELAY;
    snprintf(sent.origin, sizeof(sent.origin), "%s", "FLIGHTS");
    snprintf(sent.flight, sizeof(sent.flight), "%s", "TU701");
    sent.timestamp_us = now_us();
    snprintf(sent.payload, sizeof(sent.payload), "%s", "value=20;stage=detected");

    result = send_frame(socket_fd, &sent);
    if (result == 0) result = recv_frame(socket_fd, &received);
    received_us = now_us();
    rtt_us = received_us - started_us;
    close(socket_fd);
    if (result != 0) return result;
    if (received.id != sent.id ||
        received.type != sent.type ||
        strcmp(received.origin, sent.origin) != 0 ||
        strcmp(received.flight, sent.flight) != 0 ||
        received.timestamp_us != sent.timestamp_us ||
        strcmp(received.payload, sent.payload) != 0) {
        fprintf(stderr, "echo mismatch\n");
        return -EBADMSG;
    }
    printf("echo client: PASS id=%d rtt_us=%lld received_type=%d\n",
           received.id, rtt_us, (int)received.type);
    return 0;
}

int main(int argc, char **argv)
{
    char host[128];
    uint16_t port;
    int result;

    if (argc < 2) {
        fprintf(stderr, "usage: %s server|client\n", argv[0]);
        return 2;
    }
    result = resolve_host_port(host, sizeof(host), &port);
    if (result != 0) {
        fprintf(stderr, "configuration error: %d\n", result);
        return 1;
    }
    if (strcmp(argv[1], "server") == 0) result = run_server(host, port);
    else if (strcmp(argv[1], "client") == 0) result = run_client(host, port);
    else {
        fprintf(stderr, "usage: %s server|client\n", argv[0]);
        return 2;
    }
    if (result != 0) {
        fprintf(stderr, "echo test failed: %d\n", result);
        return 1;
    }
    return 0;
}
