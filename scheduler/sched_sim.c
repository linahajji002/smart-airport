#include "scheduler.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>

#define MAX_TASKS 16

static task_t *tasks[MAX_TASKS];
static size_t task_count;
static sched_policy_t active_policy = RM;
int scheduler_validate_policy(sched_policy_t policy);

int submit_task(task_t *task)
{
  if (task == NULL || task_count >= MAX_TASKS) return -EINVAL;
  tasks[task_count++] = task;
  return 0;
}

int set_policy(sched_policy_t policy)
{
  if (scheduler_validate_policy(policy) != 0) return -EINVAL;
  active_policy = policy;
  return 0;
}

int run(void)
{
  size_t index;
  printf("FIFO scheduler stub (selected policy=%d)\n", (int)active_policy);
  for (index = 0; index < task_count; index++) {
    printf("%s C=%d us T=%d us D=%d us\n", tasks[index]->name, tasks[index]->C_us,
           tasks[index]->T_us, tasks[index]->D_us);
  }
  return 0;
}

#ifdef SCHED_SIM_MAIN
int main(void)
{
  task_t base[] = {
    {.name = "S1", .C_us = 5000, .T_us = 20000, .D_us = 20000, .critical = 1, .kind = PERIODIC},
    {.name = "S2", .C_us = 10000, .T_us = 50000, .D_us = 50000, .critical = 0, .kind = PERIODIC},
    {.name = "S3", .C_us = 20000, .T_us = 100000, .D_us = 100000, .critical = 0, .kind = PERIODIC}
  };
  size_t index;
  for (index = 0; index < sizeof(base) / sizeof(base[0]); index++) {
    if (submit_task(&base[index]) != 0) return 1;
  }
  if (set_policy(RM) != 0) return 1;
  return run() == 0 ? 0 : 1;
}
#endif