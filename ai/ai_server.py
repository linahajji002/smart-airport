#!/usr/bin/env python3
"""Day-one TCP inference stub; replace the deterministic proxy with the trained model."""

import argparse
import json
import socketserver
import time


def infer(request):
    started = time.perf_counter()
    for field in ("delay", "connections", "time_left", "gate_distance", "security_wait"):
        float(request[field])
    risk = 0.87
    inference_ms = (time.perf_counter() - started) * 1000.0
    return {
        "id": request["id"],
        "flight": request["flight"],
        "risk": round(risk, 4),
        "inference_ms": round(inference_ms, 4),
        "ts": time.monotonic_ns() // 1000,
    }


class RequestHandler(socketserver.StreamRequestHandler):
    def handle(self):
        for line in self.rfile:
            try:
                request = json.loads(line.decode("utf-8"))
                response = infer(request)
            except (UnicodeDecodeError, json.JSONDecodeError, KeyError, TypeError, ValueError) as error:
                response = {"error": str(error)}
            self.wfile.write((json.dumps(response, separators=(",", ":")) + "\n").encode("utf-8"))
            self.wfile.flush()


class ThreadedServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=5050)
    args = parser.parse_args()
    with ThreadedServer((args.host, args.port), RequestHandler) as server:
        print(f"AI stub listening on {args.host}:{args.port}", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()