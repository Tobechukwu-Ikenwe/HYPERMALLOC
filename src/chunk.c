#include "internal.h"

/* Create a shared region, normally 256 KiB. The layout is:
 * [Chunk:32][allocated prologue:16][free blocks...][epilogue:16].
 * The sentinels keep neighbor checks inside the mapping. The requested
 * block may require a larger-than-usual chunk, hence the needed argument. */
Block *add_chunk(size_t needed)
{
    size_t bytes;
    if (needed > SIZE_MAX - sizeof(Chunk) - 2 * sizeof(Block)) return NULL;
    bytes = needed + sizeof(Chunk) + 2 * sizeof(Block);
    if (bytes < HM_CHUNK_BYTES) bytes = HM_CHUNK_BYTES;
    if (!align_size(bytes, HM_ALIGNMENT, &bytes)) return NULL;
    void *mapping = os_map(bytes);
    if (mapping == NULL) return NULL;

    Chunk *chunk = mapping;
    chunk->mapping_size = bytes;
    chunk->next = chunks;
    chunks = chunk;
    Block *prologue = (Block *)((char *)mapping + sizeof(Chunk));
    prologue->requested = 0;
    prologue->word = sizeof(Block) | HM_FLAG_ALLOC | HM_FLAG_PREV_ALLOC;
    chunk->first = (Block *)((char *)prologue + sizeof(Block));
    chunk->epilogue = (Block *)((char *)mapping + bytes - sizeof(Block));
    Block *first = chunk->first;
    /* Start with one free block spanning all ordinary block space. Its
     * predecessor is the allocated prologue; its footer enables coalescing. */
    first->requested = 0;
    first->word = (size_t)((char *)chunk->epilogue - (char *)first) |
                  HM_FLAG_PREV_ALLOC;
    write_footer(first);
    chunk->epilogue->requested = 0;
    chunk->epilogue->word = HM_FLAG_ALLOC;
    insert_free(first);
    account_mapping_add(bytes);
    return first;
}

/* Consume a free block chosen by find_fit. Split only when the remainder can
 * itself hold a header, two list links, and a footer (HM_MIN_BLOCK). */
Block *allocate_from_free(Block *block, size_t needed, size_t requested)
{
    size_t original = block_size(block);
    size_t prev_flag = block->word & HM_FLAG_PREV_ALLOC;
    remove_free(block);
    if (original - needed >= HM_MIN_BLOCK) {
        block->word = needed | prev_flag | HM_FLAG_ALLOC;
        Block *tail = next_block(block);
        tail->requested = 0;
        tail->word = (original - needed) | HM_FLAG_PREV_ALLOC;
        write_footer(tail);
        /* The block after tail (possibly the epilogue) now has a free
         * predecessor, so its PREV_ALLOC bit must be cleared. */
        next_block(tail)->word &= ~(size_t)HM_FLAG_PREV_ALLOC;
        insert_free(tail);
#if HM_STATS
        ++stats.splits;
#endif
    } else {
        /* Giving the caller the whole block avoids an unusable tiny tail. */
        block->word = original | prev_flag | HM_FLAG_ALLOC;
        next_block(block)->word |= HM_FLAG_PREV_ALLOC;
    }
    block->requested = requested;
    account_alloc(block);
    return block;
}

/* Ordinary payloads have their Block header immediately before the pointer.
 * Scan known chunks first so a random pointer is not dereferenced blindly.
 * A forged aligned interior pointer can still mimic metadata: invalid frees
 * remain best-effort detection, as required by the public contract. */
Block *lookup_chunk_block(void *ptr)
{
    uintptr_t address = (uintptr_t)ptr;
    if ((address & (HM_ALIGNMENT - 1)) != 0) return NULL;
    for (Chunk *chunk = chunks; chunk != NULL; chunk = chunk->next) {
        if (address < (uintptr_t)chunk->first + sizeof(Block) ||
            address >= (uintptr_t)chunk->epilogue) continue;
        Block *candidate = (Block *)(address - sizeof(Block));
        if ((uintptr_t)candidate < (uintptr_t)chunk->first ||
            block_size(candidate) < HM_MIN_BLOCK ||
            block_size(candidate) >
                (size_t)((char *)chunk->epilogue - (char *)candidate))
            return NULL;
        if (candidate->requested > block_size(candidate) - sizeof(Block))
            return NULL;
        Block *next = next_block(candidate);
        if (!!(next->word & HM_FLAG_PREV_ALLOC) != is_allocated(candidate))
            return NULL;
        return candidate;
    }
    return NULL;
}

/* Coalesce in physical address order before putting the result on a size
 * class list. Free-list prev/next links are NOT physical neighbors. */
void merge_and_insert(Block *block)
{
    size_t total = block_size(block);
    size_t prev_flag = block->word & HM_FLAG_PREV_ALLOC;
    if (prev_flag == 0) {
        /* Only a free predecessor has a footer. Its last word is immediately
         * before this block and tells us how far backward to step. */
        size_t previous_word = *(size_t *)((char *)block - sizeof(size_t));
        size_t previous_size = previous_word & ~(size_t)(HM_ALIGNMENT - 1);
        Block *previous = (Block *)((char *)block - previous_size);
        remove_free(previous);
        block = previous;
        total += previous_size;
        prev_flag = block->word & HM_FLAG_PREV_ALLOC;
#if HM_STATS
        ++stats.coalesces;
#endif
    }
    Block *next = (Block *)((char *)block + total);
    if (!is_allocated(next)) {
        remove_free(next);
        total += block_size(next);
#if HM_STATS
        ++stats.coalesces;
#endif
    }
    block->requested = 0;
    block->word = total | prev_flag;
    write_footer(block);
    /* The following block now has a free physical predecessor. */
    next_block(block)->word &= ~(size_t)HM_FLAG_PREV_ALLOC;

    /* Keep one fully free chunk per arena for reuse, release further empty
     * chunks in the same arena.
     * Confirm both chunk boundaries before munmap; an internal free block
     * must never cause a live allocation's mapping to be released. */
    if (total >= HM_CHUNK_BYTES - sizeof(Chunk) - 2 * sizeof(Block)) {
        Chunk **owner = &chunks;
        while (*owner != NULL && (*owner)->first != block)
            owner = &(*owner)->next;
        if (*owner != NULL && next_block(block) == (*owner)->epilogue) {
            for (Chunk *other = chunks; other != NULL; other = other->next) {
                if (other != *owner && !is_allocated(other->first) &&
                    next_block(other->first) == other->epilogue) {
                    Chunk *released = *owner;
                    size_t bytes = released->mapping_size;
                    *owner = released->next;
                    stats.current_heap_bytes -= bytes;
                    global_sub_mapping(bytes);
                    (void)os_unmap(released, bytes);
                    return;
                }
            }
        }
    }
    insert_free(block);
}

