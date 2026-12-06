#include "events.h"
#include "../common/log.h"
#include "../common/util.h"

#include <string.h>

void flight_monitor(void)
{
  static int id = 1000;
  message_t event = {0};
  event.id = id++;
  event.type = EV_FLIGHT_DELAY;
  strcpy(event.origin, "FLIGHTS");
  strcpy(event.flight, "TU701");
  event.timestamp_us = now_us();
  strcpy(event.payload, "monitor=flight;status=ok");
  (void)log_event(NODE_FLIGHTS_A, &event);
}

void queue_monitor(void)
{
  static int id = 2000;
  message_t event = {0};
  event.id = id++;
  event.type = EV_QUEUE_SPIKE;
  strcpy(event.origin, "FLIGHTS");
  strcpy(event.flight, "TU701");
  event.timestamp_us = now_us();
  strcpy(event.payload, "monitor=queue;people=0");
  (void)log_event(NODE_FLIGHTS_A, &event);
}