#ifndef SWANOS_STORAGE_RAMDISK_H
#define SWANOS_STORAGE_RAMDISK_H

#include "drivers/storage/block.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Creates and registers a memory-backed 512B-sector block device.
 * Returns registered blkdev_t*, or NULL on failure. */
blkdev_t *ramdisk_create(const char *name, uint64_t size_bytes, bool readonly);

/* Creates a RAMDisk wrapping a caller-provided backing buffer (not freed on destroy). */
blkdev_t *ramdisk_create_from_buf(const char *name, uint8_t *buf, uint64_t size_bytes, bool readonly);

/* Direct pointer to backing memory (useful for crash/replay tests). */
uint8_t  *ramdisk_data(blkdev_t *dev);

/* Destroys and unregisters a RAMDisk created by ramdisk_create*(). */
void      ramdisk_destroy(blkdev_t *dev);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_RAMDISK_H */
