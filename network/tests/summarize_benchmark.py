#!/usr/bin/env python3

import csv
import math
import re
import sys
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt


def load_measurements(path: Path, column: str):
    samples = []
    metadata = {}
    with path.open(newline="", encoding="utf-8") as source:
        rows = (line for line in source if not line.startswith("#"))
        for row in csv.DictReader(rows):
            samples.append(float(row[column]))
    with path.open(encoding="utf-8") as source:
        for line in source:
            if line.startswith("#"):
                metadata.update(
                    (key, value)
                    for key, value in re.findall(
                        r"([a-z_]+)=([-0-9.]+)", line
                    )
                )
    return samples, metadata


def percentile(values, percentile):
    ordered = sorted(values)
    if not ordered:
        return ""
    return ordered[math.floor((len(ordered) - 1) * percentile / 100)]


def stats(values):
    if not values:
        return {
            "samples": 0,
            "mean": "",
            "min": "",
            "p50": "",
            "p95": "",
            "p99": "",
            "max": "",
        }
    return {
        "samples": len(values),
        "mean": sum(values) / len(values),
        "min": min(values),
        "p50": percentile(values, 50),
        "p95": percentile(values, 95),
        "p99": percentile(values, 99),
        "max": max(values),
    }


def number(metadata, name, default=0.0):
    return float(metadata.get(name, default))


def display(value):
    return f"{value:.2f}" if value != "" else "n/a"


def main():
    output_dir = Path(sys.argv[1] if len(sys.argv) > 1 else "results")
    trials = defaultdict(list)
    for one_way_path in output_dir.glob("tcp_*_r*_one_way.csv"):
        parts = one_way_path.stem.split("_")
        rate = int(parts[1])
        trial = int(parts[2][1:])
        rtt_path = output_dir / f"tcp_{rate}_r{trial}_rtt.csv"
        one_way, receiver_metadata = load_measurements(
            one_way_path, "one_way_us"
        )
        rtt, sender_metadata = load_measurements(rtt_path, "rtt_us")
        offered = int(number(sender_metadata, "offered"))
        accepted = int(number(sender_metadata, "accepted"))
        echoes = int(number(sender_metadata, "echoes"))
        elapsed_us = number(sender_metadata, "send_elapsed_us")
        end_to_end_drops = offered - echoes
        metrics = {
            "one_way_us": one_way,
            "rtt_us": rtt,
            "throughput_msg_s": [
                accepted * 1_000_000.0 / elapsed_us if elapsed_us else 0.0
            ],
        }
        for metric, values in metrics.items():
            trials[rate].append(
                {
                    "trial": trial,
                    "metric": metric,
                    "stats": stats(values),
                    "offered": offered,
                    "accepted": accepted,
                    "echoes": echoes,
                    "drops": end_to_end_drops,
                    "send_rejected": int(number(sender_metadata, "send_rejected")),
                    "receiver_received": int(
                        number(sender_metadata, "receiver_received")
                    ),
                    "receiver_echo_rejected": int(
                        number(sender_metadata, "receiver_echo_rejected")
                    ),
                    "network_drops_sender": int(
                        number(sender_metadata, "network_drops")
                    ),
                    "network_drops_receiver": int(
                        number(receiver_metadata, "network_drops")
                    ),
                }
            )

    if not trials:
        raise ValueError(f"No repeated benchmark CSVs found in {output_dir}")
    rates = sorted(trials)
    repeat_fields = [
        "configured_load_msg_s",
        "trial",
        "metric",
        "samples",
        "mean",
        "min",
        "p50",
        "p95",
        "p99",
        "max",
        "offered",
        "accepted",
        "echoes",
        "end_to_end_drops",
        "send_rejected",
        "receiver_received",
        "receiver_echo_rejected",
        "network_drops_sender",
        "network_drops_receiver",
    ]
    repeat_rows = []
    for rate in rates:
        for row in sorted(trials[rate], key=lambda item: (item["trial"], item["metric"])):
            repeat_rows.append(
                {
                    "configured_load_msg_s": rate,
                    "trial": row["trial"],
                    "metric": row["metric"],
                    **row["stats"],
                    "offered": row["offered"],
                    "accepted": row["accepted"],
                    "echoes": row["echoes"],
                    "end_to_end_drops": row["drops"],
                    "send_rejected": row["send_rejected"],
                    "receiver_received": row["receiver_received"],
                    "receiver_echo_rejected": row["receiver_echo_rejected"],
                    "network_drops_sender": row["network_drops_sender"],
                    "network_drops_receiver": row["network_drops_receiver"],
                }
            )
    with (output_dir / "tcp_repeat_summary.csv").open(
        "w", newline="", encoding="utf-8"
    ) as destination:
        writer = csv.DictWriter(destination, fieldnames=repeat_fields)
        writer.writeheader()
        writer.writerows(repeat_rows)

    summary_fields = [
        "configured_load_msg_s",
        "metric",
        "trials",
        "samples",
        "mean",
        "min",
        "p50",
        "p95",
        "p99",
        "max",
        "repeat_mean_min",
        "repeat_mean_max",
        "repeat_mean_stddev",
        "offered_total",
        "accepted_total",
        "echoes_total",
        "end_to_end_drops_total",
        "send_rejected_total",
        "receiver_echo_rejected_total",
        "network_drops_sender_total",
        "network_drops_receiver_total",
    ]
    summary_rows = []
    chart = defaultdict(dict)
    for rate in rates:
        for metric in ("one_way_us", "rtt_us", "throughput_msg_s"):
            matching = [
                row for row in trials[rate] if row["metric"] == metric
            ]
            combined = []
            means = []
            for row in matching:
                if row["stats"]["mean"] != "":
                    means.append(float(row["stats"]["mean"]))
                if metric in ("one_way_us", "rtt_us"):
                    raw_path = output_dir / (
                        f"tcp_{rate}_r{row['trial']}_"
                        f"{'one_way' if metric == 'one_way_us' else 'rtt'}.csv"
                    )
                    column = "one_way_us" if metric == "one_way_us" else "rtt_us"
                    raw, _ = load_measurements(raw_path, column)
                    combined.extend(raw)
                else:
                    combined.extend([float(row["stats"]["mean"])])
            spread = (
                math.sqrt(
                    sum((mean - sum(means) / len(means)) ** 2 for mean in means)
                    / len(means)
                )
                if means
                else 0.0
            )
            result = stats(combined)
            selected = matching
            output = {
                "configured_load_msg_s": rate,
                "metric": metric,
                "trials": len(selected),
                **result,
                "repeat_mean_min": min(means) if means else "",
                "repeat_mean_max": max(means) if means else "",
                "repeat_mean_stddev": spread if means else "",
                "offered_total": sum(row["offered"] for row in selected),
                "accepted_total": sum(row["accepted"] for row in selected),
                "echoes_total": sum(row["echoes"] for row in selected),
                "end_to_end_drops_total": sum(row["drops"] for row in selected),
                "send_rejected_total": sum(row["send_rejected"] for row in selected),
                "receiver_echo_rejected_total": sum(
                    row["receiver_echo_rejected"] for row in selected
                ),
                "network_drops_sender_total": sum(
                    row["network_drops_sender"] for row in selected
                ),
                "network_drops_receiver_total": sum(
                    row["network_drops_receiver"] for row in selected
                ),
            }
            summary_rows.append(output)
            chart[rate][metric] = result

    with (output_dir / "tcp_summary.csv").open(
        "w", newline="", encoding="utf-8"
    ) as destination:
        writer = csv.DictWriter(destination, fieldnames=summary_fields)
        writer.writeheader()
        writer.writerows(summary_rows)

    labels = [str(rate) if rate else "unthrottled" for rate in rates]
    x_values = list(range(len(rates)))
    fig, axes = plt.subplots(1, 2, figsize=(13, 5))
    for metric, label in (("one_way_us", "One-way"), ("rtt_us", "RTT")):
        axes[0].plot(
            x_values,
            [
                chart[rate][metric]["p50"]
                if chart[rate][metric]["p50"] != ""
                else math.nan
                for rate in rates
            ],
            marker="o",
            label=f"{label} p50",
        )
        axes[0].plot(
            x_values,
            [
                chart[rate][metric]["p95"]
                if chart[rate][metric]["p95"] != ""
                else math.nan
                for rate in rates
            ],
            marker="x",
            linestyle="--",
            label=f"{label} p95",
        )
    axes[0].set_xticks(x_values, labels)
    axes[0].set_xlabel("Configured offered load (msg/s)")
    axes[0].set_ylabel("Latency (us)")
    axes[0].set_title("TCP latency")
    axes[0].grid(True, alpha=0.3)
    axes[0].legend(fontsize="small")

    throughput = [
        chart[rate]["throughput_msg_s"]["mean"]
        if chart[rate]["throughput_msg_s"]["mean"] != ""
        else 0
        for rate in rates
    ]
    axes[1].bar(x_values, throughput, color="#4472c4")
    axes[1].set_xticks(x_values, labels)
    axes[1].set_xlabel("Configured offered load (msg/s)")
    axes[1].set_ylabel("Accepted messages per second")
    axes[1].set_title("Achieved sender throughput")
    axes[1].grid(True, axis="y", alpha=0.3)

    fig.suptitle("P5 TCP saturation benchmark (3 separate-process trials)")
    fig.tight_layout()
    fig.savefig(output_dir / "tcp_benchmark.png", dpi=160)
    plt.close(fig)

    print(f"summary_csv: {output_dir / 'tcp_summary.csv'}")
    print(f"repeat_summary_csv: {output_dir / 'tcp_repeat_summary.csv'}")
    print(f"plot_png: {output_dir / 'tcp_benchmark.png'}")
    for row in summary_rows:
        if row["metric"] == "one_way_us":
            print(
                f"load={row['configured_load_msg_s'] or 'unthrottled'} "
                f"trials={row['trials']} samples={row['samples']} "
                f"one_way_mean={display(row['mean'])} min={display(row['min'])} "
                f"p50={display(row['p50'])} p95={display(row['p95'])} "
                f"p99={display(row['p99'])} max={display(row['max'])} "
                f"mean_stddev={row['repeat_mean_stddev']:.2f} "
                f"drops={row['end_to_end_drops_total']}"
            )
        elif row["metric"] == "rtt_us":
            print(
                f"load={row['configured_load_msg_s'] or 'unthrottled'} "
                f"trials={row['trials']} samples={row['samples']} "
                f"rtt_mean={display(row['mean'])} min={display(row['min'])} "
                f"p50={display(row['p50'])} p95={display(row['p95'])} "
                f"p99={display(row['p99'])} max={display(row['max'])} "
                f"mean_stddev={row['repeat_mean_stddev']:.2f} "
                f"drops={row['end_to_end_drops_total']}"
            )
        else:
            print(
                f"load={row['configured_load_msg_s'] or 'unthrottled'} "
                f"throughput_msg_s={row['mean']:.2f} "
                f"repeat_mean_stddev={row['repeat_mean_stddev']:.2f}"
            )


if __name__ == "__main__":
    main()
