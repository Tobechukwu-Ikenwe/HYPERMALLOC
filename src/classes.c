#include "internal.h"

/* Classes 0..13 cover 48..256 in 16-byte steps, which keeps small-block
 * searches narrow. Larger classes cover quarters of each doubling range;
 * class 63 catches anything beyond the represented ranges. */
size_t size_class(size_t size)
{
    if (size <= 256) {
        if (size <= HM_MIN_BLOCK) return 0;
        return ((size - 1) / HM_ALIGNMENT) - 2;
    }
    size_t index = 14;
    size_t base = 256;
    while (base <= SIZE_MAX / 2) {
        size_t step = base / 4;
        for (size_t quarter = 1; quarter <= 4; ++quarter) {
            if (size <= base + quarter * step) return index;
            if (index == HM_CLASS_COUNT - 1) return index;
            ++index;
        }
        base *= 2;
    }
    return HM_CLASS_COUNT - 1;
}

/* LIFO insertion is cheap: only the list head and its old first node change.
 * A bitmap bit means find_fit need not visit an empty class. */
void insert_free(Block *block)
{
    size_t cls = size_class(block_size(block));
    FreeLinks *item = links(block);
    item->prev = NULL;
    item->next = free_lists[cls];
    if (item->next != NULL) links(item->next)->prev = block;
    free_lists[cls] = block;
    free_bitmap |= UINT64_C(1) << cls;
}

/* The block itself contains both list links, so removal needs no list scan.
 * This is important when free must unlink neighboring blocks to coalesce. */
void remove_free(Block *block)
{
    size_t cls = size_class(block_size(block));
    FreeLinks *item = links(block);
    if (item->prev != NULL) links(item->prev)->next = item->next;
    else free_lists[cls] = item->next;
    if (item->next != NULL) links(item->next)->prev = item->prev;
    if (free_lists[cls] == NULL) free_bitmap &= ~(UINT64_C(1) << cls);
    item->prev = NULL;
    item->next = NULL;
}

/* Look only at this size class and larger ones. ctzll finds the index of the
 * lowest set bit, i.e. the next nonempty eligible class. Scan its nodes for
 * the first actual fit because one class can contain several block sizes. */
Block *find_fit(size_t needed)
{
    size_t cls = size_class(needed);
    uint64_t candidates = free_bitmap & (UINT64_MAX << cls);
    while (candidates != 0) {
        size_t selected = (size_t)__builtin_ctzll(candidates);
        for (Block *block = free_lists[selected]; block != NULL;
             block = links(block)->next) {
#if HM_STATS
            ++stats.search_steps;
#endif
            if (block_size(block) >= needed) return block;
        }
        candidates &= candidates - 1;
    }
    return NULL;
}

