# Contributing

HyperMalloc is a Linux C11 allocator. Keep allocator changes small and
explain the invariant or measured problem they address. Public interface
changes need updates to `include/hypermalloc.h` and `docs/api.md`.
Changes to block metadata, alignment, arena ownership, or mapping policy
need corresponding updates to architecture and memory documentation.

## Local checks

```sh
scripts/check.sh release
scripts/check.sh debug
scripts/check.sh asan
scripts/check.sh tsan
scripts/fuzz-quick.sh
```

The sanitizer presets omit preload tests because sanitizer runtimes must
load before an instrumented interposer. AddressSanitizer leak detection is
disabled by the check script in this environment. For a focused check, build
the needed target and use `ctest --test-dir out/release -R NAME
--output-on-failure`.

Benchmarks are evidence, not a correctness gate. State the exact build,
machine, workload, repeat count, raw result path, and comparison method when
making a performance claim. Use [docs/benchmarks.md](docs/benchmarks.md).
Retain raw observations for a new claim and do not replace historical runs.

No license has been selected for this repository. Contributors should settle
the intended license with the project owner before treating submitted code
as redistributable under a named open-source license.
