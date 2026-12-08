CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
CPPFLAGS ?= -D_POSIX_C_SOURCE=200809L
LDLIBS ?= -pthread

BUILD := build
TEST := tests/echo_test.c
BAD_INPUT_TEST := tests/bad_input_test.c
AI_BRIDGE_TEST := tests/ai_bridge_test.c
NET_TCP_TEST := tests/net_tcp_test.c
TCP_PROTOCOL_TEST := tests/tcp_protocol_test.c
AI_CLIENT_TEST := tests/ai_client_test.c
AI_TEST_DRIVER := tests/ai_test_driver.py
BENCH := tests/bench_latency.c
NODE_FLIGHTS := nodes/node_flights.c
NODE_DECISION := nodes/node_decision.c
P2_NODE_A := demo/p2_node_a.c

.PHONY: all clean test run-echo benchmark p2-node-a integration

all: $(BUILD)/echo_test $(BUILD)/bad_input_test $(BUILD)/ai_bridge_test \
	$(BUILD)/net_tcp_test $(BUILD)/bench_latency \
	$(BUILD)/tcp_protocol_test $(BUILD)/ai_client_test \
	$(BUILD)/node_flights $(BUILD)/node_decision $(BUILD)/p2_node_a

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/echo_test: $(TEST) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< $(LDLIBS)

$(BUILD)/bad_input_test: $(BAD_INPUT_TEST) net.c net.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(BAD_INPUT_TEST) net.c $(LDLIBS)

$(BUILD)/ai_bridge_test: $(AI_BRIDGE_TEST) nodes/ai_bridge.c nodes/ai_bridge.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(AI_BRIDGE_TEST) nodes/ai_bridge.c $(LDLIBS)

$(BUILD)/net_tcp_test: $(NET_TCP_TEST) net.c net.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(NET_TCP_TEST) net.c $(LDLIBS)

$(BUILD)/bench_latency: $(BENCH) net.c net.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(BENCH) net.c $(LDLIBS)

$(BUILD)/tcp_protocol_test: $(TCP_PROTOCOL_TEST) net.c net.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(TCP_PROTOCOL_TEST) net.c $(LDLIBS)

$(BUILD)/ai_client_test: $(AI_CLIENT_TEST) net.c net.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(AI_CLIENT_TEST) net.c $(LDLIBS)

$(BUILD)/node_flights: $(NODE_FLIGHTS) net.c net.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(NODE_FLIGHTS) net.c $(LDLIBS)

$(BUILD)/node_decision: $(NODE_DECISION) net.c net.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(NODE_DECISION) net.c $(LDLIBS)

$(BUILD)/p2_node_a: $(P2_NODE_A) net.c net.h ../events/injector.c ../events/monitors.c | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I.. -o $@ $(P2_NODE_A) net.c ../events/injector.c ../events/monitors.c \
		../common/util.c ../common/log.c $(LDLIBS)

p2-node-a: $(BUILD)/p2_node_a

test: all
	@set -eu; \
		./$(BUILD)/echo_test server >/tmp/p5_echo_server.log 2>&1 & \
		server_pid=$$!; \
		sleep 0.1; \
		./$(BUILD)/echo_test client; \
		wait "$$server_pid"; \
		cat /tmp/p5_echo_server.log; \
		NET_MODE=local NET_QUEUE_CAPACITY=16 ./$(BUILD)/bad_input_test; \
		./$(BUILD)/ai_bridge_test; \
		./$(BUILD)/net_tcp_test local; \
		NET_MODE=tcp NET_NODE=2 NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 \
			./$(BUILD)/net_tcp_test server >/tmp/p5_net_tcp_server.log 2>&1 & \
		server_pid=$$!; \
		sleep 0.1; \
		NET_MODE=tcp NET_NODE=0 NODE_A_HOST=127.0.0.1 NODE_A_PORT=5060 \
			NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 ./$(BUILD)/net_tcp_test client; \
		wait "$$server_pid"; \
		cat /tmp/p5_net_tcp_server.log; \
		NET_MODE=tcp NET_NODE=2 NODE_C_HOST=127.0.0.1 NODE_C_PORT=5071 \
			./$(BUILD)/tcp_protocol_test; \
		python3 $(AI_TEST_DRIVER) ./$(BUILD)/ai_client_test; \
		NET_MODE=tcp NET_NODE=2 NODE_A_HOST=127.0.0.1 NODE_A_PORT=25062 \
			NODE_C_HOST=127.0.0.1 NODE_C_PORT=25072 \
			./$(BUILD)/bench_latency receiver 100 0 >/tmp/p5_bench_receiver.log 2>&1 & \
		server_pid=$$!; \
		sleep 0.1; \
		timeout 20s env NET_MODE=tcp NET_NODE=0 NODE_A_HOST=127.0.0.1 NODE_A_PORT=25062 \
			NODE_C_HOST=127.0.0.1 NODE_C_PORT=25072 \
			./$(BUILD)/bench_latency sender 100 0; \
		wait "$$server_pid"; \
		cat /tmp/p5_bench_receiver.log; \
		python3 tests/demo_http_test.py

run-echo: $(BUILD)/echo_test
	@set -eu; \
		./$(BUILD)/echo_test server > /tmp/smart_airport_echo_server.log 2>&1 & \
		server_pid=$$!; \
		for delay in 1 2 3 4 5; do \
			if ./$(BUILD)/echo_test client; then break; fi; \
			sleep 0.1; \
		done; \
		wait "$$server_pid"; \
		cat /tmp/smart_airport_echo_server.log

benchmark: $(BUILD)/bench_latency
	./tests/run_benchmark.sh $(BUILD)/bench_latency results/highload 10000 \
		"2000 5000 10000 50000 0" 3 busywait

smoke:
	@sh tests/demo_smoke.sh

integration: test p2-node-a smoke
	@set -eu; \
		mkdir -p results/raw/integration; \
		python3 ../ai/ai_server.py --host 127.0.0.1 --port 5050 >results/raw/integration/p1_normal.log 2>&1 & ai_pid=$$!; \
		trap 'kill "$$ai_pid" 2>/dev/null || true; wait "$$ai_pid" 2>/dev/null || true' EXIT INT TERM; \
		sleep 0.5; \
		NET_MODE=tcp NET_NODE=2 NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 NODE_B_HOST=127.0.0.1 NODE_B_PORT=5050 \
			./$(BUILD)/node_decision >results/raw/integration/node_c_normal.log 2>&1 & c_pid=$$!; \
		sleep 0.5; \
		env -u RATE_MULTIPLIER NET_MODE=tcp NET_NODE=0 NODE_A_HOST=127.0.0.1 NODE_A_PORT=5060 NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 \
			./$(BUILD)/p2_node_a ../events/scenarios/normal.txt >results/raw/integration/node_a_normal.log 2>&1 & a_pid=$$!; \
		sleep 2; \
		ss -tnp >results/raw/integration/ss_normal.txt 2>&1 || true; \
		wait "$$a_pid"; \
		wait "$$c_pid"; \
		kill "$$ai_pid" 2>/dev/null || true; wait "$$ai_pid" 2>/dev/null || true; \
		trap - EXIT INT TERM; \
		python3 ../ai/ai_server.py --host 127.0.0.1 --port 5050 >results/raw/integration/p1_overload.log 2>&1 & ai_pid=$$!; \
		trap 'kill "$$ai_pid" 2>/dev/null || true; wait "$$ai_pid" 2>/dev/null || true' EXIT INT TERM; \
		sleep 0.5; \
		NET_MODE=tcp NET_NODE=2 NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 NODE_B_HOST=127.0.0.1 NODE_B_PORT=5050 \
			./$(BUILD)/node_decision >results/raw/integration/node_c_overload.log 2>&1 & c_pid=$$!; \
		sleep 0.5; \
		RATE_MULTIPLIER=2 NET_MODE=tcp NET_NODE=0 NODE_A_HOST=127.0.0.1 NODE_A_PORT=5060 NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 \
			./$(BUILD)/p2_node_a ../events/scenarios/normal.txt >results/raw/integration/node_a_overload.log 2>&1 & a_pid=$$!; \
		sleep 2; \
		ss -tnp >results/raw/integration/ss_overload.txt 2>&1 || true; \
		wait "$$a_pid"; \
		wait "$$c_pid"; \
		kill "$$ai_pid" 2>/dev/null || true; wait "$$ai_pid" 2>/dev/null || true; \
		trap - EXIT INT TERM; \
		echo "[P5 integration] PASS normal and overload separate-process TCP runs"; \
		cat results/raw/integration/node_a_normal.log; \
		cat results/raw/integration/node_c_normal.log; \
		cat results/raw/integration/p1_normal.log; \
		cat results/raw/integration/node_a_overload.log; \
		cat results/raw/integration/node_c_overload.log

clean:
	rm -rf $(BUILD)
