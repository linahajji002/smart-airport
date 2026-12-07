#include "scheduler.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TASKS 16
#define MAX_JOBS 10000
#define MAX_SEGMENTS (MAX_JOBS * 2)

/*
 * A missed job remains eligible and runs to completion. Later jobs of the
 * same task are released normally and wait behind it.
 */

int scheduler_validate_policy(sched_policy_t policy);
int scheduler_task_priority(const task_t *task, sched_policy_t policy);
int scheduler_task_precedes(const task_t *left, long long left_release_us,
                            size_t left_index, const task_t *right,
                            long long right_release_us, size_t right_index,
                            sched_policy_t policy);

static const char *policy_display_name(sched_policy_t policy)
{
  switch (policy) {
    case RM: return "RM";
    case DM: return "DM";
    case EDF: return "EDF";
    case AI: return "AI";
    default: return "unknown";
  }
}

#ifdef SCHED_SIM_MAIN
typedef struct {
  char name[24];
  char flight[8];
  int execution_ms;
  int period_ms;
  int deadline_ms;
  int critical;
  double risk;
  bool one_shot;
} sim_task_t;

typedef struct {
  size_t task_index;
  int job_number;
  int release_ms;
  int deadline_ms;
  int remaining_ms;
  int start_ms;
  int end_ms;
  bool missed;
  bool completed;
} sim_job_t;

typedef struct {
  int start_ms;
  int end_ms;
  int task_index;
} gantt_segment_t;

typedef struct {
  sim_job_t jobs[MAX_JOBS];
  size_t job_count;
  gantt_segment_t segments[MAX_SEGMENTS];
  size_t segment_count;
  int hyperperiod_ms;
  int horizon_ms;
  int total_misses;
  double utilization;
} simulation_t;

static const sim_task_t default_tasks[] = {
  {"T1", "", 5, 20, 20, 1, 0.0, false},
  {"T2", "", 10, 50, 50, 0, 0.0, false},
  {"T3", "", 20, 100, 100, 0, 0.0, false}
};

static const sim_task_t classic_tasks[] = {
  {"T1", "", 2, 5, 5, 0, 0.0, false},
  {"T2", "", 4, 7, 7, 0, 0.0, false}
};

static const sched_policy_t policies[] = {RM, DM, EDF};
static const sched_policy_t comparison_policies[] = {RM, EDF, AI};

static const char *policy_name(sched_policy_t policy)
{
  switch (policy) {
    case RM: return "rm";
    case DM: return "dm";
    case EDF: return "edf";
    case AI: return "ai";
    default: return "unknown";
  }
}

static int gcd_int(int left, int right)
{
  while (right != 0) {
    int remainder = left % right;
    left = right;
    right = remainder;
  }
  return left;
}

static int task_hyperperiod(const sim_task_t *tasks, size_t task_count, int *out)
{
  size_t index;
  int result = 1;

  for (index = 0; index < task_count; index++) {
    int divisor;
    int reduced;
    if (tasks[index].one_shot) continue;
    if (tasks[index].period_ms <= 0) return -EINVAL;
    divisor = gcd_int(result, tasks[index].period_ms);
    reduced = result / divisor;
    if (reduced > INT_MAX / tasks[index].period_ms) return -ERANGE;
    result = reduced * tasks[index].period_ms;
  }
  *out = result;
  return 0;
}

static double task_utilization(const sim_task_t *tasks, size_t task_count)
{
  size_t index;
  double utilization = 0.0;
  for (index = 0; index < task_count; index++) {
    if (tasks[index].one_shot) continue;
    utilization += (double)tasks[index].execution_ms / tasks[index].period_ms;
  }
  return utilization;
}

static int scale_tasks(sim_task_t *tasks, size_t task_count, int scale_tenths)
{
  size_t index;

  if (tasks == NULL || scale_tenths <= 0) return -EINVAL;
  for (index = 0; index < task_count; index++) {
    int64_t scaled_execution;
    if (tasks[index].execution_ms <= 0) return -EINVAL;
    scaled_execution = ((int64_t)tasks[index].execution_ms * scale_tenths + 9) / 10;
    if (scaled_execution > INT_MAX) return -ERANGE;
    tasks[index].execution_ms = (int)scaled_execution;
  }
  return 0;
}

static double liu_layland_bound(size_t task_count)
{
  return (double)task_count * (pow(2.0, 1.0 / (double)task_count) - 1.0);
}

static bool policy_prefers_job(const sim_job_t *candidate,
                               const sim_job_t *current,
                               const sim_task_t *tasks,
                               sched_policy_t policy)
{
  if (policy == EDF) {
    int candidate_deadline =
      candidate->release_ms + tasks[candidate->task_index].deadline_ms;
    int current_deadline =
      current->release_ms + tasks[current->task_index].deadline_ms;
    if (candidate_deadline != current_deadline) {
      return candidate_deadline < current_deadline;
    }
    if (candidate->task_index != current->task_index) {
      return candidate->task_index < current->task_index;
    }
    return candidate->job_number < current->job_number;
  }

  task_t candidate_task = {0};
  task_t current_task = {0};
  const sim_task_t *candidate_sim_task = &tasks[candidate->task_index];
  const sim_task_t *current_sim_task = &tasks[current->task_index];
  int candidate_precedes;

  candidate_task.C_us = candidate_sim_task->execution_ms * 1000;
  candidate_task.T_us = candidate_sim_task->period_ms * 1000;
  candidate_task.D_us = candidate_sim_task->deadline_ms * 1000;
  candidate_task.critical = candidate_sim_task->critical;
  candidate_task.risk = candidate_sim_task->risk;
  current_task.C_us = current_sim_task->execution_ms * 1000;
  current_task.T_us = current_sim_task->period_ms * 1000;
  current_task.D_us = current_sim_task->deadline_ms * 1000;
  current_task.critical = current_sim_task->critical;
  current_task.risk = current_sim_task->risk;

  candidate_precedes = scheduler_task_precedes(
    &candidate_task, (long long)candidate->release_ms * 1000,
    candidate->task_index, &current_task,
    (long long)current->release_ms * 1000, current->task_index, policy);
  if (candidate_precedes != 0) return candidate_precedes > 0;
  if (candidate->task_index == current->task_index) {
    return candidate->job_number < current->job_number;
  }
  return candidate->task_index < current->task_index;
}

static int append_segment(simulation_t *simulation, int start_ms, int end_ms,
                          int task_index)
{
  gantt_segment_t *last;
  if (simulation->segment_count > 0) {
    last = &simulation->segments[simulation->segment_count - 1];
    if (last->task_index == task_index && last->end_ms == start_ms) {
      last->end_ms = end_ms;
      return 0;
    }
  }
  if (simulation->segment_count >= MAX_SEGMENTS) return -EOVERFLOW;
  simulation->segments[simulation->segment_count].start_ms = start_ms;
  simulation->segments[simulation->segment_count].end_ms = end_ms;
  simulation->segments[simulation->segment_count].task_index = task_index;
  simulation->segment_count++;
  return 0;
}

static bool all_jobs_completed(const simulation_t *simulation)
{
  size_t index;
  for (index = 0; index < simulation->job_count; index++) {
    if (!simulation->jobs[index].completed) return false;
  }
  return true;
}

static int simulate(const sim_task_t *tasks, size_t task_count,
                    sched_policy_t policy, simulation_t *simulation)
{
  int status;
  int now_ms = 0;
  int job_numbers[MAX_TASKS] = {0};
  size_t task_index;

  if (tasks == NULL || simulation == NULL || task_count == 0 ||
      task_count > MAX_TASKS ||
      scheduler_validate_policy(policy) != 0) {
    return -EINVAL;
  }
  memset(simulation, 0, sizeof(*simulation));
  status = task_hyperperiod(tasks, task_count, &simulation->hyperperiod_ms);
  if (status != 0) return status;

  simulation->utilization = task_utilization(tasks, task_count);
  if (simulation->utilization > 1.0 &&
      simulation->hyperperiod_ms > INT_MAX / 2) {
    return -ERANGE;
  }
  simulation->horizon_ms = simulation->hyperperiod_ms *
                           (simulation->utilization > 1.0 ? 2 : 1);
  if (simulation->horizon_ms <= 0) return -ERANGE;

  for (task_index = 0; task_index < task_count; task_index++) {
    if (tasks[task_index].execution_ms <= 0 ||
        (!tasks[task_index].one_shot && tasks[task_index].period_ms <= 0) ||
        tasks[task_index].deadline_ms <= 0) {
      return -EINVAL;
    }
  }

  while (now_ms < simulation->horizon_ms || !all_jobs_completed(simulation)) {
    int selected_job = -1;
    size_t index;

    if (now_ms < simulation->horizon_ms) {
      for (task_index = 0; task_index < task_count; task_index++) {
        if ((tasks[task_index].one_shot && now_ms == 0) ||
            (!tasks[task_index].one_shot &&
             now_ms % tasks[task_index].period_ms == 0)) {
          sim_job_t *job;
          if (now_ms > INT_MAX - tasks[task_index].deadline_ms) {
            return -ERANGE;
          }
          if (simulation->job_count >= MAX_JOBS) return -EOVERFLOW;
          job = &simulation->jobs[simulation->job_count++];
          job_numbers[task_index]++;
          job->task_index = task_index;
          job->job_number = job_numbers[task_index];
          job->release_ms = now_ms;
          job->deadline_ms = now_ms + tasks[task_index].deadline_ms;
          job->remaining_ms = tasks[task_index].execution_ms;
          job->start_ms = -1;
          job->end_ms = -1;
        }
      }
    }

    for (index = 0; index < simulation->job_count; index++) {
      sim_job_t *job = &simulation->jobs[index];
      if (!job->completed && !job->missed && job->deadline_ms <= now_ms) {
        job->missed = true;
        simulation->total_misses++;
      }
      if (!job->completed &&
          (selected_job < 0 ||
           policy_prefers_job(job, &simulation->jobs[selected_job], tasks, policy))) {
        selected_job = (int)index;
      }
    }

    if (selected_job >= 0) {
      sim_job_t *job = &simulation->jobs[selected_job];
      if (job->start_ms < 0) job->start_ms = now_ms;
      job->remaining_ms--;
      if (job->remaining_ms == 0) {
        job->completed = true;
        job->end_ms = now_ms + 1;
      }
      status = append_segment(simulation, now_ms, now_ms + 1,
                              (int)job->task_index);
    } else {
      status = append_segment(simulation, now_ms, now_ms + 1, -1);
    }
    if (status != 0) return status;
    if (now_ms == INT_MAX) return -ERANGE;
    now_ms++;
  }
  return 0;
}

static int write_run_csv(const char *path, const sim_task_t *tasks,
                         size_t task_count, const simulation_t *simulation)
{
  FILE *file = fopen(path, "w");
  size_t index;
  if (file == NULL) {
    fprintf(stderr, "error: cannot open %s: %s\n", path, strerror(errno));
    return -errno;
  }
  if (fprintf(file, "task,job,release_ms,start_ms,end_ms,response_ms,deadline_ms,missed\n") < 0) {
    fclose(file);
    return -EIO;
  }
  for (index = 0; index < simulation->job_count; index++) {
    const sim_job_t *job = &simulation->jobs[index];
    int response_ms = job->end_ms - job->release_ms;
    if (job->task_index >= task_count ||
        fprintf(file, "%s,%d,%d,%d,%d,%d,%d,%s\n",
                tasks[job->task_index].name, job->job_number,
                job->release_ms, job->start_ms, job->end_ms, response_ms,
                job->deadline_ms, job->missed ? "true" : "false") < 0) {
      fclose(file);
      return -EIO;
    }
  }
  if (fclose(file) != 0) {
    fprintf(stderr, "error: failed to finish writing %s\n", path);
    return -EIO;
  }
  return 0;
}

static void print_run(const sim_task_t *tasks, size_t task_count,
                      sched_policy_t policy, const simulation_t *simulation)
{
  size_t index;
  const char *rm_verdict;
  double bound = liu_layland_bound(task_count);

  if (simulation->utilization <= bound) rm_verdict = "yes";
  else if (simulation->utilization > 1.0) rm_verdict = "no";
  else rm_verdict = "inconclusive";

  printf("Utilization U: %.4f\n", simulation->utilization);
  printf("RM bound: %.4f\n", bound);
  printf("RM schedulable by the bound: %s\n", rm_verdict);
  printf("EDF schedulable (U <= 1): %s\n",
         simulation->utilization <= 1.0 ? "yes" : "no");
  printf("Hyperperiod: %d ms\n", simulation->hyperperiod_ms);
  printf("Simulation horizon: %d ms\n", simulation->horizon_ms);
  printf("Policy: %s\n", policy_display_name(policy));
  printf("Gantt chart:\n");
  for (index = 0; index < simulation->segment_count; index++) {
    const gantt_segment_t *segment = &simulation->segments[index];
    if (segment->task_index < 0) continue;
    printf("%d-%d %s\n", segment->start_ms, segment->end_ms,
           tasks[segment->task_index].name);
  }

  printf("Per-task summary:\n");
  for (index = 0; index < task_count; index++) {
    size_t job_index;
    int jobs = 0;
    int response_sum = 0;
    int max_response = 0;
    int misses = 0;
    bool first_response = true;
    printf("%s jobs=", tasks[index].name);
    for (job_index = 0; job_index < simulation->job_count; job_index++) {
      const sim_job_t *job = &simulation->jobs[job_index];
      int response;
      if (job->task_index != index) continue;
      response = job->end_ms - job->release_ms;
      jobs++;
      response_sum += response;
      if (response > max_response) max_response = response;
      if (job->missed) misses++;
    }
    printf("%d avg_response_ms=%.2f max_response_ms=%d deadline_misses=%d responses_ms=",
           jobs, jobs == 0 ? 0.0 : (double)response_sum / jobs,
           max_response, misses);
    for (job_index = 0; job_index < simulation->job_count; job_index++) {
      const sim_job_t *job = &simulation->jobs[job_index];
      if (job->task_index != index) continue;
      printf("%s%d", first_response ? "" : ",",
             job->end_ms - job->release_ms);
      first_response = false;
    }
    printf("\n");
  }
  printf("Total deadline misses: %d\n", simulation->total_misses);
}

static int run_default(sched_policy_t policy, const sim_task_t *source_tasks,
                       size_t task_count, int scale_tenths)
{
  sim_task_t tasks[MAX_TASKS];
  simulation_t *simulation = malloc(sizeof(*simulation));
  char csv_path[64];
  int status;

  if (simulation == NULL || source_tasks == NULL || task_count == 0 ||
      task_count > MAX_TASKS) {
    free(simulation);
    fprintf(stderr, "error: unable to allocate simulation state\n");
    return 1;
  }
  memcpy(tasks, source_tasks, task_count * sizeof(*tasks));
  status = scale_tasks(tasks, task_count, scale_tenths);
  if (status != 0) {
    free(simulation);
    fprintf(stderr, "error: scaled execution time is invalid or too large\n");
    return 1;
  }
  status = simulate(tasks, task_count, policy, simulation);
  if (status != 0) {
    free(simulation);
    fprintf(stderr, "error: simulation failed (%d)\n", status);
    return 1;
  }
  print_run(tasks, task_count, policy, simulation);
  if (snprintf(csv_path, sizeof(csv_path), "results/sched_%s.csv",
               policy_name(policy)) >= (int)sizeof(csv_path)) {
    free(simulation);
    fprintf(stderr, "error: CSV path is too long\n");
    return 1;
  }
  status = write_run_csv(csv_path, tasks, task_count, simulation);
  free(simulation);
  if (status != 0) return 1;
  printf("CSV: %s\n", csv_path);
  return 0;
}

static bool matches_expected_timeline(const simulation_t *simulation)
{
  static const struct {
    int start_ms;
    int end_ms;
    int task_index;
  } expected[] = {
    {0, 5, 0}, {5, 15, 1}, {15, 20, 2}, {20, 25, 0}, {25, 40, 2},
    {40, 45, 0}, {50, 60, 1}, {60, 65, 0}, {80, 85, 0}
  };
  size_t segment_index;
  size_t expected_index = 0;

  if (simulation->hyperperiod_ms != 100 || simulation->horizon_ms != 100) {
    return false;
  }
  for (segment_index = 0; segment_index < simulation->segment_count; segment_index++) {
    const gantt_segment_t *segment = &simulation->segments[segment_index];
    if (segment->task_index < 0) continue;
    if (expected_index >= sizeof(expected) / sizeof(expected[0]) ||
        segment->start_ms != expected[expected_index].start_ms ||
        segment->end_ms != expected[expected_index].end_ms ||
        segment->task_index != expected[expected_index].task_index) {
      return false;
    }
    expected_index++;
  }
  return expected_index == sizeof(expected) / sizeof(expected[0]);
}

static int run_self_check(void)
{
  size_t policy_index;
  int failures = 0;

  for (policy_index = 0; policy_index < sizeof(policies) / sizeof(policies[0]); policy_index++) {
    simulation_t *simulation = malloc(sizeof(*simulation));
    int status;
    if (simulation == NULL) {
      fprintf(stderr, "error: unable to allocate self-check state\n");
      return 1;
    }
    status = simulate(default_tasks, sizeof(default_tasks) / sizeof(default_tasks[0]),
                      policies[policy_index], simulation);
    if (status == 0 && simulation->total_misses == 0 &&
        matches_expected_timeline(simulation)) {
      printf("PASS: %s matches the expected 0-100 ms timeline (no deadline misses)\n",
             policy_name(policies[policy_index]));
    } else {
      printf("FAIL: %s does not match the expected 0-100 ms timeline\n",
             policy_name(policies[policy_index]));
      failures++;
    }
    free(simulation);
  }
  if (failures == 0) {
    printf("PASS: scheduler self-check (3/3 policies)\n");
    return 0;
  }
  printf("FAIL: scheduler self-check (%d/3 policies failed)\n", failures);
  return 1;
}

static size_t make_flight_tasks(sim_task_t tasks[MAX_TASKS])
{
  static const struct {
    const char *flight;
    double risk;
  } flights[] = {
    {"TU702", 0.20}, {"TU703", 0.65}, {"TU701", 0.87}
  };
  static const struct {
    const char *name;
    int execution_ms;
    int deadline_ms;
  } flight_jobs[] = {
    {"find_gate", 5, 20},
    {"compute_path", 10, 50},
    {"notify", 20, 100}
  };
  size_t task_count = 0;
  size_t flight_index;
  size_t job_index;

  tasks[task_count++] = (sim_task_t){"T1", "", 5, 20, 20, 1, 0.0, false};
  tasks[task_count++] = (sim_task_t){"T2", "", 10, 50, 50, 1, 0.0, false};
  for (flight_index = 0;
       flight_index < sizeof(flights) / sizeof(flights[0]); flight_index++) {
    for (job_index = 0;
         job_index < sizeof(flight_jobs) / sizeof(flight_jobs[0]); job_index++) {
      sim_task_t *task = &tasks[task_count++];
      (void)snprintf(task->name, sizeof(task->name), "%s_%s",
                     flights[flight_index].flight, flight_jobs[job_index].name);
      (void)snprintf(task->flight, sizeof(task->flight), "%s",
                     flights[flight_index].flight);
      task->execution_ms = flight_jobs[job_index].execution_ms;
      task->period_ms = flight_jobs[job_index].deadline_ms;
      task->deadline_ms = flight_jobs[job_index].deadline_ms;
      task->critical = 0;
      task->risk = flights[flight_index].risk;
      task->one_shot = true;
    }
  }
  return task_count;
}

static void print_flight_schedule(const sim_task_t *tasks, size_t task_count,
                                  sched_policy_t policy,
                                  const simulation_t *simulation)
{
  size_t index;
  printf("Flight schedule (%s):\n", policy_name(policy));
  for (index = 0; index < simulation->segment_count; index++) {
    const gantt_segment_t *segment = &simulation->segments[index];
    if (segment->task_index < 0 ||
        (size_t)segment->task_index >= task_count) continue;
    printf("%d-%d %s\n", segment->start_ms, segment->end_ms,
           tasks[segment->task_index].name);
  }
  printf("Total deadline misses: %d\n", simulation->total_misses);
}

static int run_flight_comparison(sched_policy_t selected_policy)
{
  FILE *csv_file = fopen("results/ai_vs_fixed.csv", "w");
  simulation_t *selected_simulation = NULL;
  sim_task_t selected_tasks[MAX_TASKS];
  size_t selected_task_count = 0;
  size_t policy_index;
  int status = 0;

  if (csv_file == NULL) {
    fprintf(stderr, "error: cannot open results/ai_vs_fixed.csv: %s\n",
            strerror(errno));
    return 1;
  }
  if (fprintf(csv_file,
              "policy,flight,task,risk,urgent,response_ms,missed,total_deadline_misses\n") < 0) {
    fclose(csv_file);
    return 1;
  }
  printf("Execution costs unchanged from the requested task set.\n");
  printf("policy,flight,task,risk,urgent,response_ms,missed,total_deadline_misses\n");

  for (policy_index = 0;
       policy_index < sizeof(comparison_policies) / sizeof(comparison_policies[0]);
       policy_index++) {
    sim_task_t tasks[MAX_TASKS];
    size_t task_count = make_flight_tasks(tasks);
    simulation_t *simulation = malloc(sizeof(*simulation));
    size_t job_index;

    if (simulation == NULL) {
      status = -ENOMEM;
      break;
    }
    status = simulate(tasks, task_count, comparison_policies[policy_index],
                      simulation);
    if (status != 0) {
      free(simulation);
      break;
    }

    for (job_index = 0; job_index < simulation->job_count; job_index++) {
      const sim_job_t *job = &simulation->jobs[job_index];
      const sim_task_t *task;
      const char *task_name;
      int response_ms;
      if (job->task_index < 2) continue;
      task = &tasks[job->task_index];
      task_name = strchr(task->name, '_');
      task_name = task_name == NULL ? task->name : task_name + 1;
      response_ms = job->end_ms - job->release_ms;
      if (printf("%s,%s,%s,%.2f,%s,%d,%s,%d\n",
                 policy_name(comparison_policies[policy_index]), task->flight,
                 task_name, task->risk, task->risk > 0.8 ? "yes" : "no",
                 response_ms, job->missed ? "yes" : "no",
                 simulation->total_misses) < 0 ||
          fprintf(csv_file, "%s,%s,%s,%.2f,%s,%d,%s,%d\n",
                  policy_name(comparison_policies[policy_index]), task->flight,
                  task_name, task->risk, task->risk > 0.8 ? "yes" : "no",
                  response_ms, job->missed ? "yes" : "no",
                  simulation->total_misses) < 0) {
        status = -EIO;
        break;
      }
    }
    if (comparison_policies[policy_index] == selected_policy) {
      memcpy(selected_tasks, tasks, task_count * sizeof(tasks[0]));
      selected_task_count = task_count;
      selected_simulation = simulation;
    } else {
      free(simulation);
    }
    if (status != 0) break;
  }

  if (fclose(csv_file) != 0 && status == 0) status = -EIO;
  if (status != 0) {
    free(selected_simulation);
    fprintf(stderr, "error: flight comparison failed (%d)\n", status);
    return 1;
  }
  if (selected_simulation == NULL) {
    fprintf(stderr, "error: no selected-policy schedule was produced\n");
    return 1;
  }
  print_flight_schedule(selected_tasks, selected_task_count, selected_policy,
                        selected_simulation);
  free(selected_simulation);
  printf("CSV: results/ai_vs_fixed.csv\n");
  return 0;
}

static void print_sweep_header(void)
{
  printf("%-5s %-7s %-8s %-13s %s\n",
         "policy", "scale", "U", "total_misses", "missed_tasks");
}

static void print_missed_tasks(FILE *output, const sim_task_t *tasks, size_t task_count,
                               const simulation_t *simulation, bool csv)
{
  size_t task_index;
  bool first_task = true;
  if (csv) fputc('"', output);
  for (task_index = 0; task_index < task_count; task_index++) {
    size_t job_index;
    bool task_missed = false;
    for (job_index = 0; job_index < simulation->job_count; job_index++) {
      if (simulation->jobs[job_index].task_index == task_index &&
          simulation->jobs[job_index].missed) {
        task_missed = true;
        break;
      }
    }
    if (!task_missed) continue;
    if (!first_task) fputc(csv ? ';' : ',', output);
    fprintf(output, "%s", tasks[task_index].name);
    first_task = false;
  }
  if (first_task) fprintf(output, "none");
  if (csv) fputc('"', output);
}

static int write_sweep_row(FILE *csv_file, const char *policy,
                           int scale_tenths, const sim_task_t *tasks,
                           size_t task_count, const simulation_t *simulation)
{
  printf("%-5s %d.%d     %-8.4f %-13d ", policy, scale_tenths / 10,
         scale_tenths % 10,
         simulation->utilization, simulation->total_misses);
  print_missed_tasks(stdout, tasks, task_count, simulation, false);
  putchar('\n');

  if (csv_file != NULL) {
    if (fprintf(csv_file, "%s,%d.%d,%.4f,%d,", policy,
                scale_tenths / 10, scale_tenths % 10,
                simulation->utilization, simulation->total_misses) < 0) {
      return -EIO;
    }
    print_missed_tasks(csv_file, tasks, task_count, simulation, true);
    if (fputc('\n', csv_file) == EOF) return -EIO;
  }
  return 0;
}

static int run_scale_sweep(void)
{
  FILE *csv_file = fopen("results/overload_table.csv", "w");
  int scale_tenths;
  size_t policy_index;
  int status = 0;

  if (csv_file == NULL) {
    fprintf(stderr, "error: cannot open results/overload_table.csv: %s\n",
            strerror(errno));
    return 1;
  }
  if (fprintf(csv_file, "policy,scale,U,total_misses,missed_tasks\n") < 0) {
    fclose(csv_file);
    return 1;
  }
  print_sweep_header();
  for (scale_tenths = 10; scale_tenths <= 25 && status == 0; scale_tenths++) {
    for (policy_index = 0;
         policy_index < sizeof(policies) / sizeof(policies[0]); policy_index++) {
      sim_task_t tasks[sizeof(default_tasks) / sizeof(default_tasks[0])];
      simulation_t *simulation = malloc(sizeof(*simulation));
      if (simulation == NULL) {
        status = -ENOMEM;
        break;
      }
      memcpy(tasks, default_tasks, sizeof(default_tasks));
      status = scale_tasks(tasks, sizeof(tasks) / sizeof(tasks[0]),
                           scale_tenths);
      if (status == 0) {
        status = simulate(tasks, sizeof(tasks) / sizeof(tasks[0]),
                          policies[policy_index], simulation);
      }
      if (status == 0) {
        status = write_sweep_row(csv_file, policy_name(policies[policy_index]),
                                 scale_tenths, tasks,
                                 sizeof(tasks) / sizeof(tasks[0]),
                                 simulation);
      }
      free(simulation);
      if (status != 0) break;
    }
  }
  if (fclose(csv_file) != 0 && status == 0) status = -EIO;
  if (status != 0) {
    fprintf(stderr, "error: overload sweep failed (%d)\n", status);
    return 1;
  }
  printf("CSV: results/overload_table.csv\n");
  return 0;
}

static int run_extra_sweep(void)
{
  int extra_count;
  int status = 0;

  for (extra_count = 0; extra_count <= 3 && status == 0; extra_count++) {
    sim_task_t tasks[MAX_TASKS];
    char csv_path[64];
    FILE *csv_file;
    size_t task_count = sizeof(default_tasks) / sizeof(default_tasks[0]) +
                        (size_t)extra_count;
    size_t policy_index;

    memcpy(tasks, default_tasks, sizeof(default_tasks));
    {
      int extra_index;
      for (extra_index = 0; extra_index < extra_count; extra_index++) {
        sim_task_t *task = &tasks[3 + extra_index];
        memset(task, 0, sizeof(*task));
        (void)snprintf(task->name, sizeof(task->name), "X%d", extra_index + 1);
        task->execution_ms = 3;
        task->period_ms = 30;
        task->deadline_ms = 30;
        task->critical = 0;
        task->risk = 0.0;
      }
    }
    (void)snprintf(csv_path, sizeof(csv_path),
                   "results/overload_extra_%d.csv", extra_count);
    csv_file = fopen(csv_path, "w");
    if (csv_file == NULL) {
      fprintf(stderr, "error: cannot open %s: %s\n", csv_path, strerror(errno));
      return 1;
    }
    if (fprintf(csv_file, "policy,scale,U,total_misses,missed_tasks\n") < 0) {
      fclose(csv_file);
      return 1;
    }
    printf("Extra periodic tasks: %d (C=3 ms, T=D=30 ms)\n", extra_count);
    print_sweep_header();
    for (policy_index = 0;
         policy_index < sizeof(policies) / sizeof(policies[0]); policy_index++) {
      simulation_t *simulation = malloc(sizeof(*simulation));
      if (simulation == NULL) {
        status = -ENOMEM;
        break;
      }
      status = simulate(tasks, task_count, policies[policy_index], simulation);
      if (status == 0) {
        status = write_sweep_row(csv_file, policy_name(policies[policy_index]),
                                 10, tasks, task_count, simulation);
      }
      free(simulation);
      if (status != 0) break;
    }
    if (fclose(csv_file) != 0 && status == 0) status = -EIO;
    if (status == 0) printf("CSV: %s\n\n", csv_path);
  }
  if (status != 0) {
    fprintf(stderr, "error: extra-task sweep failed (%d)\n", status);
    return 1;
  }
  return 0;
}

static int parse_policy(const char *value, sched_policy_t *policy)
{
  if (strcmp(value, "rm") == 0) *policy = RM;
  else if (strcmp(value, "dm") == 0) *policy = DM;
  else if (strcmp(value, "edf") == 0) *policy = EDF;
  else if (strcmp(value, "ai") == 0) *policy = AI;
  else return -EINVAL;
  return 0;
}

static int parse_scale(const char *value, int *scale_tenths)
{
  char *end = NULL;
  long whole;
  int tenths;
  while (isspace((unsigned char)*value)) value++;
  if (*value == '-') return -EINVAL;
  errno = 0;
  whole = strtol(value, &end, 10);
  if (errno != 0 || whole < 0 || whole > 1000) {
    return -EINVAL;
  }
  if (end == value && *value == '.') {
    if (value[1] < '0' || value[1] > '9' || value[2] != '\0') return -EINVAL;
    tenths = value[1] - '0';
    if (tenths == 0) return -EINVAL;
    *scale_tenths = tenths;
    return 0;
  }
  if (end == value) {
    return -EINVAL;
  }
  if (*end == '.') {
    if (end[1] == '\0') {
      tenths = (int)(whole * 10);
    } else if (end[1] >= '0' && end[1] <= '9' && end[2] == '\0') {
      tenths = (int)(whole * 10 + (end[1] - '0'));
    } else {
      return -EINVAL;
    }
  } else if (*end == '\0') {
    tenths = (int)(whole * 10);
  } else {
    return -EINVAL;
  }
  if (tenths <= 0 || tenths > 10000) return -EINVAL;
  *scale_tenths = tenths;
  return 0;
}

static void print_usage(const char *program)
{
  fprintf(stderr,
          "Usage: %s --policy rm|dm|edf|ai [--scale F]\n"
          "       %s --policy rm|edf|ai --scenario flights\n"
          "       %s --set default|classic --policy rm|dm|edf\n"
          "       %s --sweep\n"
          "       %s --sweep-extra\n"
          "       %s --self-check\n",
          program, program, program, program, program, program);
}

int main(int argc, char **argv)
{
  sched_policy_t policy = RM;
  int scale_tenths = 10;
  bool have_policy = false;
  bool have_scale = false;
  enum { MODE_RUN, MODE_SWEEP, MODE_EXTRA, MODE_SELF_CHECK, MODE_FLIGHTS } mode = MODE_RUN;
  bool have_mode = false;
  bool have_scenario = false;
  bool use_classic_set = false;
  bool have_set = false;
  int index;

  for (index = 1; index < argc; index++) {
    if (strcmp(argv[index], "--policy") == 0 && index + 1 < argc) {
      if (have_policy || parse_policy(argv[++index], &policy) != 0 || have_mode) {
        print_usage(argv[0]);
        return 2;
      }
      have_policy = true;
    } else if (strcmp(argv[index], "--scale") == 0 && index + 1 < argc) {
      if (have_scale || parse_scale(argv[++index], &scale_tenths) != 0 || have_mode) {
        print_usage(argv[0]);
        return 2;
      }
      have_scale = true;
    } else if (strcmp(argv[index], "--set") == 0 && index + 1 < argc) {
      const char *set_name = argv[++index];
      if (have_set || have_mode ||
          (strcmp(set_name, "default") != 0 && strcmp(set_name, "classic") != 0)) {
        print_usage(argv[0]);
        return 2;
      }
      use_classic_set = strcmp(set_name, "classic") == 0;
      have_set = true;
    } else if (strcmp(argv[index], "--sweep") == 0) {
      if (have_mode || have_policy || have_scale || have_set) {
        print_usage(argv[0]);
        return 2;
      }
      mode = MODE_SWEEP;
      have_mode = true;
    } else if (strcmp(argv[index], "--sweep-extra") == 0) {
      if (have_mode || have_policy || have_scale || have_set) {
        print_usage(argv[0]);
        return 2;
      }
      mode = MODE_EXTRA;
      have_mode = true;
    } else if (strcmp(argv[index], "--self-check") == 0) {
      if (have_mode || have_policy || have_scale || have_set) {
        print_usage(argv[0]);
        return 2;
      }
      mode = MODE_SELF_CHECK;
      have_mode = true;
    } else if (strcmp(argv[index], "--scenario") == 0 && index + 1 < argc) {
      if (have_scenario || strcmp(argv[++index], "flights") != 0) {
        print_usage(argv[0]);
        return 2;
      }
      have_scenario = true;
    } else {
      print_usage(argv[0]);
      return 2;
    }
  }

  if (have_scenario) {
    if (have_mode || have_scale || have_set ||
        (policy != RM && policy != EDF && policy != AI)) {
      print_usage(argv[0]);
      return 2;
    }
    mode = MODE_FLIGHTS;
  }
  if (have_scale && !have_policy) {
    print_usage(argv[0]);
    return 2;
  }
  switch (mode) {
    case MODE_SWEEP: return run_scale_sweep();
    case MODE_EXTRA: return run_extra_sweep();
    case MODE_SELF_CHECK: return run_self_check();
    case MODE_FLIGHTS: return run_flight_comparison(policy);
    case MODE_RUN:
      if (use_classic_set) {
        return run_default(policy, classic_tasks,
                           sizeof(classic_tasks) / sizeof(classic_tasks[0]),
                           scale_tenths);
      }
      return run_default(policy, default_tasks,
                         sizeof(default_tasks) / sizeof(default_tasks[0]),
                         scale_tenths);
  }
  return 2;
}
#else
static task_t *submitted_tasks[MAX_TASKS];
static size_t submitted_count;
static sched_policy_t active_policy = RM;

int submit_task(task_t *task)
{
  if (task == NULL || submitted_count >= MAX_TASKS) return -EINVAL;
  submitted_tasks[submitted_count++] = task;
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
  for (index = 0; index < submitted_count; index++) {
    int priority = scheduler_task_priority(submitted_tasks[index], active_policy);
    if (priority < 0) {
      submitted_count = 0;
      return priority;
    }
    submitted_tasks[index]->priority = priority;
  }
  printf("Scheduler policy=%s\n", policy_display_name(active_policy));
  for (index = 0; index < submitted_count; index++) {
    printf("%s C=%d us T=%d us D=%d us priority=%d\n",
           submitted_tasks[index]->name, submitted_tasks[index]->C_us,
           submitted_tasks[index]->T_us, submitted_tasks[index]->D_us,
           submitted_tasks[index]->priority);
  }
  submitted_count = 0;
  return 0;
}
#endif
