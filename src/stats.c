#include "internal.h"

atomic_size_t global_live_bytes;
atomic_size_t global_heap_bytes;
atomic_size_t global_peak_live_bytes;
atomic_size_t global_peak_heap_bytes;

/* Per-arena counters are checked against that arena's physical blocks. The
 * atomic process totals maintain true peaks across concurrent arenas. */
static void update_peak(atomic_size_t *peak, size_t value)
{
    size_t observed = atomic_load_explicit(peak, memory_order_relaxed);
    while (observed < value &&
           !atomic_compare_exchange_weak_explicit(peak, &observed, value,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed)) {}
}

void global_add_live(size_t bytes)
{
    size_t total = atomic_fetch_add_explicit(&global_live_bytes, bytes,
                                             memory_order_relaxed) + bytes;
    update_peak(&global_peak_live_bytes, total);
}

void global_sub_live(size_t bytes)
{
    (void)atomic_fetch_sub_explicit(&global_live_bytes, bytes,
                                    memory_order_relaxed);
}

void global_sub_mapping(size_t bytes)
{
    (void)atomic_fetch_sub_explicit(&global_heap_bytes, bytes,
                                    memory_order_relaxed);
}

/* Track mapped virtual bytes, not resident physical memory. Operation counts
 * can be disabled with HM_STATS; memory totals stay on for the heap checker. */
void account_mapping_add(size_t bytes)
{
    stats.current_heap_bytes += bytes;
    if (stats.current_heap_bytes > stats.peak_heap_bytes)
        stats.peak_heap_bytes = stats.current_heap_bytes;
    size_t total = atomic_fetch_add_explicit(&global_heap_bytes, bytes,
                                             memory_order_relaxed) + bytes;
    update_peak(&global_peak_heap_bytes, total);
#if HM_STATS
    ++stats.mmaps;
#endif
}

/* Internal fragmentation is usable block capacity minus requested bytes.
 * It includes rounding and, for direct maps, trailing page-rounded space. */
void account_alloc(Block *block)
{
    stats.current_live_bytes += block->requested;
    global_add_live(block->requested);
    if (stats.current_live_bytes > stats.peak_live_bytes)
        stats.peak_live_bytes = stats.current_live_bytes;
    stats.internal_fragmentation_bytes +=
        block_size(block) - sizeof(Block) - block->requested;
}

void account_free(Block *block)
{
    stats.current_live_bytes -= block->requested;
    global_sub_live(block->requested);
    stats.internal_fragmentation_bytes -=
        block_size(block) - sizeof(Block) - block->requested;
}

void hm_get_stats(hm_stats *out)
{
    if (out == NULL) return;
    /* Lock all arenas for one process-wide snapshot. */
    lock_all_heaps();
    hm_stats total = {0};
    for (size_t i = 0; i < HM_ACTIVE_ARENAS; ++i) {
        const hm_stats *part = &heaps[i].counters;
        total.current_live_bytes += part->current_live_bytes;
        total.current_heap_bytes += part->current_heap_bytes;
        total.internal_fragmentation_bytes += part->internal_fragmentation_bytes;
        total.mallocs += part->mallocs;
        total.frees += part->frees;
        total.reallocs += part->reallocs;
        total.splits += part->splits;
        total.coalesces += part->coalesces;
        total.mmaps += part->mmaps;
        total.search_steps += part->search_steps;
    }
    total.peak_live_bytes = atomic_load_explicit(&global_peak_live_bytes,
                                                 memory_order_relaxed);
    total.peak_heap_bytes = atomic_load_explicit(&global_peak_heap_bytes,
                                                memory_order_relaxed);
    *out = total;
    unlock_all_heaps();
}

