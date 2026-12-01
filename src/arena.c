#include "internal.h"

/* Explicit static mutex initialization works before constructors and before
 * main(), which matters when this allocator is preloaded. */
HeapState heaps[HM_ARENA_CAPACITY] = {
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
    {.mutex = PTHREAD_MUTEX_INITIALIZER},
};
static atomic_uint next_home; /* round-robin arena assignment for new threads */
static _Thread_local HeapState *home_heap; /* this thread's allocation arena */
_Thread_local HeapState *active_heap; /* arena used by current operation */

HeapState *choose_home_heap(void)
{
    if (home_heap == NULL) {
        unsigned index = atomic_fetch_add_explicit(&next_home, 1,
                                                    memory_order_relaxed);
        home_heap = &heaps[index % HM_ACTIVE_ARENAS];
    }
    return home_heap;
}

void lock_all_heaps(void)
{
    for (size_t i = 0; i < HM_ACTIVE_ARENAS; ++i)
        (void)pthread_mutex_lock(&heaps[i].mutex);
}

void unlock_all_heaps(void)
{
    for (size_t i = HM_ACTIVE_ARENAS; i > 0; --i)
        (void)pthread_mutex_unlock(&heaps[i - 1].mutex);
}

/* active_heap must be selected before these are called. */
void lock_heap(void)
{
    (void)pthread_mutex_lock(&heap_mutex);
}

void unlock_heap(void)
{
    (void)pthread_mutex_unlock(&heap_mutex);
}

/* Lock every arena before fork so the child cannot inherit an arena mutex
 * held by a thread that does not survive the fork. */
__attribute__((constructor)) static void register_fork_handlers(void)
{
    (void)pthread_atfork(lock_all_heaps, unlock_all_heaps, unlock_all_heaps);
}

