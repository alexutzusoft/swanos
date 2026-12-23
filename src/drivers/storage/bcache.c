#include "drivers/storage/bcache.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);

typedef struct {
    blkdev_t *dev;
    uint32_t  dev_id;
    uint64_t  blk_idx;
    uint64_t  lru_stamp;
    bool      valid;
    bool      dirty;
    uint8_t  *data;
} bcache_slot_t;

static bcache_slot_t  g_slots[BCACHE_SLOTS];
static uint8_t       *g_pool = NULL;
static uint64_t       g_clock = 1ULL;
static bcache_stats_t g_stats;
static bool           g_ready = false;

bool bcache_init(void) {
    if (g_ready) {
        return true;
    }
    g_pool = (uint8_t *)kmalloc((size_t)BCACHE_SLOTS * (size_t)BCACHE_BLOCK_SIZE);
    if (!g_pool) {
        return false;
    }
    memset(g_slots, 0, sizeof(g_slots));
    for (uint32_t i = 0; i < BCACHE_SLOTS; ++i) {
        g_slots[i].data = g_pool + (size_t)i * (size_t)BCACHE_BLOCK_SIZE;
    }
    memset(&g_stats, 0, sizeof(g_stats));
    g_clock = 1ULL;
    g_ready = true;
    return true;
}

static uint32_t sectors_per_block(const blkdev_t *dev, uint32_t *out_sec_size) {
    uint32_t ss = dev->sector_size;
    if (ss == 0U || (BCACHE_BLOCK_SIZE % ss) != 0U) {
        return 0U;
    }
    if (out_sec_size) {
        *out_sec_size = ss;
    }
    return BCACHE_BLOCK_SIZE / ss;
}

static int flush_slot(bcache_slot_t *slot) {
    if (!slot || !slot->valid || !slot->dirty || !slot->dev) {
        return 0;
    }
    uint32_t ss = 0U;
    uint32_t spb = sectors_per_block(slot->dev, &ss);
    if (spb == 0U) {
        return -1;
    }
    uint64_t start_lba = slot->blk_idx * (uint64_t)spb;
    if (start_lba >= slot->dev->sector_count) {
        return -1;
    }
    uint64_t avail = slot->dev->sector_count - start_lba;
    uint32_t count = (avail < (uint64_t)spb) ? (uint32_t)avail : spb;
    if (blk_write(slot->dev, start_lba, count, slot->data) != 0) {
        return -1;
    }
    slot->dirty = false;
    ++g_stats.flushes;
    return 0;
}

static int load_slot(bcache_slot_t *slot, blkdev_t *dev, uint64_t blk_idx) {
    uint32_t ss = 0U;
    uint32_t spb = sectors_per_block(dev, &ss);
    if (spb == 0U) {
        return -1;
    }
    uint64_t start_lba = blk_idx * (uint64_t)spb;
    if (start_lba >= dev->sector_count) {
        return -1;
    }
    uint64_t avail = dev->sector_count - start_lba;
    uint32_t count = (avail < (uint64_t)spb) ? (uint32_t)avail : spb;
    if (count < spb) {
        memset(slot->data, 0, BCACHE_BLOCK_SIZE);
    }
    if (blk_read(dev, start_lba, count, slot->data) != 0) {
        return -1;
    }
    slot->dev = dev;
    slot->dev_id = dev->id;
    slot->blk_idx = blk_idx;
    slot->valid = true;
    slot->dirty = false;
    slot->lru_stamp = g_clock++;
    return 0;
}

static bcache_slot_t *find_slot(blkdev_t *dev, uint64_t blk_idx) {
    for (uint32_t i = 0; i < BCACHE_SLOTS; ++i) {
        bcache_slot_t *s = &g_slots[i];
        if (s->valid && s->dev == dev && s->dev_id == dev->id && s->blk_idx == blk_idx) {
            return s;
        }
    }
    return NULL;
}

static bcache_slot_t *alloc_slot(void) {
    /* First prefer an unused slot. */
    for (uint32_t i = 0; i < BCACHE_SLOTS; ++i) {
        if (!g_slots[i].valid) {
            return &g_slots[i];
        }
    }
    /* Otherwise evict the least-recently-used slot. */
    bcache_slot_t *victim = &g_slots[0];
    for (uint32_t i = 1; i < BCACHE_SLOTS; ++i) {
        if (g_slots[i].lru_stamp < victim->lru_stamp) {
            victim = &g_slots[i];
        }
    }
    if (victim->dirty) {
        if (flush_slot(victim) != 0) {
            return NULL;
        }
    }
    victim->valid = false;
    victim->dirty = false;
    victim->dev = NULL;
    ++g_stats.evictions;
    return victim;
}

static bcache_slot_t *get_or_load(blkdev_t *dev, uint64_t blk_idx, bool skip_read) {
    if (!g_ready || !dev) {
        return NULL;
    }
    uint32_t spb = sectors_per_block(dev, NULL);
    if (spb == 0U) {
        return NULL;
    }
    uint64_t start_lba = blk_idx * (uint64_t)spb;
    if (start_lba >= dev->sector_count) {
        return NULL;
    }

    bcache_slot_t *s = find_slot(dev, blk_idx);
    if (s) {
        ++g_stats.hits;
        s->lru_stamp = g_clock++;
        return s;
    }

    ++g_stats.misses;
    s = alloc_slot();
    if (!s) {
        return NULL;
    }
    if (skip_read) {
        s->dev = dev;
        s->dev_id = dev->id;
        s->blk_idx = blk_idx;
        s->valid = true;
        s->dirty = false;
        s->lru_stamp = g_clock++;
        return s;
    }
    if (load_slot(s, dev, blk_idx) != 0) {
        return NULL;
    }
    return s;
}

int bcache_read(blkdev_t *dev, uint64_t blk_idx, void *out_buf) {
    if (!dev || !out_buf) {
        return -1;
    }
    bcache_slot_t *s = get_or_load(dev, blk_idx, false);
    if (!s) {
        return -1;
    }
    memcpy(out_buf, s->data, BCACHE_BLOCK_SIZE);
    return 0;
}

int bcache_write(blkdev_t *dev, uint64_t blk_idx, const void *in_buf, bool write_through) {
    if (!dev || !in_buf) {
        return -1;
    }
    if ((dev->flags & BLK_FLAG_READONLY) != 0U) {
        return -1;
    }
    bcache_slot_t *s = get_or_load(dev, blk_idx, true);
    if (!s) {
        return -1;
    }
    memcpy(s->data, in_buf, BCACHE_BLOCK_SIZE);
    s->dirty = true;
    s->lru_stamp = g_clock++;
    if (write_through) {
        return flush_slot(s);
    }
    return 0;
}

int bcache_read_bytes(blkdev_t *dev, uint64_t byte_off, uint32_t len, void *out_buf) {
    if (!dev || (!out_buf && len > 0U)) {
        return -1;
    }
    uint8_t *dst = (uint8_t *)out_buf;
    uint32_t rem = len;
    uint64_t off = byte_off;
    while (rem > 0U) {
        uint64_t blk = off / BCACHE_BLOCK_SIZE;
        uint32_t in_blk = (uint32_t)(off % BCACHE_BLOCK_SIZE);
        uint32_t chunk = BCACHE_BLOCK_SIZE - in_blk;
        if (chunk > rem) {
            chunk = rem;
        }
        bcache_slot_t *s = get_or_load(dev, blk, false);
        if (!s) {
            return -1;
        }
        memcpy(dst, s->data + in_blk, chunk);
        dst += chunk;
        off += chunk;
        rem -= chunk;
    }
    return 0;
}

int bcache_write_bytes(blkdev_t *dev, uint64_t byte_off, uint32_t len,
                       const void *in_buf, bool write_through) {
    if (!dev || (!in_buf && len > 0U)) {
        return -1;
    }
    if ((dev->flags & BLK_FLAG_READONLY) != 0U) {
        return -1;
    }
    const uint8_t *src = (const uint8_t *)in_buf;
    uint32_t rem = len;
    uint64_t off = byte_off;
    while (rem > 0U) {
        uint64_t blk = off / BCACHE_BLOCK_SIZE;
        uint32_t in_blk = (uint32_t)(off % BCACHE_BLOCK_SIZE);
        uint32_t chunk = BCACHE_BLOCK_SIZE - in_blk;
        if (chunk > rem) {
            chunk = rem;
        }
        bool full_overwrite = (in_blk == 0U && chunk == BCACHE_BLOCK_SIZE);
        bcache_slot_t *s = get_or_load(dev, blk, full_overwrite);
        if (!s) {
            return -1;
        }
        memcpy(s->data + in_blk, src, chunk);
        s->dirty = true;
        s->lru_stamp = g_clock++;
        if (write_through) {
            if (flush_slot(s) != 0) {
                return -1;
            }
        }
        src += chunk;
        off += chunk;
        rem -= chunk;
    }
    return 0;
}

int bcache_sync_dev(blkdev_t *dev) {
    if (!g_ready || !dev) {
        return -1;
    }
    int rc = 0;
    for (uint32_t i = 0; i < BCACHE_SLOTS; ++i) {
        bcache_slot_t *s = &g_slots[i];
        if (s->valid && s->dirty && s->dev == dev && s->dev_id == dev->id) {
            if (flush_slot(s) != 0) {
                rc = -1;
            }
        }
    }
    if (blk_flush(dev) != 0) {
        rc = -1;
    }
    return rc;
}

int bcache_sync_all(void) {
    if (!g_ready) {
        return -1;
    }
    int rc = 0;
    for (uint32_t i = 0; i < BCACHE_SLOTS; ++i) {
        if (g_slots[i].valid && g_slots[i].dirty) {
            if (flush_slot(&g_slots[i]) != 0) {
                rc = -1;
            }
        }
    }
    uint32_t n = blk_count();
    for (uint32_t i = 0; i < n; ++i) {
        blkdev_t *dev = blk_get_at(i);
        if (dev && !dev->parent) {
            if (blk_flush(dev) != 0) {
                rc = -1;
            }
        }
    }
    return rc;
}

void bcache_invalidate_dev(blkdev_t *dev) {
    if (!g_ready || !dev) {
        return;
    }
    for (uint32_t i = 0; i < BCACHE_SLOTS; ++i) {
        bcache_slot_t *s = &g_slots[i];
        if (s->valid && s->dev == dev) {
            s->valid = false;
            s->dirty = false;
            s->dev = NULL;
            s->dev_id = 0U;
        }
    }
}

void bcache_get_stats(bcache_stats_t *out) {
    if (!out) {
        return;
    }
    *out = g_stats;
    uint32_t dirty = 0U;
    uint32_t used = 0U;
    for (uint32_t i = 0; i < BCACHE_SLOTS; ++i) {
        if (g_slots[i].valid) {
            ++used;
            if (g_slots[i].dirty) {
                ++dirty;
            }
        }
    }
    out->dirty_slots = dirty;
    out->used_slots = used;
}
