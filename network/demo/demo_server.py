#!/usr/bin/env python3
import csv
import io
import json
import os
import re
import socket
import subprocess
import threading
import time
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

ROOT = Path(__file__).resolve().parents[2]
DEMO = ROOT / "network" / "demo"
RESULTS = ROOT / "network" / "results"
RUNS = RESULTS / "demo"
RUNS.mkdir(parents=True, exist_ok=True)
CORE_LOG = RUNS / "core.log"
AI_LOG = RUNS / "ai.log"
SCENARIO = RUNS / "professor_scenario.txt"
METRICS = RUNS / "task_metrics.csv"
TIMELINE = RUNS / "timeline.csv"
STATE_FILE = RUNS / "status.json"
BENCHMARK = RESULTS / "highload" / "tcp_summary.csv"
AI_HOST = "127.0.0.1"
AI_PORT = 5050
LOCK = threading.RLock()
processes = {}
run_history = []


def new_status():
    return {
        "running": False,
        "run_state": "idle",
        "started_at": None,
        "finished_at": None,
        "elapsed_ms": None,
        "mode": "tcp",
        "rate": "100",
        "scenario": "idle",
        "ai": "down",
        "ai_alive": False,
        "ai_port_open": False,
        "ai_response": None,
        "node_a": "down",
        "node_b": "down",
        "node_c": "down",
        "ports": {
            "a": "inside core (no separate A listener)",
            "b": str(AI_PORT),
            "c": "5070",
        },
        "event_count": 0,
        "send_failures": None,
        "p5_queued": None,
        "p5_received": None,
        "p5_drops": None,
        "p5_reconnects": None,
        "p5_one_way_max_us": None,
        "p5_one_way_mean_us": None,
        "rtt": "not measured by core",
        "risk": None,
        "risk_source": None,
        "urgent": None,
        "gate": None,
        "scheduler": None,
        "scheduler_jobs": [],
        "resources": {"g12": "not measured", "reservations": [], "buses": "not measured"},
        "end_to_end_ms": None,
        "breakdown": [],
        "timeline": [],
        "risk_by_flight": [],
        "benchmark": [],
        "history": [],
        "message": "",
        "last_error": "",
    }


status = new_status()


def save_status():
    with LOCK:
        STATE_FILE.write_text(json.dumps(status, indent=2), encoding="utf-8")


def process_alive(name):
    proc = processes.get(name)
    return proc is not None and proc.poll() is None


def port_accepts(host, port, timeout=0.15):
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def stop_process(name):
    proc = processes.pop(name, None)
    if proc is None or proc.poll() is not None:
        return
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
    # always run make: it is a no-op when up to date, and it rebuilds the core
    # after a source change (a stale binary would silently ignore new inputs)
    subprocess.run(["make", "-C", "core"], cwd=ROOT, check=True)
    if not binary.exists():
        raise RuntimeError("core build completed but smart_airport was not produced")
    return binary


def launch(name, command, env, logfile):
    with logfile.open("wb") as output:
        return subprocess.Popen(
            command, cwd=ROOT, env=env, stdout=output,
            stderr=subprocess.STDOUT, start_new_session=True)


def start_ai():
    stop_process("ai")
    if port_accepts(AI_HOST, AI_PORT):
        raise RuntimeError("port 5050 is already serving; stop the other AI process first")
    env = os.environ.copy()
    processes["ai"] = launch(
        "ai",
        ["python3", str(ROOT / "ai" / "ai_server.py"),
         "--host", AI_HOST, "--port", str(AI_PORT)],
        env, AI_LOG)
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        proc = processes["ai"]
        if proc.poll() is not None:
            raise RuntimeError("AI server exited during startup; see network/results/demo/ai.log")
        if port_accepts(AI_HOST, AI_PORT):
            return
        time.sleep(0.05)
    stop_process("ai")
    raise RuntimeError("AI server startup timed out; see network/results/demo/ai.log")


def start_scenario(config):
    with LOCK:
        if status["running"]:
            raise RuntimeError("a scenario is already running")
        rate = str(config.get("rate", "100"))
        mode = str(config.get("mode", "tcp"))
        flight = str(config.get("flight", "TU701")).strip()
        try:
            delay = int(config.get("delay", 25))
            queue = int(config.get("queue", 150))
        except (TypeError, ValueError) as error:
            raise ValueError("delay and queue must be integers") from error
        if not re.fullmatch(r"[A-Z]{2}[0-9]{3,4}", flight):
            raise ValueError("flight must look like TU701 (two letters, 3-4 digits)")
        if mode not in ("local", "tcp"):
            raise ValueError("mode must be local or tcp")
        if rate not in ("1", "2", "100"):
            raise ValueError("rate must be 1, 2, or 100")
        if not 0 <= delay <= 1440:
            raise ValueError("delay must be between 0 and 1440 minutes")
        if not 0 <= queue <= 100000:
            raise ValueError("queue must be between 0 and 100000 people")

        cleanup()
        old_history = list(run_history)
        status.clear()
        status.update(new_status())
        status["history"] = old_history
        status.update({
            "mode": mode,
            "rate": rate,
            "running": True,
            "run_state": "running",
            "started_at": time.time(),
            "scenario": f"{flight} professor scenario",
            "node_a": "up",
            "node_c": "up",
            "ports": {
                "a": "inside core (no separate A listener)",
                "b": str(AI_PORT),
                "c": "5070" if mode == "tcp" else "in-process",
            },
        })
        CORE_LOG.write_text("", encoding="utf-8")
        AI_LOG.write_text("", encoding="utf-8")
        SCENARIO.write_text(
            # queue first: the core derives the AI security_wait from the last queue
            # reading it has seen when the delay triggers the AI request
            f"0;QUEUE_SPIKE;{flight};{queue}\n"
            f"60000;DELAY;{flight};{delay}\n"
            f"120000;GATE_FAILURE;{flight};G12\n",
            encoding="utf-8")

        try:
            binary = ensure_core_built()
            start_ai()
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
                "NODE_C_HOST": AI_HOST,
                "NODE_C_PORT": "5070",
                "NODE_B_HOST": AI_HOST,
                "NODE_B_PORT": str(AI_PORT),
            })
            for path in (METRICS, TIMELINE):
                if path.exists():
                    path.unlink()
            processes["core"] = launch(
                "core", ["stdbuf", "-oL", "-eL", str(binary)], env, CORE_LOG)
        except (OSError, subprocess.SubprocessError, RuntimeError):
            stop_process("core")
            stop_process("ai")
            status["running"] = False
            status["run_state"] = "idle"
            status["started_at"] = None
            raise
        status["message"] = (
            "P2, P3, P4, P5 and P6 run inside the core process; P1 is separate. "
            "P6's direct AI socket bypasses P5 until the P6 patch is approved.")
        save_status()


def kill_ai():
    with LOCK:
        if not process_alive("ai"):
            raise RuntimeError("no AI process launched by this demo is running")
        stop_process("ai")
        status["ai"] = "down"
        status["ai_alive"] = False
        status["ai_port_open"] = False
        status["message"] = "AI down: decision without AI (P6 fallback behavior is code-dependent)."
        save_status()


def restart_ai():
    with LOCK:
        start_ai()
        status["ai"] = "up"
        status["ai_alive"] = True
        status["ai_port_open"] = True
        status["message"] = "AI process restarted and port 5050 accepts TCP connections."
        save_status()


def reset_demo():
    with LOCK:
        cleanup()
        old_history = list(run_history)
        status.clear()
        status.update(new_status())
        status["history"] = old_history
        for path in (CORE_LOG, AI_LOG, METRICS, TIMELINE, SCENARIO):
            if path.exists():
                path.unlink()
        save_status()


def read_benchmark():
    rows = []
    if not BENCHMARK.exists():
        return rows
    with BENCHMARK.open(newline="", encoding="utf-8") as file:
        for row in csv.DictReader(file):
            if row.get("metric") != "one_way_us":
                continue
            rows.append({
                "load": int(row["configured_load_msg_s"]),
                "p50": float(row["p50"]),
                "p95": float(row["p95"]),
                "p99": float(row["p99"]),
                "mean": float(row["mean"]),
                "drops": int(row["end_to_end_drops_total"]),
            })
    return rows


def parse_timeline(core_text):
    records = []
    pattern = re.compile(
        r"\[\+([0-9.]+) ms\] node=(\S+) type=(\S+) flight=(\S+) id=(-?\d+) payload=(.*)")
    for line in core_text.splitlines():
        match = pattern.search(line)
        if not match:
            continue
        payload = match.group(6)
        stage_match = re.search(r"(?:^|;)stage=([^;]+)", payload)
        stage = stage_match.group(1) if stage_match else ""
        records.append({
            "time_ms": float(match.group(1)),
            "node": match.group(2),
            "type": match.group(3),
            "flight": match.group(4),
            "id": int(match.group(5)),
            "payload": payload,
            "stage": stage,
            "kind": "sensor reading" if stage == "sensor" else (
                "forwarded event" if stage == "detected" else "event"),
            "raw": line,
        })
    for line in core_text.splitlines():
        if (line.startswith("[P5]") or line.startswith("Scheduler policy=") or
                re.match(r"(find_gate|compute_path|notify) ", line) or
                line.startswith("gate allocation:") or line.startswith("FINAL DECISION:") or
                line.startswith("end-to-end:") or line.startswith("[P2]")):
            records.append({
                "time_ms": None, "node": "CORE", "type": "LOG", "flight": "",
                "id": None, "payload": line, "stage": "", "kind": "log", "raw": line,
            })
    records.sort(key=lambda item: (
        item["time_ms"] is None,
        item["time_ms"] if item["time_ms"] is not None else 0))
    return records[-300:]


def parse_breakdown(core_text, end_to_end_ms):
    timeline_match = re.search(r"(?m)^timeline:\s*$([\s\S]*?)(?=^task summary:)", core_text)
    points = {}
    if timeline_match:
        for line in timeline_match.group(1).splitlines():
            match = re.match(r"\s*([0-9.]+) ms: (.*)", line)
            if not match:
                continue
            time_ms = float(match.group(1))
            text = match.group(2)
            if "event received" in text and "event" not in points:
                points["event"] = time_ms
            elif "AI request sent" in text:
                points["request"] = time_ms
            elif "AI result received" in text:
                points["result"] = time_ms
            elif "final decision" in text:
                points["decision"] = time_ms
    detection = re.search(r"detect_delay_us=(\d+)", core_text)
    detect_ms = int(detection.group(1)) / 1000.0 if detection else None
    result = []
    if detect_ms is not None:
        result.append({"label": "event → detection (T1/T2)", "ms": round(detect_ms, 3)})
    if "request" in points and detect_ms is not None:
        request_delay = max(0.0, points["request"] - detect_ms)
        result.append({"label": "detection → AI request", "ms": round(request_delay, 3)})
    if "request" in points and "result" in points:
        result.append({
            "label": "AI request → result",
            "ms": round(max(0.0, points["result"] - points["request"]), 3)})
    if "result" in points and "decision" in points:
        result.append({
            "label": "AI result → decision",
            "ms": round(max(0.0, points["decision"] - points["result"]), 3)})
    if end_to_end_ms is not None:
        result.append({"label": "event → decision (logged)", "ms": end_to_end_ms})
    return result


def parse_jobs(core_text):
    jobs = []
    for line in core_text.splitlines():
        match = re.match(
            r"(find_gate|compute_path|notify) C=(\d+) us T=(\d+) us D=(\d+) us "
            r"priority=(-?\d+) response_us=(\d+) missed=(yes|no)", line)
        if match:
            jobs.append({
                "name": match.group(1), "C_us": int(match.group(2)),
                "T_us": int(match.group(3)), "D_us": int(match.group(4)),
                "response_us": int(match.group(6)), "missed": match.group(7),
            })
    return jobs


def parse_resource_state(core_text):
    g12 = "unavailable (P3 startup policy)" if "value=G12" in core_text else "not measured"
    allocations = re.search(r"gate allocation: (.+)", core_text)
    reservations = []
    if allocations:
        for item in allocations.group(1).split(","):
            item = item.strip()
            match = re.match(r"(TU\d+) -> (G\d+)", item)
            if match:
                reservations.append({"flight": match.group(1), "gate": match.group(2)})
    return {"g12": g12, "reservations": reservations, "buses": "not measured in core log"}


def add_history_once():
    if status["run_state"] != "finished" or not status.get("started_at"):
        return
    run_key = status["started_at"]
    if any(item.get("started_at") == run_key for item in run_history):
        return
    run_history.insert(0, {
        "started_at": run_key,
        "mode": status["mode"],
        "rate": status["rate"],
        "risk": status["risk"],
        "gate": status["gate"],
        "end_to_end_ms": status["end_to_end_ms"],
        "drops": status["p5_drops"],
    })
    del run_history[10:]


def parse_log():
    with LOCK:
        core_alive = process_alive("core")
        ai_alive = process_alive("ai")
        ai_port_open = port_accepts(AI_HOST, AI_PORT)
        core_text = CORE_LOG.read_text(encoding="utf-8", errors="replace") if CORE_LOG.exists() else ""
        ai_text = AI_LOG.read_text(encoding="utf-8", errors="replace") if AI_LOG.exists() else ""
        had_run = status.get("started_at") is not None
        status["running"] = core_alive
        status["run_state"] = "running" if core_alive else (
            "finished" if had_run else "idle")
        status["node_a"] = "up" if core_alive else (
            "finished" if had_run else "down")
        status["node_c"] = "up" if core_alive else (
            "finished" if had_run else "down")
        status["ai_alive"] = ai_alive
        status["ai_port_open"] = ai_port_open
        if not ai_alive or not ai_port_open:
            status["ai"] = "down"
        elif core_alive and "AI_RESULT" in core_text:
            status["ai"] = "responding"
        elif had_run:
            status["ai"] = "finished"
        else:
            status["ai"] = "up"
        if had_run and not core_alive and status.get("finished_at") is None:
            status["finished_at"] = time.time()
            status["elapsed_ms"] = round(
                (status["finished_at"] - status["started_at"]) * 1000.0, 3)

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
            status["urgent"] = decision.group(4)

        ai_result = re.search(
            r"type=AI_RESULT flight=(\S+) id=\d+ payload=([^\r\n]+)", core_text)
        if ai_result:
            fields = dict(re.findall(r"([a-z_]+)=([^; ]+)", ai_result.group(2)))
            if "risk" in fields:
                response = {
                    "flight": ai_result.group(1),
                    "risk": float(fields["risk"]),
                    "source": fields.get("source", "not measured"),
                    "inference_ms": float(fields["inference_ms"])
                    if "inference_ms" in fields else None,
                }
                status["ai_response"] = response
                status["risk_by_flight"] = [response]
        scheduler = re.search(r"Scheduler policy=(\S+)", core_text)
        if scheduler:
            status["scheduler"] = scheduler.group(1)
        status["scheduler_jobs"] = parse_jobs(core_text)
        status["resources"] = parse_resource_state(core_text)
        latency = re.search(r"end-to-end: ([0-9.]+) ms \(event -> decision\)", core_text)
        if latency:
            status["end_to_end_ms"] = float(latency.group(1))

        p5 = re.search(
            r"\[P5\] metrics queued=(\d+) received=(\d+) dropped=(\d+) reconnects=(\d+) "
            r"recv_latency_sum_us=(\d+) recv_latency_max_us=(\d+)", core_text)
        if p5:
            queued, received, dropped, reconnects, latency_sum, latency_max = map(
                int, p5.groups())
            status.update({
                "p5_queued": queued,
                "p5_received": received,
                "p5_drops": dropped,
                "p5_reconnects": reconnects,
                "p5_one_way_max_us": latency_max,
                "p5_one_way_mean_us": (
                    round(latency_sum / received, 3) if received else None),
            })

        status["timeline"] = parse_timeline(core_text)
        status["breakdown"] = parse_breakdown(core_text, status["end_to_end_ms"])
        status["benchmark"] = read_benchmark()
        if status["ai"] == "down":
            status["message"] = "AI down: decision without AI (P6 fallback depends on its current implementation)."
        elif status["ai"] == "finished":
            status["message"] = "Scenario finished; AI process is still alive and port 5050 accepts connections."
        elif status["ai"] == "responding":
            status["message"] = "P1 returned an AI result during this run."
        elif not status.get("message"):
            status["message"] = "AI process and TCP port 5050 are available."
        add_history_once()
        status["history"] = list(run_history)
        save_status()
        return json.loads(json.dumps(status))


def capture_connections():
    try:
        result = subprocess.run(
            ["ss", "-tnp"], check=False, capture_output=True, text=True, timeout=2)
    except (OSError, subprocess.TimeoutExpired) as error:
        return {"available": False, "error": str(error), "output": ""}
    if result.returncode != 0:
        return {"available": False, "error": result.stderr.strip(), "output": result.stdout}
    lines = result.stdout.splitlines()
    selected = [lines[0]] if lines else []
    selected.extend(
        line for line in lines[1:]
        if any(f":{port}" in line for port in (5050, 5060, 5070)))
    return {
        "available": True,
        "error": "",
        "output": "\n".join(selected),
        "captured_at": time.time(),
        "ports": [5050, 5060, 5070],
    }


def read_raw_logs():
    rows = []
    for source, path in (("core", CORE_LOG), ("ai", AI_LOG)):
        if not path.exists():
            continue
        try:
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError as error:
            rows.append({"source": source, "line": f"log read error: {error}"})
            continue
        rows.extend({"source": source, "line": line} for line in lines[-1500:])
    return rows[-2000:]


def export_csv():
    output = io.StringIO(newline="")
    writer = csv.writer(output)
    writer.writerow(["time_ms", "node", "type", "flight", "id", "stage", "payload"])
    snapshot = parse_log()
    for entry in snapshot["timeline"]:
        if entry["type"] != "LOG":
            writer.writerow([
                entry["time_ms"], entry["node"], entry["type"], entry["flight"],
                entry["id"], entry["stage"], entry["payload"]])
    return output.getvalue()


class Handler(BaseHTTPRequestHandler):
    def send_bytes(self, code, content_type, data, filename=None):
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        if filename:
            self.send_header("Content-Disposition", f'attachment; filename="{filename}"')
        self.end_headers()
        self.wfile.write(data)

    def send_json(self, code, payload):
        self.send_bytes(
            code, "application/json; charset=utf-8",
            json.dumps(payload).encode("utf-8"))

    def do_GET(self):
        path = urlparse(self.path).path
        if path == "/api/status":
            self.send_json(200, parse_log())
        elif path == "/api/logs":
            self.send_json(200, {"lines": read_raw_logs()})
        elif path == "/api/connections":
            data = capture_connections()
            self.send_json(200 if data["available"] else 503, data)
        elif path == "/api/export":
            kind = parse_qs(urlparse(self.path).query).get("format", ["json"])[0]
            snapshot = parse_log()
            if kind == "csv":
                self.send_bytes(200, "text/csv; charset=utf-8",
                                export_csv().encode("utf-8"), "smart-airport-run.csv")
            elif kind == "json":
                self.send_bytes(200, "application/json; charset=utf-8",
                                json.dumps(snapshot, indent=2).encode("utf-8"),
                                "smart-airport-run.json")
            elif kind == "zip":
                data = io.BytesIO()
                with zipfile.ZipFile(data, "w", zipfile.ZIP_DEFLATED) as archive:
                    archive.writestr("run.json", json.dumps(snapshot, indent=2))
                    archive.writestr("timeline.csv", export_csv())
                self.send_bytes(200, "application/zip", data.getvalue(),
                                "smart-airport-run.zip")
            else:
                self.send_json(400, {"error": "format must be json, csv, or zip"})
        elif path in ("/", "/index.html"):
            try:
                data = (DEMO / "index.html").read_bytes()
            except OSError as error:
                self.send_json(500, {"error": f"dashboard unavailable: {error}"})
                return
            self.send_bytes(200, "text/html; charset=utf-8", data)
        else:
            self.send_json(404, {"error": "not found"})

    def do_POST(self):
        path = urlparse(self.path).path
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if length > 4096:
                raise ValueError("request body too large")
            body = json.loads(self.rfile.read(length).decode("utf-8") or "{}")
            if not isinstance(body, dict):
                raise ValueError("request body must be a JSON object")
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
    print("Smart Airport demo: http://localhost:8765 (WSL2; open in Windows browser)", flush=True)
    try:
        server.serve_forever()
    finally:
        cleanup()
        server.server_close()


if __name__ == "__main__":
    main()
