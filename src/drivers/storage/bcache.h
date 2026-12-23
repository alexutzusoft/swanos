#ifndef SWANOS_STORAGE_BCACHE_H
#define SWANOS_STORAGE_BCACHE_H

#include "drivers/storage/block.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BCACHE_BLOCK_SIZE 4096U
#define BCACHE_SLOTS      256U /* 256 * 4 KiB = 1 MiB */

typedef struct {
    uint64_t hits;
    uint64_t misses;
    uint64_t evictions;
    uint64_t flushes;
    uint32_t dirty_slots;
    uint32_t used_slots;
} bcache_stats_t;

bool bcache_init(void);

/* Reads/writes a single 4 KiB logical block at block index `blk_idx` (byte offset blk_idx * 4096).
 * Handles devices with 512B, 1024B, 2048B, or 4096B sector sizes transparently. */
int  bcache_read(blkdev_t *dev, uint64_t blk_idx, void *out_buf);
int  bcache_write(blkdev_t *dev, uint64_t blk_idx, const void *in_buf, bool write_through);

/* Byte-level helpers backed by the 4 KiB cache (useful for FAT sectors). */
int  bcache_read_bytes(blkdev_t *dev, uint64_t byte_off, uint32_t len, void *out_buf);
int  bcache_write_bytes(blkdev_t *dev, uint64_t byte_off, uint32_t len,
                        const void *in_buf, bool write_through);

int  bcache_sync_dev(blkdev_t *dev);
int  bcache_sync_all(void);
void bcache_invalidate_dev(blkdev_t *dev);
void bcache_get_stats(bcache_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_BCACHE_H */
