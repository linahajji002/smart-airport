#ifndef SMART_AIRPORT_NET_H
#define SMART_AIRPORT_NET_H

#include "../common/common.h"

int send_msg(node_id_t node, const message_t *msg);
int recv_msg(node_id_t node, message_t *msg);

#endif