#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdio.h>

#ifndef SYNC
#define SYNC 1
#endif

#define THREADS 4
#define ITERATIONS 500000

static volatile long shared_counter;
static pthread_mutex_t counter_mutex = PTHREAD_MUTEX_INITIALIZER;

static void *increment_counter(void *unused)
{
  int iteration;
  (void)unused;
  for (iteration = 0; iteration < ITERATIONS; iteration++) {
#if SYNC
    pthread_mutex_lock(&counter_mutex);
#endif
    shared_counter++;
#if SYNC
    pthread_mutex_unlock(&counter_mutex);
#endif
  }
  return NULL;
}

int main(void)
{
  pthread_t threads[THREADS];
  int index;
  for (index = 0; index < THREADS; index++) {
    if (pthread_create(&threads[index], NULL, increment_counter, NULL) != 0) return 1;
  }
  for (index = 0; index < THREADS; index++) pthread_join(threads[index], NULL);
  printf("SYNC=%d expected=%d actual=%ld\n", SYNC, THREADS * ITERATIONS, shared_counter);
  return 0;
}