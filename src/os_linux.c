#include "internal.h"

/* Keep raw Linux virtual-memory operations out of allocation policy. */
void *os_map(size_t bytes)
{
    void *mapping = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return mapping == MAP_FAILED ? NULL : mapping;
}

int os_unmap(void *mapping, size_t bytes)
{
    return munmap(mapping, bytes);
}

size_t os_page_size(void)
{
    return (size_t)getpagesize();
}
