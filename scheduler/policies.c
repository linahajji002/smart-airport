#include "scheduler.h"

#include <errno.h>

int scheduler_validate_policy(sched_policy_t policy)
{
  return policy == RM || policy == DM || policy == EDF || policy == AI ? 0 : -EINVAL;
}