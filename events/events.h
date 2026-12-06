#ifndef SMART_AIRPORT_EVENTS_H
#define SMART_AIRPORT_EVENTS_H

#include "../common/common.h"

int load_scenario(const char *file);
int inject(const message_t *event);
void flight_monitor(void);
void queue_monitor(void);

#endif