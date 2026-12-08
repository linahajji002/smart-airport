#!/usr/bin/env python3
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SERVER = ROOT / "network" / "demo" / "demo_server.py"
BASE = "http://127.0.0.1:8765"


def get(path):
    try:
        with urllib.request.urlopen(BASE + path, timeout=4) as response:
            return response.status, response.headers, response.read()
    except urllib.error.HTTPError as error:  # 4xx/5xx are valid, inspectable answers
        return error.code, error.headers, error.read()


def post(path, payload):
    request = urllib.request.Request(
        BASE + path, data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(request, timeout=15) as response:
            return response.status, json.loads(response.read().decode())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read().decode())


def wait_status(predicate, timeout=30):
    deadline = time.monotonic() + timeout
    latest = None
    while time.monotonic() < deadline:
        _, _, body = get("/api/status")
        latest = json.loads(body)
        if predicate(latest):
            return latest
        time.sleep(0.15)
    raise AssertionError(f"status condition timed out; last status={latest}")


def wait_server(timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            return get("/api/status")
        except (OSError, urllib.error.URLError):
            time.sleep(0.1)
    raise AssertionError("demo HTTP server did not start")


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    env = os.environ.copy()
    server = subprocess.Popen(
        [sys.executable, str(SERVER)], cwd=ROOT, env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    try:
        wait_server()
        code, headers, body = get("/")
        check(code == 200 and b"Smart Airport" in body, "dashboard HTML route")
        print("demo_http_test: PASS GET / -> 200 HTML")

        code, _, body = get("/api/status")
        initial = json.loads(body)
        check(code == 200 and initial["ai"] == "down", "initial AI-down state")
        check({"run_state", "ai_alive", "ai_port_open", "benchmark"} <= initial.keys(),
              "status JSON shape")
        print("demo_http_test: PASS GET /api/status -> 200 JSON state=idle AI=down")

        code, _, body = get("/api/logs")
        check(code == 200 and isinstance(json.loads(body)["lines"], list), "logs endpoint")
        print("demo_http_test: PASS GET /api/logs -> 200 JSON")

        code, _, body = get("/api/connections")
        check(code in (200, 503) and "output" in json.loads(body), "connections endpoint")
        print(f"demo_http_test: PASS GET /api/connections -> {code}")

        for kind, expected_type in (("json", "application/json"), ("csv", "text/csv"),
                                    ("zip", "application/zip")):
            code, headers, body = get(f"/api/export?format={kind}")
            check(code == 200 and expected_type in headers.get("Content-Type", ""),
                  f"{kind} export response")
            check(bool(body), f"{kind} export body")
            print(f"demo_http_test: PASS GET /api/export?format={kind} -> 200")

        code, value = post("/api/start", {"flight": "bad flight"})
        check(code == 400 and "flight" in value["error"], "reject malformed flight")
        print("demo_http_test: PASS POST /api/start invalid flight -> 400")

        code, value = post("/api/restart_ai", {})
        check(code == 200 and value["ok"], "start AI")
        up = wait_status(lambda item: item["ai"] == "up")
        check(up["ai_alive"] and up["ai_port_open"], "AI up requires process and port")
        print("demo_http_test: PASS AI restart -> UP (process alive, port accepts)")

        code, value = post("/api/kill_ai", {})
        check(code == 200 and value["ok"], "kill AI")
        down = wait_status(lambda item: item["ai"] == "down")
        check(not down["ai_alive"], "AI process must be down")
        print("demo_http_test: PASS AI kill -> DOWN")

        code, value = post("/api/restart_ai", {})
        check(code == 200 and value["ok"], "restart AI after kill")
        wait_status(lambda item: item["ai"] == "up")
        print("demo_http_test: PASS AI restart after kill -> UP")

        code, value = post("/api/start", {
            "flight": "TU701", "delay": 25, "queue": 150,
            "rate": "100", "mode": "tcp",
        })
        check(code == 200 and value["ok"], "start professor scenario")
        completed = wait_status(
            lambda item: item["run_state"] == "finished", timeout=35)
        check(completed["risk"] is not None, "scenario final risk")
        check(completed["gate"] is not None, "scenario final gate")
        check(completed["ai_response"] is not None, "real AI result")
        check(completed["event_count"] == 3, "three scenario input readings")
        check(completed["ai"] == "finished" and completed["ai_alive"] and
              completed["ai_port_open"], "finished scenario with live AI")
        print("demo_http_test: PASS professor scenario x100 -> FINISHED "
              f"risk={completed['risk']:.4f} gate={completed['gate']} "
              f"events={completed['event_count']} AI={completed['ai']}")

        code, value = post("/api/reset", {})
        check(code == 200 and value["ok"], "reset")
        reset = wait_status(lambda item: item["run_state"] == "idle")
        check(reset["ai"] == "down", "reset stops demo-managed AI")
        print("demo_http_test: PASS POST /api/reset -> idle, child processes stopped")
    finally:
        if server.poll() is None:
            server.terminate()
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()


if __name__ == "__main__":
    main()
