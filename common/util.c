#define _POSIX_C_SOURCE 200809L
#include "util.h"

#include <errno.h>
#include <time.h>

long long now_us(void)
{
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    return -errno;
  }
  return (long long)now.tv_sec * 1000000LL + now.tv_nsec / 1000LL;
}