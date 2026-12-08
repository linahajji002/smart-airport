# P5 - Distributed Communication

P5 is controlled by `NET_MODE=local|tcp`. The default is `local`, preserving
the current in-process behavior and `make run` / `make run-overload` workflows.

## Separate-process TCP mode

```sh
NET_MODE=tcp NET_NODE=2 \
NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 \
NODE_B_HOST=127.0.0.1 NODE_B_PORT=5050 \
./network/build/node_decision

NET_MODE=tcp NET_NODE=0 \
NODE_A_HOST=127.0.0.1 NODE_A_PORT=5060 \
NODE_C_HOST=127.0.0.1 NODE_C_PORT=5070 \
./network/build/node_flights events/scenarios/normal.txt

python3 ai/ai_server.py --host 127.0.0.1 --port 5050
```

## Environment variables

| Variable | Default | Purpose |
|---|---:|---|
| `NET_MODE` | `local` | `local` queue or real TCP transport |
| `NET_NODE` | `2` | listener node: 0=A, 1=B, 2=C, 3=passengers |
| `NET_QUEUE_CAPACITY` | `1024` | bounded inbound queue capacity |
| `NODE_A_HOST` | `127.0.0.1` | Node A host |
| `NODE_A_PORT` | `5060` | Node A TCP port |
| `NODE_B_HOST` | `127.0.0.1` | Node B/AI host |
| `NODE_B_PORT` | `5050` | Node B JSON TCP port |
| `NODE_C_HOST` | `127.0.0.1` | Node C host |
| `NODE_C_PORT` | `5070` | Node C TCP port |

## C-to-C framing

TCP is a byte stream, so every C message is framed as:

```text
4-byte big-endian body length
296-byte body
```

The body fields are encoded independently:

```text
id         signed 32-bit
type       signed 32-bit
origin     16 bytes, NUL-padded
flight      8 bytes, NUL-padded
timestamp   signed 64-bit, send time
payload   256 bytes, NUL-padded
```

No raw `message_t` struct or native enum value is transmitted. Reads and
writes loop until complete. Connect and send operations use a 150 ms timeout
inside per-peer background workers, never in the `send_msg()` caller.

## Queue and shutdown behavior

`recv_msg(node, msg)` blocks on the node's inbound condition variable.
The default capacity is 1024. Queue overflow increments `drop_count`, logs
the drop, and returns `-EAGAIN` from `send_msg()`. `net_shutdown()` drains available outbound work, stops background peer workers,
and broadcasts `-ESHUTDOWN` to blocked `recv_msg()` callers. Peer reconnect
uses exponential backoff from 50 ms to 1 s. If a peer is marked down,
`send_msg()` returns `-EHOSTUNREACH` immediately; while a connection is being
established it can queue messages up to the configured capacity. Asynchronous
transport failures are logged and counted as drops.

Receive timestamps and latency sums are internal P5 statistics. They are not
stored in `message_t.timestamp_us`, which remains the sender timestamp.

## C-to-Python JSON

Requests are JSON objects terminated by `\n`:

```json
{"id":42,"flight":"TU701","delay":20,"connections":35,"time_left":35,"gate_distance":600,"security_wait":18}
```

The bridge extracts `delay`, `connections`, `time_left`, `gate_distance`, and
`security_wait` from the payload. Missing fields use `20`, `35`, `35`, `600`,
and `18` respectively.

AI responses are converted to `EV_AI_RESULT`, origin `AI`, the same request
`id`, and a payload beginning with `risk=`:

```text
risk=0.8700;inference_ms=2.4000;source=server
```

Malformed JSON, invalid risk/inference values, mismatched IDs, oversized lines,
and unreachable AI servers are rejected or fall back according to P5 error
handling. The proposed P6 patch in `network/patches/` documents removal of
direct socket code.

## Build and test

```sh
make -C network test
make -C core
```

## TCP benchmark

Run the saturation benchmark from WSL2/Linux with separate sender and receiver
processes, 10,000 offered messages per load, and three repeated trials:

```sh
make -C network benchmark
```

The offered rates are 2,000, 5,000, 10,000, and 50,000 messages/s, followed
by an unthrottled run. Raw one-way and RTT samples, per-trial logs,
`tcp_repeat_summary.csv`, `tcp_summary.csv`, and `tcp_benchmark.png` are saved
under `network/results/highload/`. The saturation run uses a busy-wait pacer
to offer the configured rates; `BENCH_WAIT_MODE=sleep` selects an absolute
monotonic-clock sleep for controlled comparisons.

The one-way metric measures from the sender's enqueue timestamp to the
receiver's internal timestamp at complete-frame receipt. RTT measures from
that same sender timestamp through the echoed frame. Offered messages that
are rejected, dropped in a bounded queue, or fail to return are counted in
the end-to-end drop totals. The CSVs also separate caller rejections and
receiver echo rejections.

## Current limitations and multi-host testing

- Current latency and one-way clock measurements are from a **single WSL2
  Linux host using loopback**. They are not measurements between physical
  computers.
- Socket connect/send operations still have a 150 ms worker-side timeout.
  `send_msg()` does not perform that blocking work; a marked-down peer returns
  immediately, while worker reconnection backs off from 50 ms up to 1 s.
- `core/decision.c` still opens its own AI socket and therefore **bypasses P5**
  for AI traffic until the proposed patch in `network/patches/` is approved
  and applied. Core C-to-C messages can use P5 TCP.
- The legacy `core` run targets still execute one `smart_airport` process. In
  TCP mode it opens the node C listener and loopback connection, but node A
  must be started separately; otherwise its connection attempts are refused.
- For a two-PC test, bind each node's listener to its LAN address, set
  `NODE_A_HOST` / `NODE_C_HOST` to the other computer's reachable address,
  open the approved TCP ports, then run separate sender and receiver
  processes. Use RTT/2 only as a rough one-way estimate when clocks are not
  synchronized; use a clock synchronization method before comparing
  cross-host monotonic timestamps.
