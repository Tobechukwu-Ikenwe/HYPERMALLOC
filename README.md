# HyperMalloc

HyperMalloc is an experimental C memory allocator for 64-bit Linux. It offers
an explicit `hm_*` API and a shared library that can replace common
dynamically linked `malloc` calls through `LD_PRELOAD`. It obtains memory
with anonymous `mmap`, divides ordinary mappings into reusable blocks, and
uses dedicated mappings for large or specially aligned requests.

The implementation is independent of rpmalloc and other allocators. It is
intended for systems programming, allocator study, and measured experiments.
Its current benchmarks do **not** show general superiority over glibc or
jemalloc.

## At a glance

| Property | Current implementation |
|---|---|
| Platform | 64-bit Linux; C11; POSIX threads |
| Ordinary alignment | 16 bytes |
| Ordinary mapping | Usually 256 KiB, shared by multiple blocks |
| Direct mapping | Request at least 128 KiB, or alignment above 16 bytes |
| Free-space search | 64 size classes, intrusive lists, 64-bit nonempty bitmap |
| Concurrency | 1–8 mutex-protected arenas; eight by default |
| Integration | Static `hm_*` library and shared `LD_PRELOAD` adapter |
| Diagnostics | Heap checker, live/mapped-byte accounting, optional operation counters |

Every ordinary block has a 16-byte header. Free blocks use their former
payload for list links and store a footer for coalescing. Dedicated
allocations use a descriptor, an exact-pointer hash table, and a full registry.
See [architecture](docs/architecture.md),
[memory management](docs/memory-management.md), and
[memory layout](docs/memory-layout.md) for the exact structures and paths.

## Performance: measured comparisons

**All charts below are historical, workload-specific results from October
2026. They predate the current multi-file source split.** Lower time is
better. The runs used a 13th Gen Intel Core i7-1355U on Linux; compiler,
configuration, repeat counts, and raw observations are documented in
[optimizations.md](optimizations.md) and [benchmark methodology](docs/benchmarks.md).
These are complete workload times, not isolated allocation latency.

### Single-thread allocation mixes

![Historical seven-run medians for small, mixed, and large workloads comparing glibc and HyperMalloc; HyperMalloc is slower in all three](benchmarks/results/current.svg)

The recorded seven-run medians are 0.0049 versus 0.0065 seconds for 100,000
small operations, 0.0098 versus 0.0176 seconds for 100,000 mixed operations,
and 0.1043 versus 0.3318 seconds for 20,000 large operations (glibc versus
HyperMalloc). The raw data are in
[current.csv](benchmarks/results/current.csv). This chart captures a
historical build after direct-map hash and later lifecycle changes.

### Threaded allocation and cross-thread handoff

![Historical matched median workload times for glibc, jemalloc, and HyperMalloc at one and eight threads; charts use a logarithmic time axis](benchmarks/results/readme-threads.svg)

These ten-repeat comparisons use 50,000 small, 30,000 mixed, or 32,768
handoff operations **per thread**. The chart has a logarithmic time axis.
At eight threads, the small-workload medians were 0.0021 s for glibc,
0.0030 s for jemalloc, and 0.0870 s for HyperMalloc. The handoff medians
were 0.0134 s, 0.0156 s, and 0.1675 s respectively. HyperMalloc's handoff
path probes arena ownership and remains costly. The source is
[lookup_comparison.csv](benchmarks/results/lookup_comparison.csv); those
measurements also predate the source split.

### Direct-map shrink

![Historical seven-run medians for 2,000 large-allocation shrink cycles comparing glibc, jemalloc, HyperMalloc before, and HyperMalloc after the direct resize optimization](benchmarks/results/readme-direct-resize.svg)

Each run repeatedly allocates 512 KiB, shrinks to 256 KiB, checks retained
data, and frees the object 2,000 times. In that targeted experiment,
HyperMalloc improved from 0.3715 s to 0.0189 s after adding in-place
direct-map resize and trailing-page release. glibc measured 0.0175 s and
jemalloc 0.0014 s in the same seven-run session. The chart uses a logarithmic
time axis. See
[research_final_direct_resize.csv](benchmarks/results/research_final_direct_resize.csv)
for all runs. This result applies to the resize workload, not general
allocation throughput.

### Broader workload matrix

![Historical median time ratios relative to glibc across nine distinct workloads; a ratio below one is faster](benchmarks/results/readme-workloads.svg)

Each row divides that allocator's median time by **glibc's median for the
same workload**; the dashed 1× line is glibc. Cases have different operation
counts, so compare variants within a row. The two HyperMalloc builds surround
the direct-resize change; most matrix cases do not exercise that change and
their differences are not attributed to it. Raw data:
[research_workloads.csv](benchmarks/results/research_workloads.csv).

### Earlier direct-map hash experiment

The following three saved charts show the earlier linear direct-map lookup,
the hash-table candidate, and a later recorded build. They are **separate
sessions**, so do not treat every bar difference as the effect of one change.
The large-workload median in the controlled before/after runs fell from
0.8885 s to 0.3317 s; small and mixed results varied.

| Before pointer hash | After pointer hash |
|---|---|
| ![Historical before-hash comparison](benchmarks/results/before.svg) | ![Historical after-hash comparison](benchmarks/results/after_hash.svg) |

The matching observations are
[before.csv](benchmarks/results/before.csv),
[after_hash.csv](benchmarks/results/after_hash.csv), and
[current.csv](benchmarks/results/current.csv). The later recorded chart is
shown in the single-thread section above. To regenerate the three newer
comparison charts from checked-in CSVs, run
`python3 scripts/plot-readme.py`. The older three SVGs are retained
research artifacts; `scripts/bench.py` can produce a fresh single-thread
chart for the currently built source.

## Architecture and memory behavior

```text
application hm_malloc ────────────────────────────────┐
application malloc → LD_PRELOAD → preload.c ──────────┤
                                                      ▼
                                                core.c / arena.c
                                                      │
                            ┌─────────────────────────┴─────────────────────┐
                            ▼                                               ▼
                  classes.c + chunk.c                                   direct.c
                  shared ordinary chunks                           dedicated mappings
                            └─────────────────────────┬─────────────────────┘
                                                      ▼
                                           stats.c / os_linux.c
```

`hm_malloc` locks the caller's home arena. A small ordinary request searches
the bitmap and free lists; if no block fits, `add_chunk` maps a new chunk.
Allocation removes a fitting block, splits a viable remainder, and accounts
for requested bytes. Free and resize first locate the pointer's owning arena.
Ordinary free coalesces adjacent free blocks and may release an empty chunk;
direct free unlinks its hash and registry entries and unmaps its region.

The eight-arena default reduces some measured shared-lock contention while
allowing up to one empty 256 KiB chunk to remain mapped per used arena.
Ordinary pointer ownership lookup scans known chunk ranges; cross-thread
operations may probe multiple arenas. See
[design decisions](docs/design-decisions.md) for alternatives and trade-offs.

## Build requirements

- 64-bit Linux, C11 compiler, CMake 3.16 or newer, and POSIX threads.
- GCC or Clang support for the compiler extensions used by bitmap search and
  hidden internal symbols.
- Python 3 for benchmark runners. Matplotlib is needed for chart generation;
  `scripts/bench.py` also uses it.

```sh
cmake --preset release
cmake --build out/release -j 4
ctest --test-dir out/release --output-on-failure
```

CMake builds `hypermalloc` (static API), `hypermalloc_preload` (shared
interposer), individual tests and benchmarks, and the example executables.
Grouped targets are `hm_tests`, `hm_benchmarks`, and `hm_examples`:

```sh
cmake --build out/release --target hm_examples hm_benchmarks
./out/release/hm_direct_demo
```

Other presets are `debug`, `asan`, `tsan`, and `valgrind`.
`HM_ARENAS` accepts 1–8; `HM_DEBUG=ON` checks invariants after operations;
`HM_STATS=OFF` disables operation counters while retaining memory accounting.

## Use the direct API

```c
#include <hypermalloc.h>

int main(void) {
    char *p = hm_malloc(64);
    if (p == NULL) return 1;
    p[0] = 'H';
    hm_free(p);
    return 0;
}
```

Compile a program from the repository root with
`cc -Iinclude app.c out/release/libhypermalloc.a -pthread -o app`.
Alternatively install the CMake package:

```sh
cmake --install out/release --prefix /your/prefix
```

Then use `find_package(HyperMalloc 0.1 CONFIG REQUIRED)` and link
`HyperMalloc::hypermalloc`. If needed, configure the consumer with
`-DCMAKE_PREFIX_PATH=/your/prefix`. The repository's
[consumer example](tests/consumer/) exercises this path.

The public header declares `hm_malloc`, `hm_free`, `hm_calloc`,
`hm_realloc`, `hm_memalign`, `hm_usable_size`, `hm_check_heap`,
`hm_check_heap_verbose`, and `hm_get_stats`. Zero-size allocation returns
a freeable minimum allocation; `hm_realloc(p, 0)` frees and returns `NULL`.
See [API contracts](docs/api.md) for alignment, overflow, error, and
statistics details.

## Use ordinary malloc with LD_PRELOAD

The shared target exports `malloc`, `free`, `calloc`, `realloc`,
`reallocarray`, `aligned_alloc`, `posix_memalign`, `memalign`, `valloc`,
and `malloc_usable_size`. Run an ordinary dynamically linked program with:

```sh
LD_PRELOAD="$PWD/out/release/libhypermalloc_preload.so" your-program
```

Try the supplied standard-`malloc` example with:

```sh
LD_PRELOAD="$PWD/out/release/libhypermalloc_preload.so" out/release/hm_preload_demo
```

The static library exposes `hm_*` calls without overriding libc names.
Do not free a pointer through a different allocator. Preloading is an
experimental compatibility path, not a guarantee that every application or
library will work unchanged.

## Tests, benchmarks, and repository layout

`scripts/check.sh release`, `debug`, `asan`, and `tsan` run supported
build-and-test configurations. `scripts/fuzz-quick.sh` runs deterministic
allocation traces. The preload tests run in unsanitized builds; sanitizer
runtimes need to load before an instrumented interposer. See
[developer instructions](docs/DEVELOPING.md) and
[checker invariants](docs/invariants.md).

For fresh matched comparisons, run:

```sh
python3 scripts/bench.py --output-dir out/benchmarks
python3 scripts/bench-threads.py --output out/benchmarks/threads.csv
```

The additional direct-resize and workload runners are described in
[benchmark methodology](docs/benchmarks.md). Benchmarks are separate from
correctness tests. The scripts preserve individual timings and compare
checksums; short whole-workload timings vary with machine load.

| Path | Responsibility |
|---|---|
| `include/` | Installed public API header. |
| `src/` | Allocator policy, arenas, classes, chunks, direct maps, Linux calls, statistics, checker, preload adapter. |
| `tests/` | Correctness, fuzz, thread, fork, preload, and installed-consumer tests. |
| `benchmarks/` | C workloads and retained raw historical observations. |
| `scripts/` | Test, fuzz, benchmark, and README-chart runners. |
| `examples/` | Direct API and preload demonstration source. |
| `docs/` | API, architecture, memory, decisions, benchmarking, and development guides. |
| `cmake/` | Installed CMake package configuration. |
| `.github/workflows/` | Linux build and test CI. |

## Limitations and status

- Linux and the checked 64-bit ABI only; no other platform has been validated.
- Invalid-pointer detection is best effort. A forged ordinary interior
  pointer may pass plausibility checks; heap checking is diagnostic.
- A used arena may retain one empty chunk. Fragmentation and cross-arena
  owner probes can increase memory use or cost.
- The preload library covers common entry points but has not been validated
  against every application. It is unsuitable for privileged/setuid preload use.
- No explicit shutdown or runtime configuration API exists.
- The graphs above were produced from older builds; fresh measurements are
  required for performance claims about the current working tree.

No project license has been selected or verified in this repository. A
license decision is required before a public open-source release. See
[CONTRIBUTING.md](CONTRIBUTING.md) for contribution checks. No release
changelog has been created because there is no tagged release history.
