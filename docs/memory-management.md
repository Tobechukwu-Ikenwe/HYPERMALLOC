# Memory management

HyperMalloc obtains writable private anonymous mappings from Linux through
`os_map` in [os_linux.c](../src/os_linux.c). The allocator chooses block
sizes and reuse policy; Linux supplies virtual address mappings and later
backs touched pages with physical memory. `current_heap_bytes` counts
mapped virtual bytes, not RSS.

## Ordinary allocations

For a request below 128 KiB at alignment no greater than 16 bytes,
`malloc_locked` adds the 16-byte `Block` header, rounds to a multiple of
16, and enforces a 48-byte minimum block. For example, 64 requested bytes
need an 80-byte block; a one-byte request still occupies 48 block bytes.

`find_fit` searches the relevant free class and larger nonempty classes.
If no block fits, `add_chunk` maps at least 256 KiB. The mapping starts
with a 32-byte `Chunk` descriptor and a 16-byte allocated prologue; it ends
with a 16-byte allocated epilogue. The span between the sentinels starts as
one free block. `allocate_from_free` removes a chosen block and splits a
remainder only if it is at least 48 bytes.

```text
mapping base
   [Chunk:32][prologue:16][ordinary blocks and free gaps][epilogue:16]
                         ^
                         first ordinary block
```

An allocated block stores requested bytes and packed size/flags in its
header. A free block uses its former payload for two list links and stores
a size/flags footer at its end. When a block is freed,
`merge_and_insert` checks its physical neighbors, removes free neighbors
from their lists, joins them, writes a footer, and inserts the result.
This immediate coalescing keeps adjacent free blocks from remaining separate.
Each arena retains at most one completely free ordinary chunk; another empty
chunk may be unmapped.

## Size classes and bitmap

There are 64 free-list heads per arena. Classes 0–13 have upper bounds 48,
64, ..., 256 bytes. Larger classes divide each doubling interval into
quarters; the final class catches larger sizes. A bit in `free_bitmap`
means its class has at least one free block. `find_fit` uses a count-trailing-
zeros operation to skip empty classes, then scans actual blocks within a
class. Class membership does not guarantee an exact fit.

## Dedicated mappings

Requests of at least 128 KiB, and any `hm_memalign` request above 16-byte
alignment, use `allocate_direct`. It maps enough space for a `DirectMap`
descriptor, a `Block` header, payload, and alignment slack, rounded to the
OS page size. The payload is aligned; the block header sits immediately
before it. A 1,024-bucket pointer hash supports exact payload lookup.
The descriptor also sits in a full registry for checking and unlinking.
Freeing a direct allocation removes both links and calls `munmap`.

`hm_realloc` can resize a direct allocation in place while its current
payload capacity suffices. On shrink it attempts to unmap complete trailing
pages. Ordinary allocations may shrink and split or grow into their next
free physical neighbor. Otherwise realloc allocates replacement storage,
copies the preserved bytes, and frees the old object. Failure leaves the old
allocation live.

## Arenas and concurrency

Each `HeapState` owns chunk and direct registries, free lists, a bitmap,
counters, and a mutex. A thread selects a home arena once. Allocation locks
that arena; free, resize, and usable-size operations probe arenas one at a
time until they find the owner. Statistics and full heap checks lock all
active arenas in index order. Fork handlers lock all arenas before `fork`
and unlock afterward in parent and child. These rules are visible in
[arena.c](../src/arena.c) and [owner.c](../src/owner.c).

See [memory-layout.md](memory-layout.md) for byte offsets and
[invariants.md](invariants.md) for checker coverage.
