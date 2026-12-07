#!/usr/bin/env python3
"""P1: measure inference time. Gives P6 the worst case for the T3_AI deadline (D = 200 ms).

Starts the real server on a free port, sends N requests over TCP and records
  inference_ms : model call only (reported by the server, what the contract defines)
  round_trip_ms: full TCP request/response seen by the client (what the C client waits for)
Writes results/ai_inference_time.csv.   Usage: python3 ai/bench_inference.py [N]
"""

import csv
import json
import os
import socket
import sys
import threading

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ai_server  # noqa: E402
import time  # noqa: E402

N = int(sys.argv[1]) if len(sys.argv) > 1 else 2000
ai_server.MODEL = ai_server.load_model()
ai_server.predict([[20, 35, 35, 600, 18]])
server = ai_server.ThreadedServer(("127.0.0.1", 0), ai_server.RequestHandler)
threading.Thread(target=server.serve_forever, daemon=True).start()
sock = socket.create_connection(("127.0.0.1", server.server_address[1]))
f = sock.makefile("rwb")
line = (json.dumps({"id": 1, "flight": "TU701", "delay": 20, "connections": 35, "time_left": 35,
                    "gate_distance": 600, "security_wait": 18}) + "\n").encode()
batch = (json.dumps({"id": 2, "batch": [json.loads(line)] * 3}) + "\n").encode()


def run(payload):
    inf, rtt = [], []
    for _ in range(N):
        t = time.perf_counter()
        f.write(payload)
        f.flush()
        r = json.loads(f.readline())
        rtt.append((time.perf_counter() - t) * 1000.0)
        inf.append(r["inference_ms"])
    return np.array(inf), np.array(rtt)


rows = []
for kind, payload in (("single", line), ("batch_of_3", batch)):
    inf, rtt = run(payload)
    rows.append([kind, N] + [round(float(v), 4) for v in (inf.mean(), np.percentile(inf, 99), inf.max(),
                                                           rtt.mean(), np.percentile(rtt, 99), rtt.max())])
out = os.path.join(os.path.dirname(HERE), "results", "ai_inference_time.csv")
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, "w", newline="") as fh:
    w = csv.writer(fh)
    w.writerow(["request", "n", "inference_mean_ms", "inference_p99_ms", "inference_max_ms",
                "round_trip_mean_ms", "round_trip_p99_ms", "round_trip_max_ms"])
    w.writerows(rows)
import shutil  # noqa: E402
os.makedirs(os.path.join(HERE, "reports"), exist_ok=True)
shutil.copy(out, os.path.join(HERE, "reports", "inference_time.csv"))  # results/*.csv is git-ignored; keep a tracked copy
for r in rows:
    print(r)
print(f"wrote {out}")
