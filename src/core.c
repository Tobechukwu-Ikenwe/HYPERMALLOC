/*
 * HyperMalloc's allocation flow
 * =============================
 *
 * A caller receives a payload pointer, never a pointer to our metadata.
 * Every payload has a 16-byte Block header immediately before it. "Block"
 * means one allocation-sized piece; "Chunk" means one mmap region containing
 * many ordinary blocks. A direct mapping is one mmap region for one request.
 * mmap obtains virtual address space from Linux; munmap returns a whole region.
 *
 * A prologue and epilogue are special allocated markers at a chunk's ends;
 * they are boundaries, not allocations returned to callers. A free block has
 * a footer (a copy of its size/flags word) so its next physical neighbor can
 * find it when joining adjacent free blocks.
 *
 * A size class groups free blocks by size. free_lists[i] points to the first
 * block in class i; bit i of free_bitmap says whether that list is nonempty.
 * A hash bucket has a different job: it indexes live direct maps by payload
 * pointer, so free/realloc need not scan every direct allocation.
 *
 * For example, hm_malloc(80) needs 80 payload bytes + a 16-byte header = a
 * 96-byte block. On an empty heap, the allocator maps one 256 KiB chunk,
 * splits 96 bytes from its large initial free block, and lists the remainder
 * for reuse. The returned pointer is 16 bytes into the 96-byte block.
 *
 * hm_malloc(size)
 *   1. Choose this thread's home arena and lock its metadata.
 *   2. Use a direct mapping for size >= 128 KiB. The same allocation helper
 *      also takes this path for hm_memalign alignment > 16 bytes. Otherwise,
 *      round up header + payload, then search free size classes.
 *   3. If no free block fits, mmap a chunk and put its initial free block on
 *      a free list. Remove a fitting block, split a usable remainder, record
 *      the requested size, and return the address after its Block header.
 *   4. Update statistics, optionally check invariants, and unlock.
 *
 * hm_free(ptr)
 *   1. Find an exact direct-map payload in a hash bucket, or find the Block
 *      header inside a known chunk. Hash buckets index live direct mappings;
 *      size-class free lists hold reusable ordinary blocks. They are distinct.
 *   2. A direct allocation is removed from its registries and munmapped.
 *      An ordinary block is marked free, joined with physically adjacent free
 *      blocks, and placed on the free list for its new size. An entirely free
 *      chunk may be unmapped; each arena retains at most one empty chunk.
 *
 * For an ordinary block, hm_realloc first tries to keep the pointer by
 * shrinking or growing into a free next block. Otherwise it allocates
 * replacement space, copies the requested data, and frees the old allocation.
 * The checker independently walks all metadata to verify consistency.
 *
 * An arena is an independent set of chunks and free lists with one mutex.
 * Threads use a home arena for allocation; freeing a pointer from another
 * thread probes arenas to find its owner. Most functions ending in _locked
 * require the selected arena's mutex; check_all_locked requires every arena
 * mutex. The private layout is in internal.h; mechanisms live in focused
 * source files. Code uses size_t for byte counts, char * for byte arithmetic,
 * and uintptr_t when an address is used as an integer for alignment or hashing.
 * C reading guide: T *p declares a pointer to T; p->field accesses a field
 * through that pointer; NULL means no pointer; sizeof(T) measures bytes.
 * Bitwise | combines flags, & tests selected bits, and ~ inverts a mask.
 * #if/#endif select code at compile time, not while the program is running.
 */
#define _GNU_SOURCE
#include "internal.h"

static void invalid_use(void)
{
#if HM_DEBUG
    /* stdio could allocate while the allocator is broken, so use write(2). */
    static const char message[] = "HyperMalloc: invalid pointer or double free\n";
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
    abort();
#endif
}

/* Common allocation decision used by hm_malloc, hm_memalign, and realloc.
 * Zero-byte requests get one requested byte so the result is freeable. */
static void *malloc_locked(size_t requested, size_t alignment)
{
    size_t effective = requested == 0 ? 1 : requested;
    if (effective >= HM_LARGE_THRESHOLD || alignment > HM_ALIGNMENT)
        return allocate_direct(effective, alignment);
    /* Ordinary blocks include their 16-byte header in needed. */
    if (effective > SIZE_MAX - sizeof(Block)) return NULL;
    size_t needed;
    if (!align_size(effective + sizeof(Block), HM_ALIGNMENT, &needed))
        return NULL;
    if (needed < HM_MIN_BLOCK) needed = HM_MIN_BLOCK;
    Block *block = find_fit(needed);
    if (block == NULL) {
        if (add_chunk(needed) == NULL) return NULL;
        block = find_fit(needed);
    }
    if (block == NULL) return NULL;
    return (char *)allocate_from_free(block, needed, effective) + sizeof(Block);
}

/* The caller already found the owning arena and validated block while its
 * mutex is held. Reuse those results: looking up ptr again would repeat the
 * chunk-range scan or direct hash traversal on every free. Registry metadata
 * must be unlinked before its mmap is destroyed. */
static void free_locked(void *ptr, Block *block, DirectMap *direct)
{
    if (direct != NULL) {
        direct_free_locked(ptr, block, direct);
        return;
    }
    account_free(block);
    block->word &= ~(size_t)HM_FLAG_ALLOC;
    merge_and_insert(block);
}

/* Public entry points keep locking and errno handling outside _locked helpers.
 * Successful calls restore the caller's errno; allocation failures use ENOMEM. */
void *hm_malloc(size_t size)
{
    int saved_errno = errno;
    active_heap = choose_home_heap();
    lock_heap();
    void *result = malloc_locked(size, HM_ALIGNMENT);
#if HM_STATS
    ++stats.mallocs;
#endif
    debug_check();
    unlock_heap();
    if (result == NULL) errno = ENOMEM;
    else errno = saved_errno;
    return result;
}

void *hm_memalign(size_t alignment, size_t size)
{
    /* A power of two has only one bit set. Zero and too-small alignments are
     * invalid; alignments below 16 but otherwise valid use the normal path. */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0) {
        errno = EINVAL;
        return NULL;
    }
    if (alignment < HM_ALIGNMENT) alignment = HM_ALIGNMENT;
    int saved_errno = errno;
    active_heap = choose_home_heap();
    lock_heap();
    void *result = malloc_locked(size, alignment);
#if HM_STATS
    ++stats.mallocs;
#endif
    debug_check();
    unlock_heap();
    if (result == NULL) errno = ENOMEM;
    else errno = saved_errno;
    return result;
}

void hm_free(void *ptr)
{
    /* free must preserve errno, including when ptr is NULL. */
    int saved_errno = errno;
    if (ptr != NULL) {
        Block *block = NULL;
        DirectMap *direct = NULL;
        if (lock_owner(ptr, &block, &direct)) {
            if (is_allocated(block)) {
                free_locked(ptr, block, direct);
#if HM_STATS
                ++stats.frees;
#endif
            } else {
                invalid_use();
            }
            debug_check();
            unlock_heap();
        } else {
            invalid_use();
        }
    }
    errno = saved_errno;
}

void *hm_calloc(size_t nmemb, size_t size)
{
    /* Detect multiplication overflow before allocating or zeroing bytes. */
    if (size != 0 && nmemb > SIZE_MAX / size) {
        errno = ENOMEM;
        return NULL;
    }
    size_t bytes = nmemb * size;
    void *result = hm_malloc(bytes);
    if (result != NULL) memset(result, 0, bytes);
    return result;
}

/* Resize while preserving min(old requested, new requested) bytes. An
 * allocation failure leaves the old pointer live. Direct maps can stay in
 * place while their mapped capacity suffices; ordinary blocks can split or
 * absorb a free neighbor. */
void *hm_realloc(void *ptr, size_t size)
{
    if (ptr == NULL) return hm_malloc(size);
    if (size == 0) {
        hm_free(ptr);
        return NULL;
    }
    int saved_errno = errno;
    Block *block = NULL;
    DirectMap *direct = NULL;
    if (!lock_owner(ptr, &block, &direct)) {
        invalid_use();
        errno = EINVAL;
        return NULL;
    }
#if HM_STATS
    ++stats.reallocs;
#endif
    if (!is_allocated(block)) {
        invalid_use();
        unlock_heap();
        errno = EINVAL;
        return NULL;
    }
    size_t old_requested = block->requested;
    size_t old_capacity = block_size(block) - sizeof(Block);
    size_t needed;
    if (size > SIZE_MAX - sizeof(Block) ||
        !align_size(size + sizeof(Block), HM_ALIGNMENT, &needed)) {
        unlock_heap();
        errno = ENOMEM;
        return NULL;
    }
    if (needed < HM_MIN_BLOCK) needed = HM_MIN_BLOCK;
    if (direct != NULL && size <= old_capacity) {
        /* The direct map already owns these bytes. On shrink, unmap complete
         * trailing pages while preserving the descriptor, header, payload,
         * and exact pointer recorded in its hash bucket. munmap may fail;
         * that only prevents trimming, not the valid in-place resize. */
        stats.internal_fragmentation_bytes -= old_capacity - old_requested;
        if (size < old_requested) {
            size_t used = (size_t)((uintptr_t)ptr -
                                   (uintptr_t)direct->mapping) + size;
            size_t keep_bytes;
            if (align_size(used, os_page_size(), &keep_bytes) &&
                keep_bytes < direct->mapping_size) {
                size_t released = direct->mapping_size - keep_bytes;
                if (os_unmap((char *)direct->mapping + keep_bytes,
                           released) == 0) {
                    direct->mapping_size = keep_bytes;
                    block->word = ((size_t)((char *)direct->mapping +
                                           keep_bytes - (char *)block) &
                                   ~(size_t)(HM_ALIGNMENT - 1)) |
                                  HM_FLAG_ALLOC | HM_FLAG_PREV_ALLOC |
                                  HM_FLAG_MMAP;
                    stats.current_heap_bytes -= released;
                    global_sub_mapping(released);
                }
            }
        }
        if (size >= old_requested) global_add_live(size - old_requested);
        else global_sub_live(old_requested - size);
        stats.current_live_bytes = stats.current_live_bytes - old_requested +
                                   size;
        if (stats.current_live_bytes > stats.peak_live_bytes)
            stats.peak_live_bytes = stats.current_live_bytes;
        block->requested = size;
        stats.internal_fragmentation_bytes +=
            block_size(block) - sizeof(Block) - size;
        debug_check();
        unlock_heap();
        errno = saved_errno;
        return ptr;
    }
    if (direct == NULL && size < HM_LARGE_THRESHOLD) {
        /* Case 1: the current ordinary block already has enough capacity.
         * Split a viable tail so future allocations can reuse it. */
        if (needed <= block_size(block)) {
            size_t original = block_size(block);
            if (original - needed >= HM_MIN_BLOCK) {
                block->word = needed | (block->word & HM_FLAG_PREV_ALLOC) |
                              HM_FLAG_ALLOC;
                Block *tail = next_block(block);
                tail->requested = 0;
                tail->word = (original - needed) | HM_FLAG_PREV_ALLOC;
                write_footer(tail);
                next_block(tail)->word &= ~(size_t)HM_FLAG_PREV_ALLOC;
                merge_and_insert(tail);
#if HM_STATS
                ++stats.splits;
#endif
            }
            stats.current_live_bytes -= old_requested;
            stats.current_live_bytes += size;
            if (size >= old_requested) global_add_live(size - old_requested);
            else global_sub_live(old_requested - size);
            stats.internal_fragmentation_bytes -= old_capacity - old_requested;
            block->requested = size;
            stats.internal_fragmentation_bytes +=
                block_size(block) - sizeof(Block) - size;
            if (stats.current_live_bytes > stats.peak_live_bytes)
                stats.peak_live_bytes = stats.current_live_bytes;
            debug_check();
            unlock_heap();
            errno = saved_errno;
            return ptr;
        }
        /* Case 2: the next physical block is free and can be consumed.
         * This grows in place, so the caller's pointer does not change. */
        Block *next = next_block(block);
        if (!is_allocated(next) && block_size(block) + block_size(next) >=
                                       needed) {
            remove_free(next);
            size_t joined = block_size(block) + block_size(next);
            block->word = joined | (block->word & HM_FLAG_PREV_ALLOC) |
                          HM_FLAG_ALLOC;
            next_block(block)->word |= HM_FLAG_PREV_ALLOC;
#if HM_STATS
            ++stats.coalesces;
#endif
            if (joined - needed >= HM_MIN_BLOCK) {
                block->word = needed | (block->word & HM_FLAG_PREV_ALLOC) |
                              HM_FLAG_ALLOC;
                Block *tail = next_block(block);
                tail->requested = 0;
                tail->word = (joined - needed) | HM_FLAG_PREV_ALLOC;
                write_footer(tail);
                next_block(tail)->word &= ~(size_t)HM_FLAG_PREV_ALLOC;
                insert_free(tail);
#if HM_STATS
                ++stats.splits;
#endif
            }
            stats.current_live_bytes -= old_requested;
            stats.current_live_bytes += size;
            if (size >= old_requested) global_add_live(size - old_requested);
            else global_sub_live(old_requested - size);
            stats.internal_fragmentation_bytes -= old_capacity - old_requested;
            block->requested = size;
            stats.internal_fragmentation_bytes +=
                block_size(block) - sizeof(Block) - size;
            if (stats.current_live_bytes > stats.peak_live_bytes)
                stats.peak_live_bytes = stats.current_live_bytes;
            debug_check();
            unlock_heap();
            errno = saved_errno;
            return ptr;
        }
    }
    /* Case 3: move. Keep a direct allocation's requested alignment, copy
     * only bytes that were part of the old request, then free the old block. */
    size_t alignment = direct != NULL ? direct->alignment : HM_ALIGNMENT;
    void *replacement = malloc_locked(size, alignment);
    if (replacement == NULL) {
        unlock_heap();
        errno = ENOMEM;
        return NULL;
    }
    memcpy(replacement, ptr, old_requested < size ? old_requested : size);
    free_locked(ptr, block, direct);
    debug_check();
    unlock_heap();
    errno = saved_errno;
    return replacement;
}

/* Capacity is block size minus its header; it may exceed requested bytes. */
size_t hm_usable_size(void *ptr)
{
    if (ptr == NULL) return 0;
    Block *block = NULL;
    if (!lock_owner(ptr, &block, NULL)) return 0;
    size_t result = is_allocated(block) ? block_size(block) - sizeof(Block) : 0;
    unlock_heap();
    return result;
}
