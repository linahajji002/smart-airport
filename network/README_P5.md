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
writes loop until complete and use 150 ms socket send/receive timeouts.

## Queue and shutdown behavior

`recv_msg(node, msg)` blocks on the node's inbound condition variable.
The default capacity is 1024. Queue overflow increments `drop_count`, logs
the drop, and returns `-EAGAIN` from `send_msg()`. `net_shutdown()` asks
listeners and reconnection work to stop and broadcasts `-ESHUTDOWN` to blocked
`recv_msg()` callers.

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
