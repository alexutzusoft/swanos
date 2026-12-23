#include "drivers/storage/ramdisk.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);

#define RAMDISK_SECTOR_SIZE 512U

typedef struct {
    uint8_t *buf;
    uint64_t size_bytes;
    bool     owns_buf;
} ramdisk_priv_t;

static int ram_read(blkdev_t *dev, uint64_t lba, uint32_t count, void *out) {
    ramdisk_priv_t *p = (ramdisk_priv_t *)dev->priv;
    uint64_t off = lba * RAMDISK_SECTOR_SIZE;
    uint64_t len = (uint64_t)count * RAMDISK_SECTOR_SIZE;
    if (off + len > p->size_bytes) {
        return -1;
    }
    memcpy(out, p->buf + off, (size_t)len);
    return 0;
}

static int ram_write(blkdev_t *dev, uint64_t lba, uint32_t count, const void *in) {
    ramdisk_priv_t *p = (ramdisk_priv_t *)dev->priv;
    uint64_t off = lba * RAMDISK_SECTOR_SIZE;
    uint64_t len = (uint64_t)count * RAMDISK_SECTOR_SIZE;
    if (off + len > p->size_bytes) {
        return -1;
    }
    memcpy(p->buf + off, in, (size_t)len);
    return 0;
}

static int ram_flush(blkdev_t *dev) {
    (void)dev;
    return 0;
}

static void ram_destroy_op(blkdev_t *dev) {
    ramdisk_priv_t *p = (ramdisk_priv_t *)dev->priv;
    if (p) {
        if (p->owns_buf && p->buf) {
            kfree(p->buf);
        }
        kfree(p);
        dev->priv = NULL;
    }
    kfree(dev);
}

static const blkdev_ops_t g_ram_ops = {
    .read    = ram_read,
    .write   = ram_write,
    .flush   = ram_flush,
    .destroy = ram_destroy_op,
};

static blkdev_t *make_ramdisk(const char *name, uint8_t *buf, uint64_t size_bytes,
                              bool owns_buf, bool readonly) {
    if (!name || !buf || size_bytes < RAMDISK_SECTOR_SIZE) {
        return NULL;
    }
    blkdev_t *dev = (blkdev_t *)kcalloc(1, sizeof(blkdev_t));
    ramdisk_priv_t *priv = (ramdisk_priv_t *)kcalloc(1, sizeof(ramdisk_priv_t));
    if (!dev || !priv) {
        kfree(dev);
        kfree(priv);
        return NULL;
    }
    priv->buf = buf;
    priv->size_bytes = size_bytes;
    priv->owns_buf = owns_buf;

    size_t i = 0;
    while (name[i] && i + 1 < BLK_NAME_MAX) {
        dev->name[i] = name[i];
        ++i;
    }
    dev->name[i] = '\0';
    dev->bus_type = BLK_BUS_RAMDISK;
    dev->sector_size = RAMDISK_SECTOR_SIZE;
    dev->sector_count = size_bytes / RAMDISK_SECTOR_SIZE;
    dev->flags = BLK_FLAG_INTERNAL | (readonly ? BLK_FLAG_READONLY : 0U);
    dev->ops = &g_ram_ops;
    dev->priv = priv;

    if (blk_register(dev) != 0) {
        kfree(priv);
        kfree(dev);
        return NULL;
    }
    return dev;
}

blkdev_t *ramdisk_create(const char *name, uint64_t size_bytes, bool readonly) {
    if (size_bytes < RAMDISK_SECTOR_SIZE) {
        return NULL;
    }
    uint8_t *buf = (uint8_t *)kmalloc((size_t)size_bytes);
    if (!buf) {
        return NULL;
    }
    memset(buf, 0, (size_t)size_bytes);
    blkdev_t *dev = make_ramdisk(name, buf, size_bytes, true, readonly);
    if (!dev) {
        kfree(buf);
    }
    return dev;
}

blkdev_t *ramdisk_create_from_buf(const char *name, uint8_t *buf, uint64_t size_bytes, bool readonly) {
    return make_ramdisk(name, buf, size_bytes, false, readonly);
}

uint8_t *ramdisk_data(blkdev_t *dev) {
    if (!dev || dev->bus_type != BLK_BUS_RAMDISK || !dev->priv) {
        return NULL;
    }
    return ((ramdisk_priv_t *)dev->priv)->buf;
}

void ramdisk_destroy(blkdev_t *dev) {
    if (!dev) {
        return;
    }
    blk_unregister(dev);
}
