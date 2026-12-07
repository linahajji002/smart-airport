CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS ?= -D_POSIX_C_SOURCE=200809L
LDLIBS ?= -pthread
BUILD := build
COMMON := ../common/log.c ../common/util.c

.PHONY: all race-demo bench test run-demo run-bench run-test clean

all: $(BUILD)/race_demo_sync0 $(BUILD)/race_demo_sync1 $(BUILD)/resource_bench $(BUILD)/resource_test

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/race_demo_sync0: race_demo.c $(COMMON) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSYNC=0 -o $@ $^ $(LDLIBS)

$(BUILD)/race_demo_sync1: race_demo.c $(COMMON) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSYNC=1 -o $@ $^ $(LDLIBS)

$(BUILD)/resource_bench: resource_bench.c resources.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/resource_test: resource_test.c resources.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^ $(LDLIBS)

race-demo: $(BUILD)/race_demo_sync0 $(BUILD)/race_demo_sync1

bench: $(BUILD)/resource_bench

test: $(BUILD)/resource_test

run-demo: all
	cd .. && ./resources/$(BUILD)/race_demo_sync0 && ./resources/$(BUILD)/race_demo_sync1

run-bench: $(BUILD)/resource_bench
	cd .. && ./resources/$(BUILD)/resource_bench

run-test: $(BUILD)/resource_test
	cd .. && ./resources/$(BUILD)/resource_test

clean:
	rm -rf $(BUILD)
