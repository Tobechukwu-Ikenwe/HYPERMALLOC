# Public API

Include `<hypermalloc.h>` and link the installed
`HyperMalloc::hypermalloc` target or the build-tree `hypermalloc` target.
The API is C11-compatible and has `extern "C"` declarations for C++ callers.
Only pointers returned by this allocator may be passed back to its
deallocation and resize functions.

| Function | Contract |
|---|---|
| `void *hm_malloc(size_t size)` | Return a 16-byte-aligned region. A zero request receives one requested byte and a distinct freeable pointer while live. On failure return `NULL` and set `errno=ENOMEM`. |
| `void hm_free(void *ptr)` | Release a live HyperMalloc allocation. `NULL` is a no-op. Preserve `errno`. Detectable invalid frees abort with `HM_DEBUG=ON`; release builds ignore them. Invalid pointers are not guaranteed safe. |
| `void *hm_calloc(size_t count, size_t size)` | Check multiplication overflow, allocate, and zero the requested product. Overflow returns `NULL` with `ENOMEM`. Zero product follows `hm_malloc(0)`. |
| `void *hm_realloc(void *ptr, size_t size)` | `NULL` acts like `hm_malloc`; size zero frees and returns `NULL`. Otherwise preserve the lesser of old and new requested lengths. An allocation failure leaves the old allocation live and sets `ENOMEM`. |
| `void *hm_memalign(size_t alignment, size_t size)` | Require a power-of-two alignment of at least `sizeof(void *)`; invalid alignment returns `NULL` with `EINVAL`. Above 16 bytes, use a dedicated mapping. Size zero remains freeable. |
| `size_t hm_usable_size(void *ptr)` | Return payload capacity, which can exceed the requested size; return zero for `NULL` or a pointer rejected by owner lookup. Do not use this as a validity oracle. |
| `int hm_check_heap(void)` | Return zero if checked invariants hold; nonzero identifies the first detected failure. |
| `int hm_check_heap_verbose(void)` | As above, and print first-failure details to standard error with `write(2)`. |
| `void hm_get_stats(hm_stats *out)` | Copy an aggregate snapshot. A null output pointer is ignored. |

Successful allocation and resize calls restore the caller's prior `errno`.
`hm_realloc` reports `EINVAL` for a pointer rejected by owner lookup.
The implementation chooses one of eight arenas by default; this is internal
and requires no caller initialization.

## Statistics

`hm_stats` reports current and peak requested live bytes, current and peak
mapped bytes, current internal fragmentation bytes, and operation counters:
`mallocs`, `frees`, `reallocs`, `splits`, `coalesces`, `mmaps`, and
`search_steps`. Mapped bytes count allocator-controlled virtual mappings,
not resident physical memory. Internal fragmentation is each live block's
usable capacity minus its recorded requested size. A zero-size allocation is
recorded as a one-byte request. With `HM_STATS=OFF`, operation counters stay
zero but memory totals remain available to the checker.

## Preload interface

`libhypermalloc_preload.so` additionally exports standard `malloc`,
`free`, `calloc`, `realloc`, `reallocarray`, `aligned_alloc`,
`posix_memalign`, `memalign`, `valloc`, and `malloc_usable_size`.
`reallocarray` checks multiplication overflow. `aligned_alloc` requires
size to be a multiple of alignment. `posix_memalign` returns an error code,
writes its output pointer only on success, and preserves `errno`.
See [preload.c](../src/preload.c) for the actual wrapper rules.
