#ifndef SMART_AIRPORT_RT_H
#define SMART_AIRPORT_RT_H

#include "../common/common.h"

typedef void (*rt_task_fn)(void);

int start_periodic(rt_task_fn fn, int T_us, int D_us);
int start_sporadic(rt_task_fn fn, int D_us);
int trigger_sporadic(rt_task_fn fn);
int rt_trigger_ai_prediction(void);
int rt_trigger_decision(void);
int rt_trigger_critical_alert(void);
int start_project_tasks(void);
int rt_init(void);
int rt_shutdown(void);
int run_aperiodic(rt_task_fn fn, const char *name, int estimated_C_us);
int rt_set_metrics_path(const char *path);
void rt_record_task_job(const task_t *task, long long release_us, long long start_us, long long end_us);
void rt_print_summary(void);
int log_event(node_id_t node, const message_t *msg);

#endif