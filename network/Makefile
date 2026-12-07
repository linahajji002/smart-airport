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

.PHONY: all clean test run-echo benchmark

all: $(BUILD)/echo_test $(BUILD)/bad_input_test $(BUILD)/ai_bridge_test \
	$(BUILD)/net_tcp_test $(BUILD)/bench_latency \
	$(BUILD)/tcp_protocol_test $(BUILD)/ai_client_test \
	$(BUILD)/node_flights $(BUILD)/node_decision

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
		cat /tmp/p5_bench_receiver.log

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

clean:
	rm -rf $(BUILD)
