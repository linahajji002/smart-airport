#!/usr/bin/env python3
"""P1: TCP inference server for the missed-connection risk model.

Protocol (contract v1, unchanged): TCP, one JSON object per line, default port 5050.

Single request  {"id":42,"flight":"TU701","delay":20,"connections":35,"time_left":35,
                 "gate_distance":600,"security_wait":18}
Single response {"id":42,"flight":"TU701","risk":0.875,"inference_ms":0.2,"ts":123456789}

Batch request (proposal for P4's AI priority, backward compatible):
                {"id":43,"batch":[{"flight":"TU701","delay":20,...},{"flight":"TU703",...}]}
Batch response  {"id":43,"results":[{"flight":"TU701","risk":0.875},{"flight":"TU703","risk":0.653}],
                 "inference_ms":0.2,"ts":123456789}

Errors          {"id":42,"error":"missing field: delay"}   (the connection stays open)

The model is loaded ONCE at startup (model.json fast path, else model.joblib). inference_ms covers the model call only (perf_counter).
"""

import argparse
import json
import math
import os
import socketserver
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

FIELDS = ("delay", "connections", "time_left", "gate_distance", "security_wait")  # contract order
MODEL_PATH = os.environ.get("AI_MODEL", os.path.join(HERE, "model", "model.joblib"))
JSON_PATH = os.path.join(HERE, "model", "model.json")
MAX_BATCH = 64

MODEL = None


class NumpyLogistic:
    """The trained logistic regression exported as plain numbers (ai/model/model.json).

    Same maths as the scikit-learn pipeline (StandardScaler + LogisticRegression) but it only needs
    numpy, so the server starts in ~0.1 s instead of ~1 s. A fast start matters: the first AI request of
    the scenario arrives right after startup and T3_AI has a 200 ms deadline.
    """

    def __init__(self, path):
        with open(path) as f:
            spec = json.load(f)
        self.mean = np.array(spec["mean"], dtype=float)
        self.scale = np.array(spec["scale"], dtype=float)
        self.coef = np.array(spec["coef"], dtype=float)
        self.intercept = float(spec["intercept"])

    def predict_proba(self, x):
        p = 1.0 / (1.0 + np.exp(-(((x - self.mean) / self.scale) @ self.coef + self.intercept)))
        return np.column_stack([1.0 - p, p])


def load_model():
    """Fast path: model.json (numpy only). Otherwise model.joblib; if that cannot be loaded
    (e.g. other scikit-learn version), retrain once."""
    if "AI_MODEL" not in os.environ and os.path.exists(JSON_PATH):
        return NumpyLogistic(JSON_PATH)
    import joblib
    try:
        return joblib.load(MODEL_PATH)
    except Exception as error:  # noqa: BLE001 - any load problem triggers the fallback
        print(f"warning: cannot load {MODEL_PATH} ({error}); retraining", file=sys.stderr, flush=True)
        import train
        train.main()
        return joblib.load(MODEL_PATH)


def features(item):
    row = []
    for name in FIELDS:
        if name not in item:
            raise ValueError(f"missing field: {name}")
        value = float(item[name])
        if not math.isfinite(value) or value < 0:
            raise ValueError(f"invalid value for {name}: {item[name]!r}")
        row.append(value)
    return row


def predict(rows):
    """Return (risks, inference_ms) for a list of feature rows. Times the model call only."""
    x = np.array(rows, dtype=float)
    started = time.perf_counter()
    proba = MODEL.predict_proba(x)[:, 1]
    elapsed_ms = (time.perf_counter() - started) * 1000.0
    return [min(1.0, max(0.0, float(p))) for p in proba], elapsed_ms


def infer(request):
    ts = time.monotonic_ns() // 1000
    if "batch" in request:
        items = request["batch"]
        if not isinstance(items, list) or not items or len(items) > MAX_BATCH:
            raise ValueError(f"batch must be a list of 1..{MAX_BATCH} flights")
        rows = [features(item) for item in items]
        risks, ms = predict(rows)
        return {"id": request["id"],
                "results": [{"flight": str(item["flight"]), "risk": round(r, 4)} for item, r in zip(items, risks)],
                "inference_ms": round(ms, 4), "ts": ts}
    risks, ms = predict([features(request)])
    return {"id": request["id"], "flight": request["flight"], "risk": round(risks[0], 4),
            "inference_ms": round(ms, 4), "ts": ts}


class RequestHandler(socketserver.StreamRequestHandler):
    def handle(self):
        for line in self.rfile:
            if not line.strip():
                continue
            request_id = None
            try:
                request = json.loads(line.decode("utf-8"))
                if not isinstance(request, dict):
                    raise ValueError("request must be a JSON object")
                request_id = request.get("id")
                for key in ("id", "flight") if "batch" not in request else ("id",):
                    if key not in request:
                        raise ValueError(f"missing field: {key}")
                response = infer(request)
            except (UnicodeDecodeError, json.JSONDecodeError, KeyError, TypeError, ValueError) as error:
                response = {"id": request_id, "error": str(error)}
            self.wfile.write((json.dumps(response, separators=(",", ":")) + "\n").encode("utf-8"))
            self.wfile.flush()


class ThreadedServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    global MODEL
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=5050)
    args = parser.parse_args()
    MODEL = load_model()
    predict([[20, 35, 35, 600, 18]])  # warm-up so the first real request is not slower
    with ThreadedServer((args.host, args.port), RequestHandler) as server:
        print(f"AI server listening on {args.host}:{args.port} (model loaded once)", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()
