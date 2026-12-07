
#!/usr/bin/env python3
"""P1: train and evaluate the missed-connection risk model.

Pipeline:
1. Load the generated connection data.
2. Split into 80% development data and 20% final test data.
3. Compare 3 models using 5-fold stratified cross-validation.
4. Select the model with the lowest mean cross-validation Brier score.
5. Fit the selected model on all development data.
6. Evaluate once on the untouched final test data.
7. Save the model and measurements.

Usage: python ai/train.py
"""

import csv
import json
import os
import sys
import time

import joblib
import numpy as np
from sklearn.ensemble import GradientBoostingClassifier, RandomForestClassifier
from sklearn.linear_model import LogisticRegression
from sklearn.metrics import (
    accuracy_score,
    brier_score_loss,
    confusion_matrix,
    f1_score,
    make_scorer,
    precision_score,
    recall_score,
    roc_auc_score,
)
from sklearn.model_selection import (
    StratifiedKFold,
    cross_validate,
    train_test_split,
)
from sklearn.pipeline import make_pipeline
from sklearn.preprocessing import StandardScaler

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import generate_data as gd  # noqa: E402

DATA = os.path.join(HERE, "data", "connections.csv")
MODEL = os.path.join(HERE, "model", "model.joblib")
REPORTS = os.path.join(HERE, "reports")
RESULTS = os.path.join(ROOT, "results")

SEED = 42
TEST_SIZE = 0.20
N_FOLDS = 5


def load_data():
    if not os.path.exists(DATA):
        x, y = gd.generate()
        return x, y

    rows = np.genfromtxt(DATA, delimiter=",", skip_header=1)
    return rows[:, :5], rows[:, 5].astype(int)


def candidates():
    return {
        "logistic_regression": make_pipeline(
            StandardScaler(),
            LogisticRegression(max_iter=1000),
        ),
        "random_forest": RandomForestClassifier(
            n_estimators=100,
            min_samples_leaf=10,
            random_state=SEED,
            n_jobs=1,
        ),
        "gradient_boosting": GradientBoostingClassifier(
            n_estimators=100,
            max_depth=3,
            random_state=SEED,
        ),
    }


def latency_ms(model, runs=1000):
    """Measure single-row predict_proba latency."""
    row = np.array([gd.ANCHORS["TU701"][0]], dtype=float)
    model.predict_proba(row)  # warm-up

    samples = []
    for _ in range(runs):
        start = time.perf_counter()
        model.predict_proba(row)
        samples.append((time.perf_counter() - start) * 1000.0)

    samples = np.array(samples)
    return {
        "mean": float(samples.mean()),
        "p99": float(np.percentile(samples, 99)),
        "max": float(samples.max()),
    }


def export_json(model):
    """Export logistic regression parameters for the fast NumPy server."""
    path = os.path.join(os.path.dirname(MODEL), "model.json")

    try:
        scaler, clf = model.steps[0][1], model.steps[1][1]
        spec = {
            "mean": scaler.mean_.tolist(),
            "scale": scaler.scale_.tolist(),
            "coef": clf.coef_[0].tolist(),
            "intercept": float(clf.intercept_[0]),
        }
    except (AttributeError, IndexError):
        if os.path.exists(path):
            os.remove(path)
        return

    with open(path, "w") as f:
        json.dump(spec, f, indent=2)


def main():
    x, y = load_data()

    # Keep the final test set untouched during cross-validation/model selection.
    x_dev, x_test, y_dev, y_test = train_test_split(
        x,
        y,
        test_size=TEST_SIZE,
        random_state=SEED,
        stratify=y,
    )

    print(
        f"Development: {len(x_dev)} rows / "
        f"Final test: {len(x_test)} rows / "
        f"Missed rate: {y.mean():.1%}"
    )

    # Each row is used for validation once across the 5 folds.
    cv = StratifiedKFold(
        n_splits=N_FOLDS,
        shuffle=True,
        random_state=SEED,
    )

    scoring = {
        "brier": "neg_brier_score",
        "accuracy": "accuracy",
        "precision": make_scorer(precision_score, zero_division=0),
        "recall": make_scorer(recall_score, zero_division=0),
        "f1": "f1",
        "roc_auc": "roc_auc",
    }

    report = {}
    fitted = {}

    print(f"\nRunning {N_FOLDS}-fold cross-validation...\n")

    for name, model in candidates().items():

        # Cross-validation clones and fits the model separately in each fold.
        cv_results = cross_validate(
            model,
            x_dev,
            y_dev,
            cv=cv,
            scoring=scoring,
            n_jobs=1,
            return_train_score=False,
        )

        cv_metrics = {}
        for metric in scoring:
            values = cv_results[f"test_{metric}"]

            # sklearn returns negative Brier scores because it maximizes scores.
            if metric == "brier":
                values = -values

            cv_metrics[metric] = {
                "mean": float(np.mean(values)),
                "std": float(np.std(values)),
            }

        # Fit a fresh model on all development data after CV.
        model.fit(x_dev, y_dev)

        # Final evaluation happens only on the untouched test set.
        probabilities = model.predict_proba(x_test)[:, 1]
        predictions = (probabilities >= 0.5).astype(int)

        anchors = {
            flight: round(
                float(
                    model.predict_proba(
                        np.array([features], dtype=float)
                    )[0, 1]
                ),
                3,
            )
            for flight, (features, _) in gd.ANCHORS.items()
        }

        report[name] = {
            "cv": cv_metrics,
            "cv_brier_mean": cv_metrics["brier"]["mean"],
            "accuracy": float(accuracy_score(y_test, predictions)),
            "precision": float(
                precision_score(y_test, predictions, zero_division=0)
            ),
            "recall": float(
                recall_score(y_test, predictions, zero_division=0)
            ),
            "f1": float(f1_score(y_test, predictions, zero_division=0)),
            "roc_auc": float(roc_auc_score(y_test, probabilities)),
            "brier": float(brier_score_loss(y_test, probabilities)),
            "confusion_matrix": confusion_matrix(
                y_test, predictions
            ).tolist(),
            "latency_ms": latency_ms(model),
            "anchors": anchors,
        }

        fitted[name] = model
        r = report[name]

        print(
            f"{name:20s} "
            f"CV_Brier={r['cv']['brier']['mean']:.4f}"
            f" (+/- {r['cv']['brier']['std']:.4f}) | "
            f"Test_Brier={r['brier']:.4f} | "
            f"Test_F1={r['f1']:.3f} | "
            f"Test_AUC={r['roc_auc']:.3f} | "
            f"Latency={r['latency_ms']['mean']:.3f}ms"
        )

    # Choose the model using CV results, not final test results.
    best = min(
        report,
        key=lambda name: report[name]["cv_brier_mean"],
    )

    print(
        f"\nSelected: {best} "
        f"(lowest mean {N_FOLDS}-fold CV Brier score)"
    )

    os.makedirs(os.path.dirname(MODEL), exist_ok=True)
    os.makedirs(REPORTS, exist_ok=True)
    os.makedirs(RESULTS, exist_ok=True)

    joblib.dump(fitted[best], MODEL)
    export_json(fitted[best])

    with open(os.path.join(REPORTS, "metrics.json"), "w") as f:
        json.dump(
            {
                "selected": best,
                "selection_method": f"{N_FOLDS}-fold stratified CV Brier score",
                "target_anchors": {
                    key: value[1] for key, value in gd.ANCHORS.items()
                },
                "models": report,
            },
            f,
            indent=2,
        )

    with open(
        os.path.join(RESULTS, "ai_model_metrics.csv"),
        "w",
        newline="",
    ) as f:
        writer = csv.writer(f)
        writer.writerow([
            "model",
            "selected",
            "cv_brier_mean",
            "cv_brier_std",
            "accuracy",
            "precision",
            "recall",
            "f1",
            "roc_auc",
            "brier",
            "latency_mean_ms",
            "latency_p99_ms",
            "latency_max_ms",
            "TU701",
            "TU702",
            "TU703",
        ])

        for name, r in report.items():
            writer.writerow(
                [
                    name,
                    int(name == best),
                    round(r["cv"]["brier"]["mean"], 4),
                    round(r["cv"]["brier"]["std"], 4),
                ]
                + [
                    round(r[key], 4)
                    for key in (
                        "accuracy",
                        "precision",
                        "recall",
                        "f1",
                        "roc_auc",
                        "brier",
                    )
                ]
                + [
                    round(r["latency_ms"][key], 4)
                    for key in ("mean", "p99", "max")
                ]
                + [
                    r["anchors"][key]
                    for key in ("TU701", "TU702", "TU703")
                ]
            )

    # Create the confusion matrix plot for the selected model.
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt

        cm = np.array(report[best]["confusion_matrix"])

        fig, ax = plt.subplots(figsize=(3.6, 3.2))
        ax.imshow(cm, cmap="Blues")

        for i in range(2):
            for j in range(2):
                ax.text(j, i, cm[i, j], ha="center", va="center")

        ax.set_xticks([0, 1], ["kept", "missed"])
        ax.set_yticks([0, 1], ["kept", "missed"])
        ax.set_xlabel("predicted")
        ax.set_ylabel("actual")
        ax.set_title(f"{best} - final test set")

        fig.tight_layout()
        fig.savefig(
            os.path.join(REPORTS, "confusion_matrix.png"),
            dpi=150,
        )
        plt.close(fig)

    except ImportError:
        print("matplotlib not installed; skipping confusion matrix plot.")

    print(f"\nSaved model: {MODEL}")
    print(f"Saved reports: {REPORTS}")
    print(f"Saved CSV: {os.path.join(RESULTS, 'ai_model_metrics.csv')}")


if __name__ == "__main__":
    main()
