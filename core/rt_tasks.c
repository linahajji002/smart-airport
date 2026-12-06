#define _POSIX_C_SOURCE 200809L
#include "rt.h"
#include "../common/log.h"
#include "../common/util.h"
#include "../events/events.h"
#include "decision.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <string.h>

static void ai_prediction_task(void)
{
  decision_ai_prediction_task();
}

static void critical_alert_task(void)
{
  decision_critical_alert_task();
}

static void historical_analysis_task(void)
{
  decision_historical_analysis_task();
}

int start_project_tasks(void)
{
  int result;
  result = start_periodic(flight_monitor, 100000, 100000);
  if (result != 0) return result;
  result = start_periodic(queue_monitor, 500000, 500000);
  if (result != 0) return result;
  result = start_sporadic(ai_prediction_task, 200000);
  if (result != 0) return result;
  result = start_sporadic(decision_task, 100000);
  if (result != 0) return result;
  result = start_sporadic(critical_alert_task, 50000);
  if (result != 0) return result;
  return start_periodic(historical_analysis_task, 1000000, 5000000);
}

#define MAX_RT_TASKS 32

typedef struct {
  pthread_t thread;
  pthread_mutex_t mutex;
  pthread_cond_t condition;
  rt_task_fn fn;
  task_t task;
  int active;
  int stopping;
  int is_sporadic;
  int pending;
  int min_interarrival_us;
  long long pending_release_us;
  long long last_trigger_us;
} rt_slot_t;

typedef struct {
  char name[16];
  long long jobs;
  long long total_exec_us;
  long long max_exec_us;
  long long total_response_us;
  long long max_response_us;
  long long deadline_misses;
} task_stats_t;

typedef struct {
  rt_task_fn fn;
  const char *name;
  int C_us;
  int critical;
  int kind;
} task_spec_t;

typedef struct {
  rt_task_fn fn;
  const char *name;
} aperiodic_job_t;

static rt_slot_t slots[MAX_RT_TASKS];
static task_stats_t task_stats[16];
static size_t task_stats_count;
static size_t slot_count;
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t metrics_mutex = PTHREAD_MUTEX_INITIALIZER;
static FILE *metrics_file;
static int runtime_stopping;
static char metrics_path[512] = "results/task_metrics.csv";
static atomic_int rejection_message_id = ATOMIC_VAR_INIT(900000);

static const task_spec_t *find_task_spec(rt_task_fn fn)
{
  static const task_spec_t specs[] = {
    {flight_monitor, "T1_flight", 7000, 1, PERIODIC},
    {queue_monitor, "T2_queue", 25000, 0, PERIODIC},
    {ai_prediction_task, "T3_AI", 5000, 0, SPORADIC},
    {decision_task, "T4_decision", 5000, 1, SPORADIC},
    {critical_alert_task, "critical_alert", 1000, 1, SPORADIC},
    {historical_analysis_task, "historical_AI", 40000, 0, PERIODIC}
  };
  size_t index;
  for (index = 0; index < sizeof(specs) / sizeof(specs[0]); index++) {
    if (specs[index].fn == fn) return &specs[index];
  }
  return NULL;
}

static task_stats_t *find_or_add_stats(const char *name)
{
  size_t index;
  for (index = 0; index < task_stats_count; index++) {
    if (strcmp(task_stats[index].name, name) == 0) return &task_stats[index];
  }
  if (task_stats_count >= sizeof(task_stats) / sizeof(task_stats[0])) return NULL;
  snprintf(task_stats[task_stats_count].name, sizeof(task_stats[task_stats_count].name), "%s", name);
  return &task_stats[task_stats_count++];
}

static int ensure_metrics_file(void)
{
  if (metrics_file != NULL) return 0;
  metrics_file = fopen(metrics_path, "w");
  if (metrics_file == NULL) return -errno;
  if (fputs("task,job,release_us,start_us,end_us,exec_us,response_us,deadline_us,missed\n", metrics_file) == EOF ||
      fflush(metrics_file) != 0) {
    int error = errno == 0 ? EIO : errno;
    fclose(metrics_file);
    metrics_file = NULL;
    return -error;
  }
  return 0;
}

static void record_metrics(const char *name, int deadline_us, int has_deadline,
                           long long release_us, long long start_us, long long end_us)
{
  long long exec_us = end_us - start_us;
  long long response_us = end_us - release_us;
  long long deadline_at_us = has_deadline ? release_us + deadline_us : 0;
  int missed = has_deadline && end_us > deadline_at_us;
  task_stats_t *stats;

  pthread_mutex_lock(&metrics_mutex);
  stats = find_or_add_stats(name);
  if (stats != NULL) {
    long long job = ++stats->jobs;
    if (ensure_metrics_file() == 0) {
      fprintf(metrics_file, "%s,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%d\n",
              name, job, release_us, start_us, end_us, exec_us, response_us, deadline_at_us, missed);
      (void)fflush(metrics_file);
    }
    stats->total_exec_us += exec_us;
    stats->total_response_us += response_us;
    if (exec_us > stats->max_exec_us) stats->max_exec_us = exec_us;
    if (response_us > stats->max_response_us) stats->max_response_us = response_us;
    if (missed) stats->deadline_misses++;
  }
  pthread_mutex_unlock(&metrics_mutex);
}

static void execute_job(rt_slot_t *slot, long long release_us)
{
  long long start_us = now_us();
  long long end_us;
  slot->fn();
  end_us = now_us();
  if (start_us >= 0 && end_us >= start_us) {
    record_metrics(slot->task.name, slot->task.D_us, 1, release_us, start_us, end_us);
  }
}

static void add_us(struct timespec *time, int microseconds)
{
  time->tv_sec += microseconds / 1000000;
  time->tv_nsec += (long)(microseconds % 1000000) * 1000L;
  if (time->tv_nsec >= 1000000000L) {
    time->tv_sec++;
    time->tv_nsec -= 1000000000L;
  }
}

static long long timespec_to_us(const struct timespec *time)
{
  return (long long)time->tv_sec * 1000000LL + time->tv_nsec / 1000LL;
}

static void us_to_timespec(long long value_us, struct timespec *time)
{
  time->tv_sec = (time_t)(value_us / 1000000LL);
  time->tv_nsec = (long)(value_us % 1000000LL) * 1000L;
}

static int slot_is_stopping(rt_slot_t *slot)
{
  int stopping;
  pthread_mutex_lock(&slot->mutex);
  stopping = slot->stopping;
  pthread_mutex_unlock(&slot->mutex);
  return stopping;
}

static void wait_for_release(rt_slot_t *slot, const struct timespec *release)
{
  long long release_us = timespec_to_us(release);
  while (!slot_is_stopping(slot)) {
    long long current_us = now_us();
    long long wake_us;
    struct timespec wake;
    if (current_us < 0 || current_us >= release_us) return;
    wake_us = current_us + 50000LL;
    if (wake_us > release_us) wake_us = release_us;
    us_to_timespec(wake_us, &wake);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, NULL) == EINTR) {
      if (slot_is_stopping(slot)) return;
    }
  }
}

static void *periodic_worker(void *argument)
{
  rt_slot_t *slot = argument;
  struct timespec release;
  clock_gettime(CLOCK_MONOTONIC, &release);
  for (;;) {
    execute_job(slot, timespec_to_us(&release));
    add_us(&release, slot->task.T_us);
    if (slot_is_stopping(slot)) break;
    wait_for_release(slot, &release);
    if (slot_is_stopping(slot)) break;
  }
  return NULL;
}

static void realtime_after_ms(struct timespec *deadline, long milliseconds)
{
  clock_gettime(CLOCK_REALTIME, deadline);
  deadline->tv_sec += milliseconds / 1000;
  deadline->tv_nsec += (milliseconds % 1000) * 1000000L;
  if (deadline->tv_nsec >= 1000000000L) {
    deadline->tv_sec++;
    deadline->tv_nsec -= 1000000000L;
  }
}

static void *sporadic_worker(void *argument)
{
  rt_slot_t *slot = argument;
  for (;;) {
    long long release_us;
    pthread_mutex_lock(&slot->mutex);
    while (!slot->pending && !slot->stopping) {
      struct timespec wake;
      realtime_after_ms(&wake, 250);
      (void)pthread_cond_timedwait(&slot->condition, &slot->mutex, &wake);
    }
    if (slot->stopping) {
      pthread_mutex_unlock(&slot->mutex);
      break;
    }
    slot->pending = 0;
    release_us = slot->pending_release_us;
    pthread_mutex_unlock(&slot->mutex);
    execute_job(slot, release_us);
  }
  return NULL;
}

static int create_task(rt_task_fn fn, int period_us, int deadline_us, int sporadic)
{
  rt_slot_t *slot;
  const task_spec_t *spec;
  int result;
  if (fn == NULL || deadline_us <= 0 || (!sporadic && period_us <= 0)) return -EINVAL;
  pthread_mutex_lock(&registry_mutex);
  if (runtime_stopping || slot_count >= MAX_RT_TASKS) {
    pthread_mutex_unlock(&registry_mutex);
    return runtime_stopping ? -ESHUTDOWN : -ENOSPC;
  }
  for (size_t index = 0; index < slot_count; index++) {
    if (slots[index].fn == fn) {
      pthread_mutex_unlock(&registry_mutex);
      return -EEXIST;
    }
  }
  slot = &slots[slot_count];
  memset(slot, 0, sizeof(*slot));
  pthread_mutex_init(&slot->mutex, NULL);
  pthread_cond_init(&slot->condition, NULL);
  slot->fn = fn;
  slot->is_sporadic = sporadic;
  slot->min_interarrival_us = deadline_us;
  slot->last_trigger_us = -1;
  slot->task.T_us = sporadic ? deadline_us : period_us;
  slot->task.D_us = deadline_us;
  slot->task.priority = 0;
  spec = find_task_spec(fn);
  if (spec != NULL) {
    snprintf(slot->task.name, sizeof(slot->task.name), "%s", spec->name);
    slot->task.C_us = spec->C_us;
    slot->task.critical = spec->critical;
    slot->task.kind = spec->kind;
  } else {
    snprintf(slot->task.name, sizeof(slot->task.name), "%s", "unnamed");
    slot->task.critical = 0;
    slot->task.kind = sporadic ? SPORADIC : PERIODIC;
  }
  result = pthread_create(&slot->thread, NULL, sporadic ? sporadic_worker : periodic_worker, slot);
  if (result != 0) {
    pthread_cond_destroy(&slot->condition);
    pthread_mutex_destroy(&slot->mutex);
    pthread_mutex_unlock(&registry_mutex);
    return -result;
  }
  slot->active = 1;
  slot_count++;
  pthread_mutex_unlock(&registry_mutex);
  return 0;
}

int start_periodic(rt_task_fn fn, int T_us, int D_us)
{
  return create_task(fn, T_us, D_us, 0);
}

int start_sporadic(rt_task_fn fn, int D_us)
{
  return create_task(fn, 0, D_us, 1);
}

int trigger_sporadic(rt_task_fn fn)
{
  size_t index;
  long long trigger_us;
  rt_slot_t *rejected_slot = NULL;
  int result = -ENOENT;
  if (fn == NULL) return -EINVAL;
  trigger_us = now_us();
  if (trigger_us < 0) return -errno;
  pthread_mutex_lock(&registry_mutex);
  for (index = 0; index < slot_count; index++) {
    rt_slot_t *slot = &slots[index];
    if (slot->fn == fn && slot->is_sporadic) {
      pthread_mutex_lock(&slot->mutex);
      if (slot->stopping) {
        result = -ESHUTDOWN;
      } else if (slot->pending ||
                 (slot->last_trigger_us >= 0 && trigger_us - slot->last_trigger_us < slot->min_interarrival_us)) {
        result = -EAGAIN;
        rejected_slot = slot;
      } else {
        slot->pending_release_us = trigger_us;
        slot->last_trigger_us = trigger_us;
        slot->pending = 1;
        pthread_cond_signal(&slot->condition);
        result = 0;
      }
      pthread_mutex_unlock(&slot->mutex);
      break;
    }
  }
  pthread_mutex_unlock(&registry_mutex);
  if (rejected_slot != NULL) {
    message_t event = {0};
    event.id = atomic_fetch_add(&rejection_message_id, 1);
    event.type = EV_DECISION;
    snprintf(event.origin, sizeof(event.origin), "%s", "RUNTIME");
    snprintf(event.flight, sizeof(event.flight), "%s", "NONE");
    event.timestamp_us = trigger_us;
    snprintf(event.payload, sizeof(event.payload), "trigger_rejected;task=%s;reason=min_interarrival",
             rejected_slot->task.name);
    (void)log_event(NODE_DECISION_C, &event);
  }
  return result;
}

int rt_trigger_ai_prediction(void)
{
  return trigger_sporadic(ai_prediction_task);
}

int rt_trigger_decision(void)
{
  return trigger_sporadic(decision_task);
}

int rt_trigger_critical_alert(void)
{
  return trigger_sporadic(critical_alert_task);
}

static void *aperiodic_worker(void *argument)
{
  aperiodic_job_t *job = argument;
  long long release_us = now_us();
  long long start_us;
  long long end_us;
  if (release_us < 0) return NULL;
  start_us = now_us();
  job->fn();
  end_us = now_us();
  if (start_us >= 0 && end_us >= start_us) {
    record_metrics(job->name, 0, 0, release_us, start_us, end_us);
  }
  return NULL;
}

int run_aperiodic(rt_task_fn fn, const char *name, int estimated_C_us)
{
  aperiodic_job_t job;
  pthread_t thread;
  int result;
  if (fn == NULL || name == NULL || name[0] == '\0' || estimated_C_us < 0) return -EINVAL;
  job.fn = fn;
  job.name = name;
  result = pthread_create(&thread, NULL, aperiodic_worker, &job);
  if (result != 0) return -result;
  result = pthread_join(thread, NULL);
  return result == 0 ? 0 : -result;
}

void rt_record_task_job(const task_t *task, long long release_us, long long start_us, long long end_us)
{
  if (task == NULL || end_us < start_us || start_us < release_us) return;
  record_metrics(task->name, task->D_us, task->kind != APERIODIC && task->D_us > 0,
                 release_us, start_us, end_us);
}

int rt_set_metrics_path(const char *path)
{
  int result = 0;
  if (path == NULL || path[0] == '\0') return -EINVAL;
  pthread_mutex_lock(&metrics_mutex);
  if (metrics_file != NULL) result = -EBUSY;
  else if (snprintf(metrics_path, sizeof(metrics_path), "%s", path) >= (int)sizeof(metrics_path)) result = -ENAMETOOLONG;
  pthread_mutex_unlock(&metrics_mutex);
  return result;
}

void rt_print_summary(void)
{
  size_t index;
  pthread_mutex_lock(&metrics_mutex);
  printf("task summary:\n");
  for (index = 0; index < task_stats_count; index++) {
    const task_stats_t *stats = &task_stats[index];
    double avg_exec = stats->jobs == 0 ? 0.0 : (double)stats->total_exec_us / (double)stats->jobs;
    double avg_response = stats->jobs == 0 ? 0.0 : (double)stats->total_response_us / (double)stats->jobs;
    printf("%s: jobs=%lld avg_exec_us=%.2f max_exec_us=%lld avg_response_us=%.2f max_response_us=%lld deadline_misses=%lld\n",
           stats->name, stats->jobs, avg_exec, stats->max_exec_us, avg_response,
           stats->max_response_us, stats->deadline_misses);
  }
  pthread_mutex_unlock(&metrics_mutex);
}

int rt_init(void)
{
  static const char *summary_names[] = {
    "T1_flight", "T2_queue", "T3_AI", "T4_decision", "critical_alert",
    "historical_AI", "find_gate", "compute_path", "notify"
  };
  size_t index;
  int result;
  pthread_mutex_lock(&metrics_mutex);
  task_stats_count = 0;
  memset(task_stats, 0, sizeof(task_stats));
  for (index = 0; index < sizeof(summary_names) / sizeof(summary_names[0]); index++) {
    (void)find_or_add_stats(summary_names[index]);
  }
  result = ensure_metrics_file();
  pthread_mutex_unlock(&metrics_mutex);
  return result;
}

int rt_shutdown(void)
{
  size_t index;
  int result = 0;
  pthread_mutex_lock(&registry_mutex);
  runtime_stopping = 1;
  for (index = 0; index < slot_count; index++) {
    pthread_mutex_lock(&slots[index].mutex);
    slots[index].stopping = 1;
    pthread_cond_broadcast(&slots[index].condition);
    pthread_mutex_unlock(&slots[index].mutex);
  }
  pthread_mutex_unlock(&registry_mutex);
  for (index = 0; index < slot_count; index++) {
    if (slots[index].active) {
      int join_result = pthread_join(slots[index].thread, NULL);
      if (join_result != 0 && result == 0) result = -join_result;
      slots[index].active = 0;
    }
    pthread_cond_destroy(&slots[index].condition);
    pthread_mutex_destroy(&slots[index].mutex);
  }
  slot_count = 0;
  pthread_mutex_lock(&metrics_mutex);
  if (metrics_file != NULL) {
    if (fclose(metrics_file) != 0) result = -errno;
    metrics_file = NULL;
  }
  pthread_mutex_unlock(&metrics_mutex);
  return result;
}