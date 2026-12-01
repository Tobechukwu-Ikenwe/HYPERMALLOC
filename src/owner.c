#include "internal.h"

/* Same-thread frees usually find the pointer in the caller's home arena.
 * Cross-thread frees probe other arenas in a fixed cyclic order. Return with
 * the owning arena locked and active_heap set, or return 0 with no lock held. */
int lock_owner(void *ptr, Block **block_out, DirectMap **direct_out)
{
    size_t home = (size_t)(choose_home_heap() - heaps);
    for (size_t offset = 0; offset < HM_ACTIVE_ARENAS; ++offset) {
        active_heap = &heaps[(home + offset) % HM_ACTIVE_ARENAS];
        lock_heap();
        DirectMap *direct = lookup_direct(ptr, NULL);
        Block *block = direct != NULL ?
            (Block *)((char *)ptr - sizeof(Block)) : lookup_chunk_block(ptr);
        if (block != NULL) {
            if (block_out != NULL) *block_out = block;
            if (direct_out != NULL) *direct_out = direct;
            return 1;
        }
        unlock_heap();
    }
    return 0;
}

