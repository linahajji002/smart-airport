#ifndef SMART_AIRPORT_EVENTS_H
#define SMART_AIRPORT_EVENTS_H

#include "../common/common.h"

/*
 * P2 - Event Sources & Monitors (contract v1, signatures unchanged).
 *
 * load_scenario(file): validates every `t_ms;type;flight;value` line, then
 *   replays them at their offsets divided by the rate multiplier
 *   (file directive RATE_MULTIPLIER=N, overridden by the RATE_MULTIPLIER
 *   environment variable). Returns 0 or a negative errno.
 * inject(event): log_event(NODE_FLIGHTS_A) then send_msg(NODE_DECISION_C).
 * flight_monitor(): job of T1 (T = D = 100 ms), detects delay thresholds.
 * queue_monitor():  job of T2 (T = D = 500 ms), detects queue spikes.
 */
int load_scenario(const char *file);
int inject(const message_t *event);
void flight_monitor(void);
void queue_monitor(void);

#endif
