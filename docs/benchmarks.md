# Benchmarking

Benchmark programs live in `benchmarks/` and are separate from the CTest
correctness suite. Each supports an explicit HyperMalloc path (`hm`) and a
standard allocation path (`libc`). The latter uses glibc on the ordinary
system build, or another allocator when selected through `LD_PRELOAD`.
The runners reject mismatched workload checksums and retain individual
timings rather than only a headline ratio.

## Reproduce a current comparison

```sh
cmake --preset release
cmake --build out/release --target hm_benchmarks -j 4
python3 scripts/bench.py --output-dir out/benchmarks
python3 scripts/bench-threads.py --output out/benchmarks/threads.csv
```

`bench.py` runs seven matched repeats each of small, mixed, and large
single-thread workloads; it needs Matplotlib for the SVG chart.
`bench-threads.py` defaults to five repeats for 1, 2, 4, and 8 threads
across small, mixed, direct, and cross-thread handoff workloads. The other
runners accept baseline/candidate executables and write CSV:

| Runner | Workload |
|---|---|
| `scripts/bench-direct-resize.py` | Repeated 512-to-256 KiB resize, optional per-call p50/p95/p99 samples. |
| `scripts/bench-workloads.py` | Immediate, batched, hole, aligned, threshold, and record-style cases. |

All C programs use `CLOCK_MONOTONIC`. Timed regions include workload code,
allocation calls, and applicable synchronization; they are not isolated
allocator-call latency measurements. The harnesses touch data and verify
checksums, but checksums alone cannot prove full memory correctness. Run
CTest and fuzzing separately.

CSV metadata and some runners record CPU, kernel, elapsed time, process
user/system time, peak RSS, HyperMalloc mapped bytes, and checksums. The
HyperMalloc mapped-byte fields count virtual mappings; zero in comparator
fields can mean **not measured**. Short runs are sensitive to scheduling,
cache state, and other machine activity. The runners rotate variant order
but do not pin CPUs or isolate the machine.

The raw `benchmarks/results/` files and the interpretations in
[BENCHMARK_RESULTS.md](../BENCHMARK_RESULTS.md) and
[optimizations.md](../optimizations.md) are retained historical research
artifacts. Most predate the current multi-file source split. Do not treat
their ratios as a claim about a new build or another machine without a fresh
matched run. No benchmark is part of CTest's pass/fail correctness gate.

## README figures

The README embeds three saved single-thread research SVGs and three charts
generated from checked-in historical CSVs. To regenerate the latter without
running a new benchmark:

```sh
python3 scripts/plot-readme.py
```

The script reads `research_final_direct_resize.csv`,
`lookup_comparison.csv`, and `research_workloads.csv` under
`benchmarks/results/`. It writes `readme-direct-resize.svg`,
`readme-threads.svg`, and `readme-workloads.svg` there using the median of
the saved repeats. These figures remain historical when regenerated.
