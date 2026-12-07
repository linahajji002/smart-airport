#include "scheduler.h"

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <math.h>

/*
 * AI priority orders critical jobs by real EDF ahead of all non-critical jobs;
 * non-critical jobs use virtual_deadline = release + D * (1 - 0.5 * risk),
 * clamped to at least release + C. Deadline misses always use the real
 * deadline. Risk above 0.8 is urgent.
 */

int scheduler_validate_policy(sched_policy_t policy)
{
  return policy == RM || policy == DM || policy == EDF || policy == AI ? 0 : -EINVAL;
}

int scheduler_task_priority(const task_t *task, sched_policy_t policy)
{
  double virtual_deadline;
  int deadline;
  const int priority_class_span = INT_MAX / 2;

  if (task == NULL || scheduler_validate_policy(policy) != 0) return -EINVAL;
  if (policy == RM) return task->T_us > 0 ? task->T_us : INT_MAX;
  if (policy != AI) return task->D_us > 0 ? task->D_us : INT_MAX;
  if (!isfinite(task->risk) || task->risk < 0.0 || task->risk > 1.0) {
    return -EINVAL;
  }
  if (task->critical) {
    if (task->D_us <= 0) return priority_class_span;
    return task->D_us > priority_class_span ? priority_class_span : task->D_us;
  }

  virtual_deadline = task->D_us > 0
    ? (double)task->D_us * (1.0 - 0.5 * task->risk)
    : (double)task->C_us;
  if (virtual_deadline < task->C_us) virtual_deadline = task->C_us;
  if (virtual_deadline > priority_class_span - 1) {
    virtual_deadline = priority_class_span - 1;
  }
  deadline = (int)virtual_deadline;
  return priority_class_span + deadline;
}

int scheduler_task_precedes(const task_t *left, long long left_release_us,
                            size_t left_index, const task_t *right,
                            long long right_release_us, size_t right_index,
                            sched_policy_t policy)
{
  double left_key;
  double right_key;

  if (left == NULL || right == NULL ||
      scheduler_validate_policy(policy) != 0) {
    return -EINVAL;
  }
  if (policy == AI) {
    if (!isfinite(left->risk) || left->risk < 0.0 || left->risk > 1.0 ||
        !isfinite(right->risk) || right->risk < 0.0 || right->risk > 1.0) {
      return -EINVAL;
    }
    if (!!left->critical != !!right->critical) return left->critical ? 1 : 0;
  }
  if (policy == RM) {
    left_key = left->T_us > 0 ? left->T_us : (double)INT_MAX;
    right_key = right->T_us > 0 ? right->T_us : (double)INT_MAX;
  } else if (policy == AI && !left->critical) {
    left_key = (double)left_release_us +
      (left->D_us > 0 ? (double)left->D_us * (1.0 - 0.5 * left->risk) : left->C_us);
    right_key = (double)right_release_us +
      (right->D_us > 0 ? (double)right->D_us * (1.0 - 0.5 * right->risk) : right->C_us);
    if (left_key < (double)left_release_us + left->C_us) {
      left_key = (double)left_release_us + left->C_us;
    }
    if (right_key < (double)right_release_us + right->C_us) {
      right_key = (double)right_release_us + right->C_us;
    }
  } else if (policy == DM) {
    left_key = left->D_us > 0 ? left->D_us : (double)INT_MAX;
    right_key = right->D_us > 0 ? right->D_us : (double)INT_MAX;
  } else if (policy == EDF) {
    left_key = left->D_us > 0
      ? (double)left_release_us + left->D_us : (double)INT_MAX;
    right_key = right->D_us > 0
      ? (double)right_release_us + right->D_us : (double)INT_MAX;
  } else {
    left_key = (double)left_release_us + left->D_us;
    right_key = (double)right_release_us + right->D_us;
  }
  if (left_key != right_key) return left_key < right_key ? 1 : 0;
  if (left_index == right_index) return 0;
  return left_index < right_index ? 1 : 0;
}
