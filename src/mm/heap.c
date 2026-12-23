#include "mm/heap.h"
#include "kernel/swanos.h"

#define HEAP_BLOCK_MAGIC 0x4B4C4253U /* "SBLK" */
#define HEAP_GROW_MIN    (64ULL * 1024ULL)

/* Freestanding memory helpers provided by src/kernel/runtime.c */
void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);

typedef struct heap_block {
    size_t             size;    /* Payload size in bytes (multiple of 16) */
    uint32_t           magic;   /* HEAP_BLOCK_MAGIC */
    uint32_t           is_free; /* 1 = free, 0 = allocated */
    struct heap_block *next;
    struct heap_block *prev;
} heap_block_t;

_Static_assert(sizeof(heap_block_t) == 32, "heap_block_t must be 32 bytes");
_Static_assert((sizeof(heap_block_t) % HEAP_ALIGN) == 0,
               "heap_block_t must preserve 16-byte payload alignment");

static int           g_initialized   = 0;
static heap_block_t *g_head          = NULL;
static heap_block_t *g_tail          = NULL;
static uint64_t      g_mapped_bytes  = 0;
static uint64_t      g_used_bytes    = 0;
static uint64_t      g_free_bytes    = 0;
static uint64_t      g_block_count   = 0;
static uint64_t      g_active_allocs = 0;

static int align_up_16(size_t value, size_t *out) {
    if (value > SIZE_MAX - (size_t)(HEAP_ALIGN - 1)) {
        return 0;
    }
    *out = (value + (size_t)(HEAP_ALIGN - 1)) & ~(size_t)(HEAP_ALIGN - 1);
    return 1;
}

static int align_up_page(uint64_t value, uint64_t *out) {
    if (value > UINT64_MAX - (SWANOS_PAGE_SIZE - 1)) {
        return 0;
    }
    *out = (value + (SWANOS_PAGE_SIZE - 1)) & ~(SWANOS_PAGE_SIZE - 1);
    return 1;
}

/* Maps page_count new 4 KiB pages starting at start_virt. Rolls back on failure. */
static int map_heap_pages(uint64_t start_virt, uint64_t page_count) {
    uint64_t mapped = 0;

    while (mapped < page_count) {
        uint64_t virt = start_virt + mapped * SWANOS_PAGE_SIZE;
        uint64_t phys = pmm_alloc_page();
        if (phys == 0) {
            break;
        }
        if (!vmm_map_page(virt, phys, VMM_PTE_PRESENT | VMM_PTE_WRITABLE)) {
            pmm_free_page(phys);
            break;
        }
        mapped++;
    }

    if (mapped == page_count) {
        return 1;
    }

    while (mapped > 0) {
        mapped--;
        uint64_t virt = start_virt + mapped * SWANOS_PAGE_SIZE;
        uint64_t phys = vmm_virt_to_phys(virt);
        vmm_unmap_page(virt);
        if (phys != 0) {
            pmm_free_page(phys);
        }
    }
    return 0;
}

static void coalesce_with_next(heap_block_t *blk) {
    if (blk == NULL || !blk->is_free) {
        return;
    }
    heap_block_t *next = blk->next;
    if (next == NULL || !next->is_free) {
        return;
    }

    blk->size += sizeof(heap_block_t) + next->size;
    blk->next = next->next;
    if (next->next != NULL) {
        next->next->prev = blk;
    } else {
        g_tail = blk;
    }
    next->magic = 0;

    g_free_bytes += sizeof(heap_block_t);
    g_block_count -= 1;
}

/* Splits blk at req bytes if enough room remains for a new header + 16B payload. */
static heap_block_t *split_block(heap_block_t *blk, size_t req) {
    const size_t min_split = sizeof(heap_block_t) + (size_t)HEAP_ALIGN;
    if (blk->size < req || (blk->size - req) < min_split) {
        return NULL;
    }

    heap_block_t *rem = (heap_block_t *)((uint8_t *)(blk + 1) + req);
    rem->size = blk->size - req - sizeof(heap_block_t);
    rem->magic = HEAP_BLOCK_MAGIC;
    rem->is_free = 1;
    rem->prev = blk;
    rem->next = blk->next;

    if (blk->next != NULL) {
        blk->next->prev = rem;
    } else {
        g_tail = rem;
    }
    blk->next = rem;
    blk->size = req;

    if (blk->is_free) {
        g_free_bytes -= sizeof(heap_block_t);
    } else {
        g_used_bytes -= rem->size + sizeof(heap_block_t);
        g_free_bytes += rem->size;
    }
    g_block_count += 1;
    return rem;
}

static heap_block_t *validate_block(void *ptr) {
    if (!g_initialized || ptr == NULL) {
        return NULL;
    }

    uint64_t addr = (uint64_t)(uintptr_t)ptr;
    if ((addr & (HEAP_ALIGN - 1)) != 0) {
        return NULL;
    }
    if (addr < HEAP_BASE + sizeof(heap_block_t)) {
        return NULL;
    }

    uint64_t heap_end = HEAP_BASE + g_mapped_bytes;
    if (addr >= heap_end) {
        return NULL;
    }

    heap_block_t *blk = ((heap_block_t *)ptr) - 1;
    if (blk->magic != HEAP_BLOCK_MAGIC || blk->is_free != 0) {
        return NULL;
    }
    if ((blk->size & (size_t)(HEAP_ALIGN - 1)) != 0 || blk->size == 0) {
        return NULL;
    }
    if ((uint64_t)blk->size > heap_end - addr) {
        return NULL;
    }

    if (blk == g_head) {
        if (blk->prev != NULL) {
            return NULL;
        }
    } else if (blk->prev == NULL || blk->prev->next != blk) {
        return NULL;
    }

    if (blk == g_tail) {
        if (blk->next != NULL) {
            return NULL;
        }
    } else if (blk->next == NULL || blk->next->prev != blk) {
        return NULL;
    }

    return blk;
}

static int heap_grow(size_t needed_payload) {
    if (g_mapped_bytes >= HEAP_MAX_SIZE) {
        return 0;
    }
    uint64_t remaining = HEAP_MAX_SIZE - g_mapped_bytes;
    if (remaining < SWANOS_PAGE_SIZE) {
        return 0;
    }

    uint64_t req = (uint64_t)needed_payload;
    if (req > UINT64_MAX - sizeof(heap_block_t)) {
        return 0;
    }
    uint64_t req_with_hdr = req + sizeof(heap_block_t);

    uint64_t grow_bytes = 0;
    if (!align_up_page(req_with_hdr, &grow_bytes)) {
        return 0;
    }
    if (grow_bytes < HEAP_GROW_MIN) {
        grow_bytes = HEAP_GROW_MIN;
    }

    if (grow_bytes > remaining) {
        /* Allow clamping to remaining capacity if the request still fits. */
        if (g_tail != NULL && g_tail->is_free) {
            if (remaining > UINT64_MAX - g_tail->size ||
                (uint64_t)g_tail->size + remaining < req) {
                return 0;
            }
        } else if (remaining < req_with_hdr) {
            return 0;
        }
        grow_bytes = remaining & ~(SWANOS_PAGE_SIZE - 1);
        if (grow_bytes == 0) {
            return 0;
        }
    }

    uint64_t grow_pages = grow_bytes / SWANOS_PAGE_SIZE;
    uint64_t start_virt = HEAP_BASE + g_mapped_bytes;
    if (!map_heap_pages(start_virt, grow_pages)) {
        return 0;
    }

    g_mapped_bytes += grow_bytes;

    if (g_tail != NULL && g_tail->is_free) {
        g_tail->size += (size_t)grow_bytes;
        g_free_bytes += grow_bytes;
    } else {
        heap_block_t *blk = (heap_block_t *)(uintptr_t)start_virt;
        blk->size = (size_t)(grow_bytes - sizeof(heap_block_t));
        blk->magic = HEAP_BLOCK_MAGIC;
        blk->is_free = 1;
        blk->prev = g_tail;
        blk->next = NULL;

        if (g_tail != NULL) {
            g_tail->next = blk;
        } else {
            g_head = blk;
        }
        g_tail = blk;

        g_free_bytes += blk->size;
        g_block_count += 1;
    }

    return 1;
}

static heap_block_t *find_free_block(size_t req) {
    for (heap_block_t *cur = g_head; cur != NULL; cur = cur->next) {
        if (cur->is_free && cur->size >= req) {
            return cur;
        }
    }
    return NULL;
}

int heap_init(void) {
    g_initialized = 0;
    g_head = NULL;
    g_tail = NULL;
    g_mapped_bytes = 0;
    g_used_bytes = 0;
    g_free_bytes = 0;
    g_block_count = 0;
    g_active_allocs = 0;

    if (vmm_get_pml4() == 0) {
        return 0;
    }

    const uint64_t initial_bytes = HEAP_INITIAL_PAGES * SWANOS_PAGE_SIZE;
    if (initial_bytes <= sizeof(heap_block_t) + HEAP_ALIGN ||
        initial_bytes > HEAP_MAX_SIZE) {
        return 0;
    }

    if (!map_heap_pages(HEAP_BASE, HEAP_INITIAL_PAGES)) {
        return 0;
    }

    heap_block_t *blk = (heap_block_t *)(uintptr_t)HEAP_BASE;
    blk->size = (size_t)(initial_bytes - sizeof(heap_block_t));
    blk->magic = HEAP_BLOCK_MAGIC;
    blk->is_free = 1;
    blk->next = NULL;
    blk->prev = NULL;

    g_head = blk;
    g_tail = blk;
    g_mapped_bytes = initial_bytes;
    g_used_bytes = 0;
    g_free_bytes = blk->size;
    g_block_count = 1;
    g_active_allocs = 0;
    g_initialized = 1;
    return 1;
}

void *kmalloc(size_t size) {
    if (!g_initialized || size == 0) {
        return NULL;
    }

    size_t req = 0;
    if (!align_up_16(size, &req)) {
        return NULL;
    }

    heap_block_t *blk = find_free_block(req);
    if (blk == NULL) {
        if (!heap_grow(req)) {
            return NULL;
        }
        blk = find_free_block(req);
        if (blk == NULL) {
            return NULL;
        }
    }

    (void)split_block(blk, req);
    blk->is_free = 0;
    g_free_bytes -= blk->size;
    g_used_bytes += blk->size;
    g_active_allocs += 1;

    return (void *)(blk + 1);
}

void *kcalloc(size_t count, size_t size) {
    if (count == 0 || size == 0) {
        return NULL;
    }
    if (count > SIZE_MAX / size) {
        return NULL;
    }

    size_t total = count * size;
    void *ptr = kmalloc(total);
    if (ptr != NULL) {
        memset(ptr, 0, total);
    }
    return ptr;
}

void *krealloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return kmalloc(new_size);
    }
    if (new_size == 0) {
        kfree(ptr);
        return NULL;
    }

    heap_block_t *blk = validate_block(ptr);
    if (blk == NULL) {
        return NULL;
    }

    size_t req = 0;
    if (!align_up_16(new_size, &req)) {
        return NULL;
    }

    /* Shrink or keep in place */
    if (req <= blk->size) {
        heap_block_t *rem = split_block(blk, req);
        if (rem != NULL) {
            coalesce_with_next(rem);
        }
        return ptr;
    }

    /* Grow in place if the following block is free and combined space fits */
    heap_block_t *next = blk->next;
    if (next != NULL && next->is_free) {
        size_t extra = sizeof(heap_block_t) + next->size;
        if (blk->size <= SIZE_MAX - extra && blk->size + extra >= req) {
            g_free_bytes -= next->size;
            g_used_bytes += extra;
            g_block_count -= 1;

            blk->size += extra;
            blk->next = next->next;
            if (next->next != NULL) {
                next->next->prev = blk;
            } else {
                g_tail = blk;
            }
            next->magic = 0;

            (void)split_block(blk, req);
            return ptr;
        }
    }

    /* Fallback: allocate new block, copy existing payload, free old block */
    void *new_ptr = kmalloc(req);
    if (new_ptr == NULL) {
        return NULL;
    }
    memcpy(new_ptr, ptr, blk->size);
    kfree(ptr);
    return new_ptr;
}

void kfree(void *ptr) {
    heap_block_t *blk = validate_block(ptr);
    if (blk == NULL) {
        return;
    }

    blk->is_free = 1;
    g_used_bytes -= blk->size;
    g_free_bytes += blk->size;
    g_active_allocs -= 1;

    coalesce_with_next(blk);
    if (blk->prev != NULL && blk->prev->is_free) {
        coalesce_with_next(blk->prev);
    }
}

void heap_get_stats(heap_stats_t *out) {
    if (out == NULL) {
        return;
    }
    out->base          = g_initialized ? HEAP_BASE : 0;
    out->mapped_bytes  = g_mapped_bytes;
    out->used_bytes    = g_used_bytes;
    out->free_bytes    = g_free_bytes;
    out->block_count   = g_block_count;
    out->active_allocs = g_active_allocs;
}
