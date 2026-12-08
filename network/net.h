#ifndef SMART_AIRPORT_NET_H
#define SMART_AIRPORT_NET_H

#include "../common/common.h"

int send_msg(node_id_t node, const message_t *msg);
int recv_msg(node_id_t node, message_t *msg);
int net_shutdown(void);
int net_get_stats(long long *received, long long *dropped,
                  long long *recv_latency_sum_us, long long *recv_latency_max_us);
int net_get_receive_timestamp(int message_id, long long *timestamp_us);

#endif