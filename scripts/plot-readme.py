#!/usr/bin/env python3
"""Regenerate README comparison charts from checked-in historical CSV data."""

import argparse
import csv
import os
import statistics
from pathlib import Path

os.environ.setdefault("MPLCONFIGDIR", "/tmp/hypermalloc-matplotlib")
import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = Path(__file__).resolve().parent.parent
RESULTS = ROOT / "benchmarks" / "results"
COLORS = {
    "glibc": "#455a64",
    "libc": "#455a64",
    "jemalloc": "#00897b",
    "baseline": "#b15d35",
    "hm": "#355c9a",
    "candidate": "#355c9a",
    "final": "#355c9a",
}


def read_rows(name):
    with (RESULTS / name).open(newline="") as stream:
        return list(csv.DictReader(stream))


def median(rows, **where):
    values = [float(row["seconds"]) for row in rows
              if all(row[key] == str(value) for key, value in where.items())]
    if not values:
        raise ValueError(f"no observations for {where}")
    return statistics.median(values)


def save(fig, path):
    fig.savefig(path, format="svg", metadata={"Date": None})
    plt.close(fig)


def direct_resize(output):
    rows = read_rows("research_final_direct_resize.csv")
    labels = ["glibc", "jemalloc", "HM before", "HM after"]
    keys = ["glibc", "jemalloc", "baseline", "candidate"]
    values = [median(rows, allocator=key) for key in keys]
    fig, ax = plt.subplots(figsize=(7.2, 3.8), layout="constrained")
    bars = ax.bar(labels, values, color=[COLORS[key] for key in keys])
    ax.set_yscale("log")
    ax.set_ylabel("Median workload time (seconds, log scale)")
    ax.set_title("Historical direct-map resize: 2,000 shrink cycles")
    ax.bar_label(bars, labels=[f"{value:.4f}s" for value in values],
                 padding=3, fontsize=9)
    ax.set_ylim(0.0008, 1.0)
    ax.grid(axis="y", alpha=0.2)
    ax.set_axisbelow(True)
    save(fig, output / "readme-direct-resize.svg")


def thread_comparison(output):
    rows = read_rows("lookup_comparison.csv")
    cases = [("small", "50k operations/thread"),
             ("mixed", "30k operations/thread"),
             ("handoff", "32,768 operations/thread")]
    names = [("libc", "glibc"), ("jemalloc", "jemalloc"),
             ("hm", "HyperMalloc")]
    fig, axes = plt.subplots(1, 3, figsize=(12, 4.1), sharey=True,
                             layout="constrained")
    for ax, (workload, note) in zip(axes, cases):
        positions = [0, 1]
        thread_counts = [1, 8]
        for index, (key, label) in enumerate(names):
            values = [median(rows, workload=workload, threads=threads,
                             allocator=key) for threads in thread_counts]
            ax.bar([position + (index - 1) * 0.24 for position in positions],
                   values, width=0.23, label=label, color=COLORS.get(key, "#355c9a"))
        ax.set_xticks(positions, ["1 thread", "8 threads"])
        ax.set_title(f"{workload.capitalize()}\n{note}", fontsize=10)
        ax.grid(axis="y", alpha=0.2)
        ax.set_axisbelow(True)
        ax.set_yscale("log")
    axes[0].set_ylabel("Median workload time (seconds, log scale)")
    fig.suptitle("Historical matched allocator comparison", fontsize=12)
    axes[0].legend(loc="upper left", fontsize=8)
    save(fig, output / "readme-threads.svg")


def workload_matrix(output):
    rows = read_rows("research_workloads.csv")
    cases = ["small", "medium", "large", "zero", "threshold",
             "batch", "holes", "aligned", "records"]
    names = [("jemalloc", "jemalloc"), ("baseline", "HM before"),
             ("final", "HM after")]
    fig, ax = plt.subplots(figsize=(9, 5.4), layout="constrained")
    for index, (key, label) in enumerate(names):
        ratios = [median(rows, workload=case, allocator=key) /
                  median(rows, workload=case, allocator="glibc")
                  for case in cases]
        ax.barh([position + (index - 1) * 0.24 for position in range(len(cases))],
                ratios, height=0.23, label=label, color=COLORS[key])
    ax.axvline(1, color=COLORS["glibc"], linestyle="--", linewidth=1.2,
               label="glibc baseline (1×)")
    ax.set_yticks(range(len(cases)), cases)
    ax.invert_yaxis()
    ax.set_xscale("log")
    ax.set_xlabel("Median time ÷ glibc median for the same case (lower is better)")
    ax.set_title("Historical broader workloads; each case has a different operation count")
    ax.grid(axis="x", alpha=0.2)
    ax.set_axisbelow(True)
    ax.legend(loc="lower right", fontsize=8)
    save(fig, output / "readme-workloads.svg")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output-dir", type=Path, default=RESULTS)
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    matplotlib.rcParams.update({"svg.fonttype": "none", "svg.hashsalt": "hypermalloc-readme",
                                 "font.size": 9})
    direct_resize(args.output_dir)
    thread_comparison(args.output_dir)
    workload_matrix(args.output_dir)
    for name in ("readme-direct-resize.svg", "readme-threads.svg",
                 "readme-workloads.svg"):
        print(args.output_dir / name)


if __name__ == "__main__":
    main()
