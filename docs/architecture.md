# Source architecture

HyperMalloc has one allocator implementation compiled into both the static
`hypermalloc` library and the `hypermalloc_preload` shared library. Only the
shared library also compiles `src/preload.c`, which exports conventional
`malloc` family symbols. `include/hypermalloc.h` is the installed public API;
`src/internal.h` is private and is never installed.

| File | Responsibility |
|---|---|
| `src/core.c` | Public `hm_*` allocation entry points, ordinary/direct choice, realloc control flow, and invalid-pointer response. |
| `src/arena.c` | Arena storage, thread-local selection, mutex operations, and fork handlers. |
| `src/owner.c` | Locate and lock the arena owning a pointer. |
| `src/classes.c` | Size-class calculation, free lists, and nonempty bitmap. |
| `src/chunk.c` | Ordinary chunk mappings, block splitting, coalescing, chunk release, and ordinary pointer lookup. |
| `src/direct.c` | Dedicated mappings, pointer hash, full registry, and direct free. |
| `src/os_linux.c` | Linux `mmap`, `munmap`, and page-size calls. |
| `src/stats.c` | Per-arena accounting, process-wide atomic peaks, and snapshots. |
| `src/checker.c` | Heap walks, invariant checks, and diagnostics. |
| `src/preload.c` | Standard allocation names and their argument rules; delegates to the public `hm_*` API. |

## Call and ownership boundaries

```text
static consumer --> hm_* in core.c
preloaded malloc --> preload.c --> hm_* in core.c
                                 |
                 home arena lock / owner search
                                 |
                +----------------+----------------+
                |                                 |
       chunk.c + classes.c                     direct.c
                |                                 |
                +----------- stats.c -------------+
                +---------- os_linux.c -----------+
```

Each `HeapState` owns its chunks, direct maps, free lists, bitmap, and local
counters. Its mutex protects those fields. The current operation's arena is
held in thread-local `active_heap`, and private helpers in `internal.h` use
that selection. Allocation selects and locks the caller's home arena. Free,
realloc, and usable-size operations call `lock_owner`, which probes arenas and
returns with the actual owner's mutex held. A failed lookup returns without a
lock. Helpers that read or mutate an arena require its lock unless their
private contract says otherwise.

`hm_check_heap` and `hm_get_stats` lock all active arenas in index order;
unlocking runs in reverse order. The fork handlers use the same order so a
child does not inherit an arena mutex held by a vanished thread. The global
live/mapped totals and peaks use atomics; the checker compares current totals
with the locked per-arena sums.

The file split does not change the 16-byte block header, 64 classes, 256 KiB
usual chunk size, 128 KiB direct threshold, eight-arena default, or the
one-empty-chunk-per-arena retention policy. `src/core.c` retains the existing
realloc decision tree because ordinary and direct resize paths share its
failure-preservation contract. `src/internal.h` uses hidden visibility for
cross-file helpers so they do not become preload-library exports.

See [memory-layout.md](memory-layout.md) for byte layout,
[memory-management.md](memory-management.md) for allocation and release paths,
[api.md](api.md) for public contracts,
[invariants.md](invariants.md) for checker coverage, and
[DEVELOPING.md](DEVELOPING.md) for validation commands.
