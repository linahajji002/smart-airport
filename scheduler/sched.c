#include "scheduler.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

#define MAX_SUBMITTED_TASKS 64

int scheduler_validate_policy(sched_policy_t policy);
int scheduler_task_priority(const task_t *task, sched_policy_t policy);
int scheduler_task_precedes(const task_t *left, long long left_release_us,
                            size_t left_index, const task_t *right,
                            long long right_release_us, size_t right_index,
                            sched_policy_t policy);

typedef struct {
  task_t *task;
  size_t submission_index;
} scheduled_task_t;

static task_t *submitted_tasks[MAX_SUBMITTED_TASKS];
static size_t submitted_count;
static sched_policy_t active_policy = EDF;
static sched_stats_t scheduler_stats;
static long double total_response_us;
static pthread_mutex_t scheduler_mutex = PTHREAD_MUTEX_INITIALIZER;

static int task_is_valid(const task_t *task)
{
  if (task == NULL || task->C_us <= 0 ||
      task->T_us < 0 || task->D_us < 0) {
    return 0;
  }
  if (active_policy == AI &&
      (!isfinite(task->risk) || task->risk < 0.0 || task->risk > 1.0)) {
    return 0;
  }
  return 1;
}

int submit_task(task_t *task)
{
  int priority;
  int result;

  result = pthread_mutex_lock(&scheduler_mutex);
  if (result != 0) return -result;
  if (submitted_count >= MAX_SUBMITTED_TASKS) {
    pthread_mutex_unlock(&scheduler_mutex);
    return -E2BIG;
  }
  if (!task_is_valid(task)) {
    pthread_mutex_unlock(&scheduler_mutex);
    return -EINVAL;
  }
  priority = scheduler_task_priority(task, active_policy);
  if (priority < 0) {
    pthread_mutex_unlock(&scheduler_mutex);
    return priority;
  }
  task->priority = priority;
  submitted_tasks[submitted_count++] = task;
  result = pthread_mutex_unlock(&scheduler_mutex);
  return result == 0 ? 0 : -result;
}

int set_policy(sched_policy_t policy)
{
  size_t index;
  int result;

  if (scheduler_validate_policy(policy) != 0) return -EINVAL;
  result = pthread_mutex_lock(&scheduler_mutex);
  if (result != 0) return -result;
  for (index = 0; index < submitted_count; index++) {
    int priority;
    task_t *task = submitted_tasks[index];
    if (task == NULL || task->C_us <= 0 ||
        task->T_us < 0 || task->D_us < 0 ||
        (policy == AI && (!isfinite(task->risk) ||
                          task->risk < 0.0 || task->risk > 1.0))) {
      pthread_mutex_unlock(&scheduler_mutex);
      return -EINVAL;
    }
    priority = scheduler_task_priority(task, policy);
    if (priority < 0) {
      pthread_mutex_unlock(&scheduler_mutex);
      return priority;
    }
  }
  active_policy = policy;
  for (index = 0; index < submitted_count; index++) {
    submitted_tasks[index]->priority =
      scheduler_task_priority(submitted_tasks[index], active_policy);
  }
  result = pthread_mutex_unlock(&scheduler_mutex);
  return result == 0 ? 0 : -result;
}

int run(void)
{
  scheduled_task_t ordered[MAX_SUBMITTED_TASKS];
  long long responses[MAX_SUBMITTED_TASKS];
  size_t misses = 0;
  size_t index;
  long long elapsed_us = 0;
  long double response_sum = 0.0L;
  int result;

  result = pthread_mutex_lock(&scheduler_mutex);
  if (result != 0) return -result;
  for (index = 0; index < submitted_count; index++) {
    ordered[index].task = submitted_tasks[index];
    ordered[index].submission_index = index;
  }
  for (index = 1; index < submitted_count; index++) {
    scheduled_task_t current = ordered[index];
    size_t position = index;
    while (position > 0) {
      int precedes = scheduler_task_precedes(
        current.task, 0, current.submission_index,
        ordered[position - 1].task, 0, ordered[position - 1].submission_index,
        active_policy);
      if (precedes < 0) {
        pthread_mutex_unlock(&scheduler_mutex);
        return precedes;
      }
      if (precedes == 0) break;
      ordered[position] = ordered[position - 1];
      position--;
    }
    ordered[position] = current;
  }

  for (index = 0; index < submitted_count; index++) {
    task_t *task = ordered[index].task;
    if (!task_is_valid(task) || elapsed_us > LLONG_MAX - task->C_us) {
      pthread_mutex_unlock(&scheduler_mutex);
      return -EINVAL;
    }
    elapsed_us += task->C_us;
    responses[index] = elapsed_us;
    response_sum += (long double)responses[index];
    if (task->D_us > 0 && responses[index] > task->D_us) misses++;
  }
  if (scheduler_stats.jobs > SIZE_MAX - submitted_count ||
      scheduler_stats.misses > SIZE_MAX - misses) {
    pthread_mutex_unlock(&scheduler_mutex);
    return -EOVERFLOW;
  }

  printf("Scheduler policy=%s\n",
         active_policy == RM ? "RM" : active_policy == DM ? "DM" :
         active_policy == EDF ? "EDF" : "AI");
  elapsed_us = 0;
  for (index = 0; index < submitted_count; index++) {
    task_t *task = ordered[index].task;
    elapsed_us += task->C_us;
    printf("%s C=%d us T=%d us D=%d us priority=%d response_us=%lld missed=%s\n",
           task->name, task->C_us, task->T_us, task->D_us, task->priority,
           responses[index],
           task->D_us > 0 && responses[index] > task->D_us ? "yes" : "no");
  }
  scheduler_stats.jobs += submitted_count;
  scheduler_stats.misses += misses;
  total_response_us += response_sum;
  scheduler_stats.average_response_us = scheduler_stats.jobs == 0
    ? 0.0 : (double)(total_response_us / scheduler_stats.jobs);
  for (index = 0; index < submitted_count; index++) {
    if (responses[index] > scheduler_stats.max_response_us) {
      scheduler_stats.max_response_us = responses[index];
    }
  }
  submitted_count = 0;
  result = pthread_mutex_unlock(&scheduler_mutex);
  return result == 0 ? 0 : -result;
}

int sched_get_stats(sched_stats_t *stats)
{
  int result;
  if (stats == NULL) return -EINVAL;
  result = pthread_mutex_lock(&scheduler_mutex);
  if (result != 0) return -result;
  *stats = scheduler_stats;
  result = pthread_mutex_unlock(&scheduler_mutex);
  return result == 0 ? 0 : -result;
}
