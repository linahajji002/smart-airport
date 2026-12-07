CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS ?= -D_POSIX_C_SOURCE=200809L
PORT_AI ?= 5050
PYTHON ?= python3
CPPFLAGS += -DPORT_AI=$(PORT_AI)
LDLIBS ?= -pthread
SYNC ?= 1
BUILD := build
COMMON := ../common/util.c ../common/log.c
SCHEDULER_SRC := $(if $(wildcard ../scheduler/sched.c),../scheduler/sched.c,../scheduler/sched_sim.c)

.PHONY: all clean race-demo scheduler-sim test-sched test-classic run run-overload

all: $(BUILD)/smart_airport $(BUILD)/race_demo $(BUILD)/sched_sim

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/smart_airport: main.c rt_tasks.c decision.c ../events/monitors.c ../events/injector.c ../resources/resources.c ../network/net.c ../scheduler/policies.c $(SCHEDULER_SRC) $(COMMON) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^ $(LDLIBS) -lm

$(BUILD)/race_demo: ../resources/race_demo.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSYNC=$(SYNC) -o $@ $< $(LDLIBS)

$(BUILD)/sched_sim: ../scheduler/sched_sim.c ../scheduler/policies.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSCHED_SIM_MAIN -o $@ $^ -lm

race-demo: $(BUILD)/race_demo

scheduler-sim: $(BUILD)/sched_sim

test-sched: $(BUILD)/sched_sim
	$(BUILD)/sched_sim --self-check

test-classic: $(BUILD)/sched_sim
	@for policy in rm dm edf; do \
		$(BUILD)/sched_sim --set classic --policy $$policy; \
	done

run: all
	@set -eu; \
		$(PYTHON) ../ai/ai_server.py --host 127.0.0.1 --port $(PORT_AI) >/dev/null 2>&1 & \
		ai_pid=$$!; \
		trap 'kill "$$ai_pid" 2>/dev/null || true; wait "$$ai_pid" 2>/dev/null || true' EXIT INT TERM; \
		cd ..; \
		RT_METRICS_FILE=results/task_metrics.csv RT_TIMELINE_FILE=results/timeline.csv \
		RT_SCENARIO_FILE=events/scenarios/normal.txt ./core/$(BUILD)/smart_airport

run-overload: all
	@set -eu; \
		$(PYTHON) ../ai/ai_server.py --host 127.0.0.1 --port $(PORT_AI) >/dev/null 2>&1 & \
		ai_pid=$$!; \
		trap 'kill "$$ai_pid" 2>/dev/null || true; wait "$$ai_pid" 2>/dev/null || true' EXIT INT TERM; \
		cd ..; \
		RT_METRICS_FILE=results/task_metrics_overload.csv RT_TIMELINE_FILE=results/timeline_overload.csv \
		RT_SCENARIO_FILE=events/scenarios/overload.txt ./core/$(BUILD)/smart_airport

clean:
	rm -rf $(BUILD)