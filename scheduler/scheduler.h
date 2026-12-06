#ifndef SMART_AIRPORT_SCHEDULER_H
#define SMART_AIRPORT_SCHEDULER_H

#include "../common/common.h"

typedef enum { RM, DM, EDF, AI } sched_policy_t;

int submit_task(task_t *task);
int set_policy(sched_policy_t policy);
int run(void);

#endif