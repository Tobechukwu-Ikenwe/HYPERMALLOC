#ifndef HYPERMALLOC_INTERNAL_H
#define HYPERMALLOC_INTERNAL_H
#define _GNU_SOURCE
#include "hypermalloc.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef HM_DEBUG
#define HM_DEBUG 0
#endif
#ifndef HM_STATS
#define HM_STATS 1
#endif
#ifndef HM_DEBUG_STRIDE
#define HM_DEBUG_STRIDE 1
#endif

/* Private declarations. Every shared helper is called with active_heap's
 * mutex held unless its contract below says otherwise. This file is not
 * installed. Hidden visibility keeps private helpers out of the preload ABI. */
#define HM_INTERNAL __attribute__((visibility("hidden")))

/* Block sizes are multiples of 16, leaving the low four bits of word free
 * for flags. For a 96-byte live block with a live predecessor, word is
 * 96 | 1 | 2 = 99; block_size masks off the flags to recover 96. Bit 1
 * avoids reading a footer when the predecessor is allocated and has none.
 * A free block needs 16 header + 16 links + 8 footer = 40 bytes, rounded to
 * 48 for alignment. These values are layout/policy choices, not OS page sizes. */
enum {
    HM_ALIGNMENT = 16,          /* malloc-compatible payload alignment */
    HM_MIN_BLOCK = 48,          /* header + two free links + footer, rounded */
    HM_CHUNK_BYTES = 256 * 1024, /* usual shared mmap region size */
    HM_LARGE_THRESHOLD = 128 * 1024, /* direct-map at half a usual chunk */
    HM_CLASS_COUNT = 64,        /* one class per bit of free_bitmap */
    HM_DIRECT_BUCKETS = 1024,   /* power of two for masked hash indices */
    HM_ARENA_CAPACITY = 8,      /* measured eight-thread default and maximum */
    HM_FLAG_ALLOC = 1,          /* bit 0: this block is live */
    HM_FLAG_PREV_ALLOC = 2,     /* bit 1: physical predecessor is live */
    HM_FLAG_MMAP = 4            /* bit 2: block belongs to a direct map */
};

#ifndef HM_ACTIVE_ARENAS
#define HM_ACTIVE_ARENAS HM_ARENA_CAPACITY
#endif
_Static_assert(HM_ACTIVE_ARENAS >= 1 && HM_ACTIVE_ARENAS <= HM_ARENA_CAPACITY,
               "HM_ACTIVE_ARENAS must be between 1 and 8");

/* A block begins with this header; its payload starts at
 * (char *)block + sizeof(Block). Casting to char * makes the addition count
 * bytes rather than whole Block objects.
 * Free blocks also have FreeLinks in the payload and a footer at their end. */
typedef struct Block {
    size_t requested; /* caller's bytes (one for size zero); zero when free */
    size_t word;      /* total block bytes (header included) OR-ed with flags */
} Block;

/* These live in a free block's former payload, not in a separate allocation.
 * They link blocks in the same size class, not physical neighbors in a chunk.
 * Two links permit unlinking a known block without searching its list. */
typedef struct FreeLinks {
    Block *prev; /* preceding free-list node, or NULL for the list head */
    Block *next; /* following free-list node, or NULL for the list tail */
} FreeLinks;

/* A chunk is one shared mmap region. The descriptor sits at its beginning;
 * ordinary blocks occupy the span from first to (but not including) epilogue. */
typedef struct Chunk {
    struct Chunk *next; /* next chunk in registry, not adjacent in memory */
    size_t mapping_size; /* total mmap bytes; also used for munmap */
    Block *first;        /* first ordinary block, after the prologue */
    Block *epilogue;     /* allocated size-zero end marker, after all blocks */
} Chunk;

/* Fail compilation if the C implementation cannot support this layout.
 * sizeof measures bytes; _Alignof gives the alignment a type requires. */
_Static_assert(sizeof(void *) == 8, "HyperMalloc requires a 64-bit ABI");
_Static_assert(sizeof(Block) == 16, "unexpected block header layout");
_Static_assert(sizeof(Chunk) == 32, "unexpected chunk layout");
_Static_assert(_Alignof(max_align_t) <= HM_ALIGNMENT,
               "malloc alignment exceeds allocator alignment");

/* One independently mapped allocation. This descriptor lives at mapping.
 * payload may be farther in, after the descriptor, padding, and Block header. */
typedef struct DirectMap {
    struct DirectMap *next; /* next entry in the full direct-map registry */
    struct DirectMap *prev; /* previous registry entry for constant-time unlink */
    struct DirectMap *hash_next; /* next entry sharing a lookup bucket */
    void *mapping;      /* original mmap address passed later to munmap */
    size_t mapping_size;/* full page-rounded mmap length */
    void *payload;      /* aligned pointer returned to the caller */
    size_t alignment;   /* alignment to preserve if realloc moves the data */
} DirectMap;

/* A checker error is collected without allocating memory for a report. */
typedef struct CheckFailure {
    int code;            /* which invariant failed; zero means no failure */
    const void *address; /* metadata address relevant to that failure */
    size_t expected;     /* expected value, printed in hexadecimal */
    size_t actual;       /* observed value, printed in hexadecimal */
} CheckFailure;

/* Each arena owns its chunks, direct maps, free lists, and accounting. Its
 * mutex protects all of them. Threads select a home arena once, while free
 * and realloc locate the arena that actually owns a pointer. */
typedef struct HeapState {
    Chunk *chunks; /* shared chunk mappings owned by this arena */
    DirectMap *direct_maps; /* its full direct-map registry */
    DirectMap *direct_buckets[HM_DIRECT_BUCKETS]; /* exact pointer lookup */
    Block *free_lists[HM_CLASS_COUNT]; /* reusable blocks by size class */
    uint64_t free_bitmap; /* nonempty free-list classes */
    hm_stats counters; /* this arena's memory accounting and operation counts */
#if HM_DEBUG
    uint64_t debug_operations; /* operations since this arena's debug checks */
#endif
    pthread_mutex_t mutex; /* serializes changes within this arena */
} HeapState;

/* Existing helpers operate on the arena selected by the public entry point.
 * active_heap is thread-local, so another thread cannot change this choice. */
#define chunks (active_heap->chunks)
#define direct_maps (active_heap->direct_maps)
#define direct_buckets (active_heap->direct_buckets)
#define free_lists (active_heap->free_lists)
#define free_bitmap (active_heap->free_bitmap)
#define stats (active_heap->counters)
#if HM_DEBUG
#define debug_operations (active_heap->debug_operations)
#endif
#define heap_mutex (active_heap->mutex)

/* The lower four bits are flags; a 16-byte multiple has zeros there. */
static inline size_t block_size(const Block *block)
{
    return block->word & ~(size_t)(HM_ALIGNMENT - 1);
}

static inline int is_allocated(const Block *block)
{
    return (block->word & HM_FLAG_ALLOC) != 0;
}

/* Advance in physical address order, unrelated to FreeLinks.next. */
static inline Block *next_block(const Block *block)
{
    return (Block *)((char *)block + block_size(block));
}

/* A free block's payload is safe to reuse for list pointers. */
static inline FreeLinks *links(Block *block)
{
    return (FreeLinks *)((char *)block + sizeof(Block));
}

/* Only free blocks need a footer. If the next block says its predecessor is
 * free, this footer supplies that predecessor's size for O(1) coalescing. */
static inline void write_footer(Block *block)
{
    *(size_t *)((char *)block + block_size(block) - sizeof(size_t)) = block->word;
}

/* Round up a byte count to a power-of-two boundary; reject overflow before
 * adding alignment - 1. Return 1 on success, 0 on overflow. */
static inline int align_size(size_t value, size_t alignment, size_t *out)
{
    if (value > SIZE_MAX - (alignment - 1)) return 0;
    *out = (value + alignment - 1) & ~(alignment - 1);
    return 1;
}


HM_INTERNAL extern HeapState heaps[HM_ARENA_CAPACITY];
HM_INTERNAL extern _Thread_local HeapState *active_heap;
HM_INTERNAL extern atomic_size_t global_live_bytes;
HM_INTERNAL extern atomic_size_t global_heap_bytes;
HM_INTERNAL extern atomic_size_t global_peak_live_bytes;
HM_INTERNAL extern atomic_size_t global_peak_heap_bytes;

/* Arena selection and locks. lock_owner returns with the owner locked. */
HM_INTERNAL HeapState *choose_home_heap(void);
HM_INTERNAL void lock_all_heaps(void);
HM_INTERNAL void unlock_all_heaps(void);
HM_INTERNAL void lock_heap(void);
HM_INTERNAL void unlock_heap(void);
HM_INTERNAL int lock_owner(void *ptr, Block **block_out, DirectMap **direct_out);

/* Ordinary blocks and size-class lists; caller holds active_heap's lock. */
HM_INTERNAL size_t size_class(size_t size);
HM_INTERNAL void insert_free(Block *block);
HM_INTERNAL void remove_free(Block *block);
HM_INTERNAL Block *find_fit(size_t needed);
HM_INTERNAL Block *add_chunk(size_t needed);
HM_INTERNAL Block *allocate_from_free(Block *block, size_t needed, size_t requested);
HM_INTERNAL Block *lookup_chunk_block(void *ptr);
HM_INTERNAL void merge_and_insert(Block *block);

/* Direct mappings; caller holds active_heap's lock. */
HM_INTERNAL void *allocate_direct(size_t requested, size_t alignment);
HM_INTERNAL DirectMap *lookup_direct(void *ptr, DirectMap **previous);
HM_INTERNAL void direct_free_locked(void *ptr, Block *block, DirectMap *direct);

/* Mapping and accounting. Map returns NULL on failure. */
HM_INTERNAL void *os_map(size_t bytes);
HM_INTERNAL int os_unmap(void *mapping, size_t bytes);
HM_INTERNAL size_t os_page_size(void);
HM_INTERNAL void global_add_live(size_t bytes);
HM_INTERNAL void global_sub_live(size_t bytes);
HM_INTERNAL void global_sub_mapping(size_t bytes);
HM_INTERNAL void account_mapping_add(size_t bytes);
HM_INTERNAL void account_alloc(Block *block);
HM_INTERNAL void account_free(Block *block);

/* Debug checks require active_heap's lock; public checks lock every arena. */
HM_INTERNAL void debug_check(void);

#endif
