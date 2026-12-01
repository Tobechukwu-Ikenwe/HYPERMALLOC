#include "internal.h"

/* Preserve the first failed invariant's details for the verbose API.
 * Passing NULL avoids report work during ordinary debug checks. */
static int fail_check(CheckFailure *failure, int code, const void *address,
                      size_t expected, size_t actual)
{
    if (failure != NULL) {
        failure->code = code;
        failure->address = address;
        failure->expected = expected;
        failure->actual = actual;
    }
    return code;
}

/* Independently reconstruct accounting by walking memory, rather than
 * trusting the free lists or stats we are trying to validate. Return zero
 * for a healthy heap or the first nonzero invariant code. */
static int check_locked(CheckFailure *failure)
{
    size_t heap_bytes = 0;
    size_t live_bytes = 0;
    size_t fragmented = 0;
    size_t physical_free = 0;
    size_t max_blocks = 0;
    /* Phase 1: walk each chunk in address order. Every step must be a valid
     * block and the final step must land exactly on its epilogue. */
    for (Chunk *chunk = chunks; chunk != NULL; chunk = chunk->next) {
        if (chunk->mapping_size < HM_MIN_BLOCK + 2 * sizeof(Block) +
                                      sizeof(Chunk))
            return fail_check(failure, 1, chunk, HM_MIN_BLOCK +
                              2 * sizeof(Block) + sizeof(Chunk),
                              chunk->mapping_size);
        heap_bytes += chunk->mapping_size;
        size_t sum = 0;
        int previous_allocated = 1;
        for (Block *block = chunk->first; block < chunk->epilogue;) {
            size_t size = block_size(block);
            if (size < HM_MIN_BLOCK || size % HM_ALIGNMENT != 0 ||
                size > (size_t)((char *)chunk->epilogue - (char *)block))
                return fail_check(failure, 2, block, HM_MIN_BLOCK, size);
            if (!!(block->word & HM_FLAG_PREV_ALLOC) != previous_allocated)
                return fail_check(failure, 3, block,
                                  (size_t)previous_allocated,
                                  (size_t)!!(block->word & HM_FLAG_PREV_ALLOC));
            if (is_allocated(block)) {
                if (block->requested == 0 ||
                    block->requested > size - sizeof(Block))
                    return fail_check(failure, 4, block,
                                      size - sizeof(Block), block->requested);
                live_bytes += block->requested;
                fragmented += size - sizeof(Block) - block->requested;
            } else {
                /* Immediate coalescing forbids adjacent free blocks. The
                 * footer must agree with the free block's header word. */
                if (!previous_allocated ||
                    *(size_t *)((char *)block + size - sizeof(size_t)) !=
                        block->word)
                    return fail_check(failure, 5, block, block->word,
                                      *(size_t *)((char *)block + size -
                                                  sizeof(size_t)));
                ++physical_free;
            }
            previous_allocated = is_allocated(block);
            sum += size;
            ++max_blocks;
            block = (Block *)((char *)block + size);
        }
        if (sum != (size_t)((char *)chunk->epilogue - (char *)chunk->first) ||
            block_size(chunk->epilogue) != 0 ||
            !is_allocated(chunk->epilogue) ||
            !!(chunk->epilogue->word & HM_FLAG_PREV_ALLOC) !=
                previous_allocated)
            return fail_check(failure, 6, chunk->epilogue,
                              (size_t)((char *)chunk->epilogue -
                                       (char *)chunk->first), sum);
    }
    size_t listed_free = 0;
    uint64_t observed_bitmap = 0;
    /* Phase 2: each physical free block must appear once in a size-class
     * list, with a matching back link and bitmap bit. Bound the walk by the
     * physical block count so a list cycle becomes an error. */
    for (size_t cls = 0; cls < HM_CLASS_COUNT; ++cls) {
        Block *previous = NULL;
        for (Block *block = free_lists[cls]; block != NULL;) {
            if (++listed_free > max_blocks || !lookup_chunk_block(
                    (char *)block + sizeof(Block)))
                return fail_check(failure, 7, block, max_blocks, listed_free);
            if (is_allocated(block) || size_class(block_size(block)) != cls ||
                links(block)->prev != previous)
                return fail_check(failure, 8, block,
                                  (size_t)(uintptr_t)previous,
                                  (size_t)(uintptr_t)links(block)->prev);
            observed_bitmap |= UINT64_C(1) << cls;
            previous = block;
            block = links(block)->next;
        }
    }
    if (listed_free != physical_free || observed_bitmap != free_bitmap)
        return fail_check(failure, 9, free_lists, physical_free, listed_free);
    size_t direct_count = 0;
    /* Phase 3: registry entries must be found by the exact-payload hash
     * lookup and satisfy their recorded alignment and block metadata. */
    for (DirectMap *item = direct_maps; item != NULL; item = item->next) {
        if (++direct_count > stats.current_heap_bytes / HM_MIN_BLOCK ||
            lookup_direct(item->payload, NULL) != item ||
            (uintptr_t)item->payload % item->alignment != 0 ||
            (uintptr_t)item->payload < (uintptr_t)item->mapping +
                                            sizeof(DirectMap) + sizeof(Block) ||
            (uintptr_t)item->payload >=
                (uintptr_t)item->mapping + item->mapping_size)
            return fail_check(failure, 10, item, item->alignment,
                              (size_t)(uintptr_t)item->payload);
        Block *block = (Block *)((char *)item->payload - sizeof(Block));
        if (!is_allocated(block) || !(block->word & HM_FLAG_MMAP) ||
            block->requested > block_size(block) - sizeof(Block))
            return fail_check(failure, 11, block,
                              block_size(block) - sizeof(Block),
                              block->requested);
        heap_bytes += item->mapping_size;
        live_bytes += block->requested;
        fragmented += block_size(block) - sizeof(Block) - block->requested;
    }
    /* Phase 4: compare the fresh walk's totals with running accounting. */
    if (heap_bytes != stats.current_heap_bytes ||
        live_bytes != stats.current_live_bytes ||
        fragmented != stats.internal_fragmentation_bytes)
        return fail_check(failure, 12, &stats, stats.current_heap_bytes,
                          heap_bytes);
    return 0;
}

/* Called with every arena locked. Check each arena, then make sure the atomic
 * process totals used for peak tracking equal the sum of arena accounting. */
static int check_all_locked(CheckFailure *failure)
{
    size_t live = 0;
    size_t mapped = 0;
    for (size_t i = 0; i < HM_ACTIVE_ARENAS; ++i) {
        active_heap = &heaps[i];
        int result = check_locked(failure);
        if (result != 0) return result;
        live += stats.current_live_bytes;
        mapped += stats.current_heap_bytes;
    }
    size_t recorded_live = atomic_load_explicit(&global_live_bytes,
                                                memory_order_relaxed);
    size_t recorded_mapped = atomic_load_explicit(&global_heap_bytes,
                                                  memory_order_relaxed);
    if (live != recorded_live)
        return fail_check(failure, 13, &global_live_bytes, live, recorded_live);
    if (mapped != recorded_mapped)
        return fail_check(failure, 14, &global_heap_bytes, mapped,
                          recorded_mapped);
    return 0;
}

/* HM_DEBUG checks after operations while the lock is held. This is costly
 * because it walks the whole heap; HM_DEBUG_STRIDE can check less often. */
void debug_check(void)
{
#if HM_DEBUG
    if (++debug_operations % HM_DEBUG_STRIDE == 0 && check_locked(NULL) != 0) {
        static const char message[] = "HyperMalloc: heap invariant failure\n";
        (void)write(STDERR_FILENO, message, sizeof(message) - 1);
        abort();
    }
#endif
}

int hm_check_heap(void)
{
    lock_all_heaps();
    int result = check_all_locked(NULL);
    unlock_all_heaps();
    return result;
}

/* Tiny formatting helpers avoid stdio/malloc when reporting a broken heap.
 * The fixed stack buffer is capped at 159 content bytes plus newline. */
static size_t append_text(char *buffer, size_t position, const char *value)
{
    while (*value != '\0' && position < 159) buffer[position++] = *value++;
    return position;
}

static size_t append_hex(char *buffer, size_t position, size_t value)
{
    static const char digits[] = "0123456789abcdef";
    position = append_text(buffer, position, "0x");
    int started = 0;
    for (int shift = (int)(sizeof(size_t) * 8) - 4; shift >= 0; shift -= 4) {
        size_t nibble = (value >> shift) & 15;
        if (nibble != 0 || started || shift == 0) {
            if (position < 159) buffer[position++] = digits[nibble];
            started = 1;
        }
    }
    return position;
}

int hm_check_heap_verbose(void)
{
    CheckFailure failure = {0};
    lock_all_heaps();
    int result = check_all_locked(&failure);
    unlock_all_heaps();
    if (result != 0) {
        char buffer[160];
        size_t length = append_text(buffer, 0, "HyperMalloc checker code=");
        length = append_hex(buffer, length, (size_t)failure.code);
        length = append_text(buffer, length, " address=");
        length = append_hex(buffer, length,
                            (size_t)(uintptr_t)failure.address);
        length = append_text(buffer, length, " expected=");
        length = append_hex(buffer, length, failure.expected);
        length = append_text(buffer, length, " actual=");
        length = append_hex(buffer, length, failure.actual);
        buffer[length++] = '\n';
        ssize_t written = write(STDERR_FILENO, buffer, length);
        (void)written;
    }
    return result;
}

