#!/usr/bin/env python3
"""P1: generate the synthetic missed-connection dataset.

Feature order (frozen by the contract):
    delay (min), connections (people), time_left (min), gate_distance (m), security_wait (min)
Label:
    missed = 1 if the connection is missed, else 0.

How the data is built
---------------------
A hidden "true risk" = sigmoid(score) is computed from a linear score of the scaled features.
The score weights are calibrated (minimum-norm correction) so that the three reference flights
of the contract give exactly: TU701 ~ 0.87, TU702 ~ 0.20, TU703 ~ 0.65.
Gaussian noise is added to the score and each row's label is then drawn as Bernoulli(true risk),
so the dataset is realistic (not perfectly separable) and a model must learn a probability.

Usage:
    python3 ai/generate_data.py                 # 5000 rows -> ai/data/connections.csv
    python3 ai/generate_data.py --rows 20000 --seed 7
"""

import argparse
import csv
import os

import numpy as np

FEATURES = ["delay", "connections", "time_left", "gate_distance", "security_wait"]
SCALE = np.array([10.0, 10.0, 10.0, 100.0, 10.0])

# Reference flights from the group message (contract v1).
ANCHORS = {
    "TU701": ([20, 35, 35, 600, 18], 0.87),
    "TU702": ([5, 20, 60, 300, 8], 0.20),
    "TU703": ([15, 25, 40, 500, 14], 0.65),
}


def _logit(p):
    p = np.asarray(p, dtype=float)
    return np.log(p / (1.0 - p))


def calibrated_weights():
    """Weights [w_delay, w_conn, w_time_left, w_gate, w_security, bias] hitting the anchors."""
    x = np.array([v[0] for v in ANCHORS.values()], dtype=float) / SCALE
    a = np.hstack([x, np.ones((len(x), 1))])
    target = _logit([v[1] for v in ANCHORS.values()])
    # Sensible starting point: more delay / connections / distance / queue = riskier,
    # more time left = safer. Then the smallest correction that makes the anchors exact.
    theta0 = np.array([0.25, 0.12, -0.12, 0.15, 0.20, -1.0])
    return theta0 + np.linalg.pinv(a) @ (target - a @ theta0)


def true_risk(x, theta=None):
    """Noise-free hidden probability for rows x (n,5) in raw units."""
    theta = calibrated_weights() if theta is None else theta
    x = np.atleast_2d(np.asarray(x, dtype=float)) / SCALE
    score = x @ theta[:-1] + theta[-1]
    return 1.0 / (1.0 + np.exp(-score))


def sample_features(rng, n):
    delay = np.clip(rng.gamma(shape=2.0, scale=7.0, size=n), 0, 90)          # skewed, mostly small
    connections = np.clip(rng.normal(25, 15, size=n), 0, 80).round()
    time_left = np.clip(rng.normal(55, 25, size=n), 5, 150)
    gate_distance = np.clip(rng.normal(450, 200, size=n), 50, 1000)
    security_wait = np.clip(rng.gamma(shape=3.0, scale=5.0, size=n), 1, 45)
    return np.column_stack([delay, connections, time_left, gate_distance, security_wait])


def generate(n=5000, seed=42, noise=0.35):
    rng = np.random.default_rng(seed)
    theta = calibrated_weights()
    x = sample_features(rng, n)
    score = (x / SCALE) @ theta[:-1] + theta[-1] + rng.normal(0, noise, size=n)
    p = 1.0 / (1.0 + np.exp(-score))
    y = (rng.random(n) < p).astype(int)
    return x, y


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rows", type=int, default=5000)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--noise", type=float, default=0.35, help="std of Gaussian noise on the logit score")
    default_out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data", "connections.csv")
    parser.add_argument("--out", default=default_out)
    args = parser.parse_args()

    x, y = generate(args.rows, args.seed, args.noise)
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(FEATURES + ["missed"])
        for row, label in zip(x, y):
            w.writerow([round(row[0], 1), int(row[1]), round(row[2], 1), round(row[3]), round(row[4], 1), int(label)])

    print(f"wrote {args.rows} rows to {args.out} (missed rate {y.mean():.1%})")
    for name, (feat, target) in ANCHORS.items():
        print(f"  {name}: hidden risk {true_risk(feat)[0]:.3f} (target {target})")


if __name__ == "__main__":
    main()
