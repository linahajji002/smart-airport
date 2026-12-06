#ifndef SMART_AIRPORT_LOG_H
#define SMART_AIRPORT_LOG_H

#include "common.h"

int log_event(node_id_t node, const message_t *msg);
const char *node_name(node_id_t node);
const char *event_type_name(event_type_t type);

#endif