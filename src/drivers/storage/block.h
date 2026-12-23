#ifndef SWANOS_STORAGE_BLOCK_H
#define SWANOS_STORAGE_BLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BLK_MAX_DEVICES 32
#define BLK_NAME_MAX    24

typedef enum {
    BLK_BUS_UNKNOWN = 0,
    BLK_BUS_RAMDISK = 1,
    BLK_BUS_AHCI    = 2,
    BLK_BUS_NVME    = 3,
    BLK_BUS_IDE     = 4,
    BLK_BUS_USB     = 5,
    BLK_BUS_PART    = 6,
} blk_bus_type_t;

#define BLK_FLAG_READONLY  (1U << 0)
#define BLK_FLAG_REMOVABLE (1U << 1)
#define BLK_FLAG_PARTITION (1U << 2)
#define BLK_FLAG_INTERNAL  (1U << 3) /* Hide from auto-mount scans if desired */

typedef struct blkdev blkdev_t;

typedef struct {
    int  (*read)(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf);
    int  (*write)(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf);
    int  (*flush)(blkdev_t *dev);
    void (*destroy)(blkdev_t *dev);
} blkdev_ops_t;

struct blkdev {
    uint32_t          id;
    char              name[BLK_NAME_MAX];
    blk_bus_type_t    bus_type;
    uint32_t          sector_size;
    uint64_t          sector_count;
    uint32_t          flags;
    blkdev_t         *parent;
    uint64_t          part_start_lba;
    uint8_t           part_type_guid[16];
    uint8_t           part_mbr_type;
    const blkdev_ops_t *ops;
    void             *priv;
};

typedef void (*blk_hotplug_cb_t)(blkdev_t *dev, bool added);

void      blk_init(void);
int       blk_register(blkdev_t *dev);
void      blk_unregister(blkdev_t *dev);
blkdev_t *blk_find_by_name(const char *name);
blkdev_t *blk_get_at(uint32_t index);
uint32_t  blk_count(void);

int blk_read(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf);
int blk_write(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf);
int blk_flush(blkdev_t *dev);

void        blk_set_hotplug_cb(blk_hotplug_cb_t cb);
const char *blk_bus_name(blk_bus_type_t bus);

/* Allocates a sequential disk name such as "disk0", "disk1", ... */
void blk_next_disk_name(char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_BLOCK_H */
