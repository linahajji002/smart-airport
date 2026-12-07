#ifndef SMART_AIRPORT_AI_BRIDGE_H
#define SMART_AIRPORT_AI_BRIDGE_H

#include "../../common/common.h"
#include <stddef.h>

int ai_message_to_request(const message_t *message, char *line, size_t capacity);
int ai_response_to_message(const char *line, message_t *message);

#endif
