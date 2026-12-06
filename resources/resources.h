#ifndef SMART_AIRPORT_RESOURCES_H
#define SMART_AIRPORT_RESOURCES_H

#include <stddef.h>

int reserve_gate(const char *flight, char *gate_out, size_t gate_size);
int release_gate(const char *gate);
int acquire_bus(void);
int release_bus(void);

#endif