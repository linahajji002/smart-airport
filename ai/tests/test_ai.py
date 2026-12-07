#!/usr/bin/env python3
"""P1 tests. Run from the repo root:  python3 -m unittest discover -s ai/tests -v"""

import json
import os
import socket
import sys
import threading
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

import ai_server  # noqa: E402
import generate_data as gd  # noqa: E402

ANCHORS = {"TU701": ([20, 35, 35, 600, 18], 0.87), "TU702": ([5, 20, 60, 300, 8], 0.20),
           "TU703": ([15, 25, 40, 500, 14], 0.65)}
NAMES = ("delay", "connections", "time_left", "gate_distance", "security_wait")


def req(i, flight, feat):
    return {"id": i, "flight": flight, **dict(zip(NAMES, feat))}


class ServerCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        ai_server.MODEL = ai_server.load_model()
        cls.server = ai_server.ThreadedServer(("127.0.0.1", 0), ai_server.RequestHandler)
        cls.port = cls.server.server_address[1]
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.sock = socket.create_connection(("127.0.0.1", cls.port), timeout=5)
        cls.file = cls.sock.makefile("rwb")

    @classmethod
    def tearDownClass(cls):
        cls.file.close()
        cls.sock.close()
        cls.server.shutdown()
        cls.server.server_close()

    def call(self, obj=None, raw=None):
        self.file.write(raw if raw is not None else (json.dumps(obj) + "\n").encode())
        self.file.flush()
        return json.loads(self.file.readline())

    def test_anchor_flights_match_contract(self):
        for i, (flight, (feat, target)) in enumerate(ANCHORS.items()):
            r = self.call(req(i, flight, feat))
            self.assertEqual(r["id"], i)
            self.assertEqual(r["flight"], flight)
            self.assertAlmostEqual(r["risk"], target, delta=0.05, msg=flight)

    def test_response_fields_and_types(self):
        r = self.call(req(7, "TU701", ANCHORS["TU701"][0]))
        self.assertEqual(set(r), {"id", "flight", "risk", "inference_ms", "ts"})
        self.assertTrue(0.0 <= r["risk"] <= 1.0)
        self.assertGreaterEqual(r["inference_ms"], 0)
        self.assertIsInstance(r["ts"], int)

    def test_priority_order_matches_example(self):
        risks = {f: self.call(req(1, f, feat))["risk"] for f, (feat, _) in ANCHORS.items()}
        self.assertGreater(risks["TU701"], 0.8)           # urgent
        self.assertGreater(risks["TU701"], risks["TU703"])
        self.assertGreater(risks["TU703"], risks["TU702"])

    def test_risk_in_range_on_extremes(self):
        for feat in ([0, 0, 150, 50, 1], [90, 80, 5, 1000, 45], [0, 0, 0, 0, 0]):
            r = self.call(req(1, "X", feat))
            self.assertTrue(0.0 <= r["risk"] <= 1.0, feat)

    def test_risk_grows_with_delay(self):
        base = [0, 25, 40, 500, 14]
        last = -1
        for d in (0, 10, 20, 40, 80):
            base[0] = d
            risk = self.call(req(1, "X", base))["risk"]
            self.assertGreaterEqual(risk, last)
            last = risk

    def test_errors_do_not_kill_the_connection(self):
        self.assertIn("error", self.call(raw=b"not json\n"))
        self.assertIn("missing field: delay", self.call({"id": 1, "flight": "X"})["error"])
        bad = req(2, "X", [-5, 1, 1, 1, 1])
        self.assertIn("invalid value", self.call(bad)["error"])
        self.assertIn("error", self.call(raw=b"[1,2,3]\n"))
        ok = self.call(req(3, "TU701", ANCHORS["TU701"][0]))      # still alive
        self.assertNotIn("error", ok)

    def test_batch_matches_single_calls_and_keeps_order(self):
        batch = {"id": 9, "batch": [req(0, f, feat) for f, (feat, _) in ANCHORS.items()]}
        r = self.call(batch)
        self.assertEqual(r["id"], 9)
        self.assertEqual([x["flight"] for x in r["results"]], list(ANCHORS))
        for x, (f, (feat, _)) in zip(r["results"], ANCHORS.items()):
            self.assertAlmostEqual(x["risk"], self.call(req(1, f, feat))["risk"], places=3)
        self.assertIn("error", self.call({"id": 10, "batch": []}))

    def test_worst_case_inference_far_below_ai_deadline(self):
        worst = max(self.call(req(i, "TU701", ANCHORS["TU701"][0]))["inference_ms"] for i in range(300))
        self.assertLess(worst, 50.0)   # T3_AI deadline is 200 ms; model call must be a small part of it


class ModelFilesCase(unittest.TestCase):
    def test_json_and_joblib_models_agree(self):
        import joblib
        import numpy as np
        fast = ai_server.NumpyLogistic(ai_server.JSON_PATH)
        full = joblib.load(ai_server.MODEL_PATH)
        x = np.array([f for f, _ in ANCHORS.values()] + [[0, 0, 150, 50, 1], [90, 80, 5, 1000, 45]], float)
        np.testing.assert_allclose(fast.predict_proba(x), full.predict_proba(x), atol=1e-9)


class GeneratorCase(unittest.TestCase):
    def test_hidden_risk_hits_anchors(self):
        for feat, target in ANCHORS.values():
            self.assertAlmostEqual(float(gd.true_risk(feat)[0]), target, places=3)

    def test_generation_is_reproducible_and_valid(self):
        x1, y1 = gd.generate(500, seed=3)
        x2, y2 = gd.generate(500, seed=3)
        self.assertTrue((x1 == x2).all() and (y1 == y2).all())
        self.assertEqual(x1.shape, (500, 5))
        self.assertTrue(set(y1.tolist()) <= {0, 1})
        self.assertTrue((x1 >= 0).all())


if __name__ == "__main__":
    unittest.main()
