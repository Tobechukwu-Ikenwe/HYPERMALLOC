# Heap invariants

`hm_check_heap()` returns zero when these invariants hold. A nonzero return is
an error code; `hm_check_heap_verbose()` writes the first failure's code,
address, expected value and actual value to standard error with `write(2)`.
Reproduce the corruption checks with `ctest --test-dir build -R checker
--output-on-failure` after a CMake build.

| Invariant | Established in | Checked in `src/checker.c` |
|---|---|---|
| Every ordinary block is at least 48 bytes and has a 16-byte multiple size. | `chunk.c` allocation, `core.c` realloc split path | `check_locked` physical walk |
| The physical walk lands exactly on each epilogue; no chunk block crosses it. | `chunk.c` allocation and coalescing, `core.c` realloc | `check_locked` walk and size sum |
| Free block header and footer agree. | `write_footer` in `internal.h`, called after free, split, and coalesce | `check_locked` free-block branch |
| No two adjacent ordinary free blocks remain. | `merge_and_insert` in `chunk.c` | `check_locked` previous-allocated state |
| Each block's previous-allocated bit matches the preceding block. | `chunk.c` and `core.c` realloc | `check_locked` physical walk and epilogue check |
| Every free-list node is a free chunk block in its size class, with matching backward link. | `classes.c` | `check_locked` bounded list walk |
| The free-list bitmap agrees with nonempty lists and free-list counts match physical free counts. | `classes.c` | `check_locked` bitmap/count comparison |
| Live and mapped byte accounting agrees with physical blocks and direct maps. | `stats.c` accounting, `chunk.c`/`direct.c` mapping, `core.c` realloc | `check_locked` accounting comparison |
| Process-wide atomic live and mapped totals agree with the sum of arena totals. | `stats.c` accounting and mapping paths | `check_all_locked` aggregate comparison |
| Direct-map payloads have their recorded alignment and live map flag. | `allocate_direct` in `direct.c` | `check_locked` direct-map walk |

`test_checker` deliberately changes a live block's header, a free block's
footer, and a free-list back pointer, checks that each mutation is detected,
then restores the original value. The checker is also called periodically by
`test_core`. With `HM_DEBUG=ON`, mutating operations check their selected
arena at the configured `HM_DEBUG_STRIDE`; explicit `hm_check_heap()` checks
every arena and the process-wide accounting totals.

The checker is diagnostic, not a hardened memory-safety boundary. A severely
corrupt pointer in the direct-map registry may make any heap walk unsafe. The
ordinary free path uses region and metadata plausibility checks; an aligned
interior pointer with forged metadata may still pass. These limits are
documented in [design-decisions.md](design-decisions.md).
