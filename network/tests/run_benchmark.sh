#!/usr/bin/env bash
set -eu

binary=${1:-build/bench_latency}
output_dir=${2:-results/highload}
count=${3:-10000}
rates=${4:-"2000 5000 10000 50000 0"}
repeats=${5:-3}
wait_mode=${6:-sleep}

if [[ "$wait_mode" != "sleep" && "$wait_mode" != "busywait" ]]; then
    echo "wait_mode must be sleep or busywait" >&2
    exit 2
fi

mkdir -p "$output_dir"
for rate in $rates; do
    for trial in $(seq 1 "$repeats"); do
        receiver_csv="$output_dir/tcp_${rate}_r${trial}_one_way.csv"
        sender_csv="$output_dir/tcp_${rate}_r${trial}_rtt.csv"
        receiver_log="$output_dir/tcp_${rate}_r${trial}_receiver.log"
        sender_log="$output_dir/tcp_${rate}_r${trial}_sender.log"

        timeout 90s env NET_MODE=tcp NET_NODE=2 \
            NODE_A_HOST=127.0.0.1 NODE_A_PORT=5060 \
            NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 \
            "$binary" receiver "$count" "$rate" "$trial" "$receiver_csv" \
            >"$receiver_log" 2>&1 &
        receiver_pid=$!
        trap 'kill "$receiver_pid" 2>/dev/null || true' EXIT
        sleep 0.1

        if ! kill -0 "$receiver_pid" 2>/dev/null; then
            wait "$receiver_pid" || true
            cat "$receiver_log"
            exit 1
        fi

        if ! timeout 90s env NET_MODE=tcp NET_NODE=0 \
            NODE_A_HOST=127.0.0.1 NODE_A_PORT=5060 \
            NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 \
            BENCH_WAIT_MODE="$wait_mode" \
            "$binary" sender "$count" "$rate" "$trial" "$sender_csv" \
            >"$sender_log" 2>&1; then
            cat "$sender_log"
            kill "$receiver_pid" 2>/dev/null || true
            wait "$receiver_pid" || true
            cat "$receiver_log"
            exit 1
        fi

        if ! wait "$receiver_pid"; then
            cat "$sender_log"
            cat "$receiver_log"
            exit 1
        fi
        trap - EXIT
        cat "$receiver_log"
        cat "$sender_log"
    done
done

python3 tests/summarize_benchmark.py "$output_dir"
