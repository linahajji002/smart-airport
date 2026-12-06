#ifndef SMART_AIRPORT_DECISION_H
#define SMART_AIRPORT_DECISION_H

#include "../common/common.h"

int process_event(const message_t *event, message_t *decision);
void decision_task(void);
void decision_ai_prediction_task(void);
void decision_critical_alert_task(void);
void decision_historical_analysis_task(void);
int decision_handle_event(const message_t *event);
int decision_set_timeline_path(const char *path);
void decision_print_timeline(void);

#endif