#ifndef SWANOS_MM_HEAP_H
#define SWANOS_MM_HEAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Kernel heap virtual region (above PMM_MAX_PHYS_ADDR, below VMM test VA) */
#define HEAP_BASE          0x0000002000000000ULL
#define HEAP_INITIAL_PAGES 64ULL
#define HEAP_MAX_SIZE      (64ULL * 1024ULL * 1024ULL)
#define HEAP_ALIGN         16ULL

typedef struct {
    uint64_t base;
    uint64_t mapped_bytes;
    uint64_t used_bytes;
    uint64_t free_bytes;
    uint64_t block_count;
    uint64_t active_allocs;
} heap_stats_t;

int   heap_init(void);
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t size);
void *krealloc(void *ptr, size_t new_size);
void  kfree(void *ptr);
void  heap_get_stats(heap_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_MM_HEAP_H */
