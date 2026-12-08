#!/usr/bin/env python3
import json
import os
import re
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parents[2]
DEMO = ROOT / "network" / "demo"
RESULTS = ROOT / "network" / "results" / "demo"
RESULTS.mkdir(parents=True, exist_ok=True)
CORE_LOG = RESULTS / "core.log"
AI_LOG = RESULTS / "ai.log"
SCENARIO = RESULTS / "professor_scenario.txt"
METRICS = RESULTS / "task_metrics.csv"
TIMELINE = RESULTS / "timeline.csv"
STATE_FILE = RESULTS / "status.json"
_lock = threading.RLock()
processes = {}
status = {}


def new_status():
    return {
        "running": False,
        "mode": "tcp",
        "rate": "100",
        "scenario": "professor",
        "ai": "down",
        "node_a": "down",
        "node_b": "down",
        "node_c": "down",
        "ports": {"a": "5060", "b": "5050", "c": "5070"},
        "event_count": 0,
        "send_failures": 0,
        "p5_queued": None,
        "p5_received": None,
        "p5_drops": None,
        "p5_reconnects": None,
        "p5_max_one_way_us": None,
        "rtt": "not measured by core",
        "risk": None,
        "risk_source": None,
        "gate": None,
        "scheduler": None,
        "end_to_end_ms": None,
        "timeline": [],
        "message": "",
    }


def save_status():
    with _lock:
        STATE_FILE.write_text(json.dumps(status, indent=2), encoding="utf-8")


def stop_process(name):
    proc = processes.pop(name, None)
    if proc is not None and proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=4)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


def cleanup():
    stop_process("core")
    stop_process("ai")


def ensure_core_built():
    binary = ROOT / "core" / "build" / "smart_airport"
    if binary.exists():
        return binary
    subprocess.run(["make", "-C", "core"], cwd=ROOT, check=True)
    if not binary.exists():
        raise RuntimeError("core build completed but smart_airport was not produced")
    return binary


def launch(name, command, env, logfile):
    with logfile.open("wb") as output:
        return subprocess.Popen(command, cwd=ROOT, env=env, stdout=output,
                                stderr=subprocess.STDOUT, start_new_session=True)


def start_ai():
    stop_process("ai")
    env = os.environ.copy()
    processes["ai"] = launch(
        "ai",
        ["python3", str(ROOT / "ai" / "ai_server.py"), "--host", "127.0.0.1", "--port", "5050"],
        env, AI_LOG)
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if processes["ai"].poll() is not None:
            raise RuntimeError("AI server exited during startup; see network/results/demo/ai.log")
        if AI_LOG.exists() and "AI server listening" in AI_LOG.read_text(encoding="utf-8", errors="replace"):
            return
        time.sleep(0.1)
    raise RuntimeError("AI server startup timed out; see network/results/demo/ai.log")


def start_scenario(config):
    cleanup()
    rate = str(config.get("rate", "100"))
    mode = str(config.get("mode", "tcp"))
    delay = int(config.get("delay", 25))
    queue = int(config.get("queue", 150))
    if mode not in ("local", "tcp"):
        raise ValueError("mode must be local or tcp")
    if rate not in ("1", "2", "100"):
        raise ValueError("rate must be 1, 2, or 100")
    if not 0 <= delay <= 1440:
        raise ValueError("delay must be between 0 and 1440 minutes")
    if not 0 <= queue <= 100000:
        raise ValueError("queue must be between 0 and 100000 people")

    status.clear()
    status.update(new_status())
    status.update({"mode": mode, "rate": rate, "running": True,
                   "node_a": "up", "node_c": "up", "scenario": "TU701 professor scenario"})
    status["ports"] = {
        "a": "inside core (no separate A listener)",
        "b": "5050",
        "c": "5070" if mode == "tcp" else "in-process",
    }
    CORE_LOG.write_text("", encoding="utf-8")
    AI_LOG.write_text("", encoding="utf-8")
    SCENARIO.write_text(
        f"0;DELAY;TU701;{delay}\n"
        "60000;GATE_FAILURE;TU701;G12\n"
        f"120000;QUEUE_SPIKE;TU701;{queue}\n",
        encoding="utf-8")

    binary = ensure_core_built()
    start_ai()
    status["ai"] = "up"

    env = os.environ.copy()
    env.update({
        "NET_MODE": mode,
        "NET_NODE": "2",
        "RATE_MULTIPLIER": rate,
        "DELAY_THRESHOLD_MIN": "10",
        "QUEUE_THRESHOLD": "100",
        "RT_SCENARIO_FILE": str(SCENARIO),
        "RT_METRICS_FILE": str(METRICS),
        "RT_TIMELINE_FILE": str(TIMELINE),
        "NODE_C_HOST": "127.0.0.1",
        "NODE_C_PORT": "5070",
        "NODE_B_HOST": "127.0.0.1",
        "NODE_B_PORT": "5050",
    })
    for path in (METRICS, TIMELINE):
        path.unlink(missing_ok=True)
    processes["core"] = launch(
        "core", ["stdbuf", "-oL", "-eL", str(binary)], env, CORE_LOG)
    status["message"] = (
        "Full core run: P2, P3, P4, P5 and P6 execute in the core process; "
        "P1 runs separately. P6's AI socket still bypasses P5 pending patch approval."
    )
    save_status()


def kill_ai():
    stop_process("ai")
    status["ai"] = "down"
    status["message"] = "AI down: decision without AI (P6 uses its configured fallback if request fails)."
    save_status()


def restart_ai():
    start_ai()
    status["ai"] = "up"
    status["message"] = "AI restarted. Future requests can reach P1; a request already failed is not replayed."
    save_status()


def reset_demo():
    cleanup()
    status.clear()
    status.update(new_status())
    for path in (CORE_LOG, AI_LOG, METRICS, TIMELINE, SCENARIO):
        path.unlink(missing_ok=True)
    save_status()


def parse_log():
    with _lock:
        core_alive = processes.get("core") is not None and processes["core"].poll() is None
        ai_alive = processes.get("ai") is not None and processes["ai"].poll() is None
        status["running"] = core_alive
        status["node_a"] = "up" if core_alive else "down"
        status["node_c"] = "up" if core_alive else "down"
        status["ai"] = "up" if ai_alive else "down"

        core_text = CORE_LOG.read_text(encoding="utf-8", errors="replace") if CORE_LOG.exists() else ""
        ai_text = AI_LOG.read_text(encoding="utf-8", errors="replace") if AI_LOG.exists() else ""

        replay = re.search(r"\[P2\] replay done:.*?events=(\d+)", core_text)
        if replay:
            status["event_count"] = int(replay.group(1))
        failures = re.search(r"\[P2\] direct events=\d+ send_failures=(\d+)", core_text)
        if failures:
            status["send_failures"] = int(failures.group(1))

        decision = re.search(
            r"FINAL DECISION: flight=(\S+) risk=([0-9.]+) gate=(\S+) urgent=(\S+) source=(\S+)",
            core_text)
        if decision:
            status["risk"] = float(decision.group(2))
            status["gate"] = decision.group(3)
            status["risk_source"] = decision.group(5)

        scheduler = re.search(r"Scheduler policy=(\S+)", core_text)
        if scheduler:
            status["scheduler"] = scheduler.group(1)
        latency = re.search(r"end-to-end: ([0-9.]+) ms \(event -> decision\)", core_text)
        if latency:
            status["end_to_end_ms"] = float(latency.group(1))

        p5 = re.search(
            r"\[P5\] metrics queued=(\d+) received=(\d+) dropped=(\d+) reconnects=(\d+) "
            r"recv_latency_sum_us=(\d+) recv_latency_max_us=(\d+)", core_text)
        if p5:
            status["p5_queued"] = int(p5.group(1))
            status["p5_received"] = int(p5.group(2))
            status["p5_drops"] = int(p5.group(3))
            status["p5_reconnects"] = int(p5.group(4))
            status["p5_max_one_way_us"] = int(p5.group(6))

        timeline = []
        for line in core_text.splitlines():
            if (re.search(r"node=(FLIGHTS_A|DECISION_C) type=", line) or
                    "FINAL DECISION:" in line or "gate allocation:" in line or
                    "Scheduler policy=" in line or "[P5]" in line or
                    "[P2] replay done:" in line or "end-to-end:" in line or
                    line.startswith(("T1_", "T2_", "T3_", "T4_", "critical_alert",
                                     "historical_AI", "find_gate", "compute_path", "notify"))):
                timeline.append(line)
        for line in ai_text.splitlines():
            if "AI server listening" in line:
                timeline.append(line)
        status["timeline"] = timeline[-160:]
        if not ai_alive and core_alive:
            status["message"] = "AI down: decision without AI"
        save_status()
        return dict(status)


class Handler(BaseHTTPRequestHandler):
    def send_json(self, code, payload):
        data = json.dumps(payload).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        path = urlparse(self.path).path
        if path == "/api/status":
            self.send_json(200, parse_log())
        elif path in ("/", "/index.html"):
            data = (DEMO / "index.html").read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        else:
            self.send_json(404, {"error": "not found"})

    def do_POST(self):
        path = urlparse(self.path).path
        try:
            length = int(self.headers.get("Content-Length", "0"))
            body = json.loads(self.rfile.read(length).decode("utf-8") or "{}")
            if path == "/api/start":
                start_scenario(body)
            elif path == "/api/kill_ai":
                kill_ai()
            elif path == "/api/restart_ai":
                restart_ai()
            elif path == "/api/reset":
                reset_demo()
            else:
                self.send_json(404, {"error": "not found"})
                return
            self.send_json(200, {"ok": True})
        except (ValueError, json.JSONDecodeError, subprocess.SubprocessError, RuntimeError) as error:
            self.send_json(400, {"error": str(error)})

    def log_message(self, fmt, *args):
        return


def main():
    status.update(new_status())
    save_status()
    server = ThreadingHTTPServer(("0.0.0.0", 8765), Handler)
    print("Smart Airport full-project demo: http://127.0.0.1:8765", flush=True)
    try:
        server.serve_forever()
    finally:
        cleanup()
        server.server_close()


if __name__ == "__main__":
    main()
