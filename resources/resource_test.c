#define _POSIX_C_SOURCE 200809L
#include "resources.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int failures;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      printf("FAIL line %d: %s\n", __LINE__, #condition);                       \
      failures++;                                                               \
    }                                                                           \
  } while (0)

static void deadline_in(struct timespec *ts, long milliseconds)
{
  if (clock_gettime(CLOCK_MONOTONIC, ts) != 0) {
    ts->tv_sec = 0;
    ts->tv_nsec = 0;
  }
  ts->tv_sec += milliseconds / 1000;
  ts->tv_nsec += (milliseconds % 1000) * 1000000L;
  if (ts->tv_nsec >= 1000000000L) {
    ts->tv_sec++;
    ts->tv_nsec -= 1000000000L;
  }
}

int main(void)
{
  char gate[16];
  char again[16];
  struct timespec deadline;
  int index;

  /* Gates: no double allocation, idempotent re-reservation, fallback. */
  CHECK(reserve_gate("TU701", gate, sizeof(gate)) == 0);
  CHECK(strcmp(gate, "G15") == 0);
  CHECK(reserve_gate("TU701", again, sizeof(again)) == 0);
  CHECK(strcmp(again, "G15") == 0);
  CHECK(reserve_gate("TU702", gate, sizeof(gate)) == 0);
  CHECK(strcmp(gate, "G18") == 0);
  CHECK(gate_available("G12") == 0);
  CHECK(gate_available("G15") == 0);
  CHECK(gate_available("G18") == 0);
  CHECK(reserve_gate("TU703", gate, sizeof(gate)) == -ENOSPC);
  CHECK(release_gate("G15") == 0);
  CHECK(gate_available("G15") == 1);
  CHECK(reserve_gate("TU703", gate, sizeof(gate)) == 0);
  CHECK(strcmp(gate, "G15") == 0);
  CHECK(release_gate("G99") == -ENOENT);

  /* Buses: exactly five permits; the sixth waiter times out. */
  CHECK(buses_available() == 5);
  for (index = 0; index < 5; index++) {
    CHECK(acquire_bus() == 0);
  }
  CHECK(buses_available() == 0);
  deadline_in(&deadline, 20);
  CHECK(acquire_bus_timed(&deadline) == -ETIMEDOUT);
  CHECK(release_bus() == 0);
  CHECK(buses_available() == 1);
  deadline_in(&deadline, 20);
  CHECK(acquire_bus_timed(&deadline) == 0);
  CHECK(acquire_bus_timed(NULL) == -EINVAL);

  printf("resource API test: %s (%d failure(s))\n",
         failures == 0 ? "PASS" : "FAIL", failures);
  return failures == 0 ? 0 : 1;
}
