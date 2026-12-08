#define _POSIX_C_SOURCE 200809L

#include "../net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define BODY_SIZE 296

static void put_u32(unsigned char *out, uint32_t value)
{
    out[0] = (unsigned char)(value >> 24);
    out[1] = (unsigned char)(value >> 16);
    out[2] = (unsigned char)(value >> 8);
    out[3] = (unsigned char)value;
}

static int send_all(int fd, const unsigned char *data, size_t length)
{
    size_t sent = 0;
    while (sent < length) {
        ssize_t result = send(fd, data + sent, length - sent, 0);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) return -1;
        sent += (size_t)result;
    }
    return 0;
}

static int send_raw(const unsigned char *data, size_t length)
{
    struct sockaddr_in address;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(5071);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    if (length > 0 && send_all(fd, data, length) != 0) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static void *receive_one(void *unused)
{
    message_t message;
    int *result = unused;
    *result = recv_msg(NODE_DECISION_C, &message);
    if (*result == 0 &&
        (message.id != 777 || strcmp(message.flight, "TU701") != 0 ||
         strcmp(message.payload, "value=fragmented") != 0)) {
        *result = -EBADMSG;
    }
    return NULL;
}

static int send_fragmented_valid(void)
{
    unsigned char frame[4 + BODY_SIZE];
    struct sockaddr_in address;
    int fd;
    size_t index;
    struct timespec delay = {0, 100000L};
    memset(frame, 0, sizeof(frame));
    put_u32(frame, BODY_SIZE);
    put_u32(frame + 4, 777);
    put_u32(frame + 8, EV_DECISION);
    memcpy(frame + 12, "TEST", 4);
    memcpy(frame + 28, "TU701", 5);
    memcpy(frame + 4 + 40, "value=fragmented", 16);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(5071);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    for (index = 0; index < sizeof(frame); index++) {
        if (send_all(fd, frame + index, 1) != 0) {
            close(fd);
            return -1;
        }
        nanosleep(&delay, NULL);
    }
    close(fd);
    return 0;
}

int main(void)
{
    pthread_t receiver;
    int receive_result = -1;
    int failures = 0;
    unsigned char header[4];
    unsigned char partial[14];

    (void)setenv("NET_MODE", "tcp", 1);
    (void)setenv("NET_NODE", "2", 1);
    (void)setenv("NODE_C_HOST", "127.0.0.1", 1);
    (void)setenv("NODE_C_PORT", "5071", 1);
    if (pthread_create(&receiver, NULL, receive_one, &receive_result) != 0) return 1;
    {
        struct timespec start_delay = {0, 100000000L};
        nanosleep(&start_delay, NULL);
    }

    put_u32(header, 0);
    if (send_raw(header, sizeof(header)) != 0) failures++;
    put_u32(header, BODY_SIZE + 1);
    if (send_raw(header, sizeof(header)) != 0) failures++;
    put_u32(header, UINT32_MAX);
    if (send_raw(header, sizeof(header)) != 0) failures++;

    put_u32(partial, BODY_SIZE);
    memset(partial + 4, 0, sizeof(partial) - 4);
    if (send_raw(partial, sizeof(partial)) != 0) failures++;
    if (send_fragmented_valid() != 0) failures++;

    pthread_join(receiver, NULL);
    if (receive_result != 0) failures++;
    (void)net_shutdown();
    printf("tcp_protocol_test: %s failures=%d "
           "cases=length_zero,length_over_296,length_signed_negative,"
           "disconnect_mid_frame,byte_fragmentation\n",
           failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
