#define _POSIX_C_SOURCE 200809L
#include "resources.h"

#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  char name[4];
  char flight[8];
  int available;
} gate_t;

static gate_t gates[] = {
  {"G12", "", 0},
  {"G15", "", 1},
  {"G18", "", 1}
};
static pthread_mutex_t gate_mutex = PTHREAD_MUTEX_INITIALIZER;
static sem_t buses;
static pthread_once_t buses_once = PTHREAD_ONCE_INIT;

static void initialize_buses(void)
{
  (void)sem_init(&buses, 0, 5);
}

int reserve_gate(const char *flight, char *gate_out, size_t gate_size)
{
  size_t index;
  size_t preferred = sizeof(gates) / sizeof(gates[0]);
  int result = -ENOSPC;
  if (flight == NULL || gate_out == NULL || gate_size == 0) return -EINVAL;
  if (strcmp(flight, "TU701") == 0) preferred = 1;
  else if (strcmp(flight, "TU702") == 0) preferred = 2;
  pthread_mutex_lock(&gate_mutex);
  for (index = 0; index < sizeof(gates) / sizeof(gates[0]); index++) {
    if (gates[index].flight[0] != '\0' && strcmp(gates[index].flight, flight) == 0) {
      if (strlen(gates[index].name) + 1 > gate_size) result = -ENOSPC;
      else { snprintf(gate_out, gate_size, "%s", gates[index].name); result = 0; }
      pthread_mutex_unlock(&gate_mutex);
      return result;
    }
  }
  if (preferred < sizeof(gates) / sizeof(gates[0]) && gates[preferred].available) {
    index = preferred;
    if (strlen(gates[index].name) + 1 <= gate_size) {
      gates[index].available = 0;
      snprintf(gates[index].flight, sizeof(gates[index].flight), "%s", flight);
      snprintf(gate_out, gate_size, "%s", gates[index].name);
      pthread_mutex_unlock(&gate_mutex);
      return 0;
    }
    pthread_mutex_unlock(&gate_mutex);
    return -ENOSPC;
  }
  for (index = 0; index < sizeof(gates) / sizeof(gates[0]); index++) {
    if (gates[index].available) {
      if (strlen(gates[index].name) + 1 > gate_size) { result = -ENOSPC; break; }
      gates[index].available = 0;
      snprintf(gates[index].flight, sizeof(gates[index].flight), "%s", flight);
      snprintf(gate_out, gate_size, "%s", gates[index].name);
      result = 0;
      break;
    }
  }
  pthread_mutex_unlock(&gate_mutex);
  return result;
}

int release_gate(const char *gate)
{
  size_t index;
  if (gate == NULL) return -EINVAL;
  pthread_mutex_lock(&gate_mutex);
  for (index = 0; index < sizeof(gates) / sizeof(gates[0]); index++) {
    if (strcmp(gates[index].name, gate) == 0) {
      gates[index].flight[0] = '\0';
      gates[index].available = 1;
      pthread_mutex_unlock(&gate_mutex);
      return 0;
    }
  }
  pthread_mutex_unlock(&gate_mutex);
  return -ENOENT;
}

int acquire_bus(void)
{
  int result;
  pthread_once(&buses_once, initialize_buses);
  do { result = sem_wait(&buses); } while (result != 0 && errno == EINTR);
  return result == 0 ? 0 : -errno;
}

int release_bus(void)
{
  pthread_once(&buses_once, initialize_buses);
  return sem_post(&buses) == 0 ? 0 : -errno;
}