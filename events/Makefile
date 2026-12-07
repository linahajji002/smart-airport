CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS ?= -D_POSIX_C_SOURCE=200809L
LDLIBS ?= -pthread
PYTHON ?= python3
BUILD := build
# P2 code plus the day-one in-process transport and the shared log.
DEPS := injector.c monitors.c ../network/net.c ../common/log.c ../common/util.c
HEADERS := events.h events_internal.h

.PHONY: all test bench run-test run-bench random clean

all: $(BUILD)/events_test $(BUILD)/events_bench

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/events_test: events_test.c $(DEPS) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ events_test.c $(DEPS) $(LDLIBS)

$(BUILD)/events_bench: events_bench.c $(DEPS) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ events_bench.c $(DEPS) $(LDLIBS)

test: $(BUILD)/events_test

bench: $(BUILD)/events_bench

# Run from the repository root so results/ and scenarios/ resolve.
run-test: $(BUILD)/events_test
	cd .. && mkdir -p results && ./events/$(BUILD)/events_test

run-bench: $(BUILD)/events_bench
	cd .. && mkdir -p results && ./events/$(BUILD)/events_bench

# Regenerate the committed random scenario (same seed = same file).
random:
	cd .. && $(PYTHON) events/gen_scenario.py --seed 42 --duration-s 60 --rate 0.5 > events/scenarios/random.txt

clean:
	rm -rf $(BUILD)
