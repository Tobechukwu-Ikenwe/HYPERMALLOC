#include "internal.h"

/* A direct map is indexed by its exact returned payload pointer. Drop the
 * always-zero 16-byte alignment bits, mix address bits, then mask to 1024
 * buckets. Collisions form short hash_next chains and are checked exactly. */
static size_t direct_bucket(const void *payload)
{
    uintptr_t value = (uintptr_t)payload >> 4;
    value ^= value >> 17;
    value ^= value >> 9;
    return (size_t)(value & (HM_DIRECT_BUCKETS - 1));
}

/* One mmap per large or specially aligned request. Unlike a shared chunk,
 * this region can be returned to Linux as soon as its one allocation dies.
 * alignment - 1 reserves enough slack to position the payload correctly. */
void *allocate_direct(size_t requested, size_t alignment)
{
    size_t effective = requested == 0 ? 1 : requested;
    size_t prefix = sizeof(DirectMap) + sizeof(Block);
    if (effective > SIZE_MAX - prefix ||
        effective + prefix > SIZE_MAX - (alignment - 1)) return NULL;
    size_t bytes;
    if (!align_size(effective + prefix + alignment - 1,
                    os_page_size(), &bytes))
        return NULL;
    void *mapping = os_map(bytes);
    if (mapping == NULL) return NULL;
    DirectMap *item = mapping;
    /* Keep the Block header immediately before the aligned user pointer;
     * the DirectMap descriptor remains at the original mmap address. */
    uintptr_t start = (uintptr_t)mapping + prefix;
    uintptr_t aligned = (start + alignment - 1) & ~(uintptr_t)(alignment - 1);
    Block *block = (Block *)(aligned - sizeof(Block));
    size_t block_bytes = ((uintptr_t)mapping + bytes - (uintptr_t)block) &
                         ~(size_t)(HM_ALIGNMENT - 1);
    block->requested = effective;
    block->word = block_bytes | HM_FLAG_ALLOC | HM_FLAG_PREV_ALLOC | HM_FLAG_MMAP;
    item->mapping = mapping;
    item->mapping_size = bytes;
    item->payload = (void *)aligned;
    item->alignment = alignment;
    item->prev = NULL;
    /* The full doubly linked registry is for checker walks and O(1) unlink.
     * The hash bucket gives quick exact-payload lookup during free/realloc. */
    item->next = direct_maps;
    if (direct_maps != NULL) direct_maps->prev = item;
    direct_maps = item;
    size_t bucket = direct_bucket(item->payload);
    item->hash_next = direct_buckets[bucket];
    direct_buckets[bucket] = item;
    account_mapping_add(bytes);
    account_alloc(block);
    return item->payload;
}

/* Hash lookup still requires equality: sharing a bucket does not imply two
 * pointers identify the same allocation. previous receives the registry
 * predecessor when the free path needs to unlink that item. */
DirectMap *lookup_direct(void *ptr, DirectMap **previous)
{
    for (DirectMap *item = direct_buckets[direct_bucket(ptr)]; item != NULL;
         item = item->hash_next) {
        if (item->payload == ptr) {
            if (previous != NULL) *previous = item->prev;
            return item;
        }
    }
    return NULL;
}

/* Unlink both direct registries before releasing the mapping. */
void direct_free_locked(void *ptr, Block *block, DirectMap *direct)
{
    account_free(block);
    size_t bucket = direct_bucket(ptr);
    DirectMap **link = &direct_buckets[bucket];
    /* link points at whichever pointer currently names direct: either
     * the bucket head or a preceding entry's hash_next. */
    while (*link != direct) link = &(*link)->hash_next;
    *link = direct->hash_next;
    DirectMap *previous = direct->prev;
    if (previous != NULL) previous->next = direct->next;
    else direct_maps = direct->next;
    if (direct->next != NULL) direct->next->prev = previous;
    stats.current_heap_bytes -= direct->mapping_size;
    global_sub_mapping(direct->mapping_size);
    (void)os_unmap(direct->mapping, direct->mapping_size);
}
