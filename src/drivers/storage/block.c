#include "drivers/storage/block.h"
#include "drivers/storage/bcache.h"

#include <stddef.h>

extern void *memset(void *dst, int value, size_t count);

static blkdev_t         *g_devices[BLK_MAX_DEVICES];
static uint32_t          g_next_id = 1U;
static uint32_t          g_next_disk_idx = 0U;
static blk_hotplug_cb_t  g_hotplug_cb = NULL;

static char to_lower_c(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool name_eq_ci(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (to_lower_c(*a) != to_lower_c(*b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

void blk_init(void) {
    memset(g_devices, 0, sizeof(g_devices));
    g_next_id = 1U;
    g_next_disk_idx = 0U;
    g_hotplug_cb = NULL;
}

void blk_next_disk_name(char *out, size_t cap) {
    if (!out || cap < 8) {
        return;
    }
    uint32_t idx = g_next_disk_idx++;
    const char *prefix = "disk";
    size_t pos = 0;
    while (prefix[pos] && pos + 1 < cap) {
        out[pos] = prefix[pos];
        ++pos;
    }
    char digits[12];
    int d = 0;
    if (idx == 0U) {
        digits[d++] = '0';
    } else {
        while (idx > 0U && d < 12) {
            digits[d++] = (char)('0' + (idx % 10U));
            idx /= 10U;
        }
    }
    while (d > 0 && pos + 1 < cap) {
        out[pos++] = digits[--d];
    }
    out[pos] = '\0';
}

int blk_register(blkdev_t *dev) {
    if (!dev || !dev->ops || !dev->ops->read || dev->sector_size == 0U ||
        dev->name[0] == '\0') {
        return -1;
    }
    if (blk_find_by_name(dev->name) != NULL) {
        return -1;
    }
    for (int i = 0; i < BLK_MAX_DEVICES; ++i) {
        if (g_devices[i] == NULL) {
            dev->id = g_next_id++;
            g_devices[i] = dev;
            if (g_hotplug_cb) {
                g_hotplug_cb(dev, true);
            }
            return 0;
        }
    }
    return -1;
}

void blk_unregister(blkdev_t *dev) {
    if (!dev) {
        return;
    }
    /* First unregister any child partitions referencing this device. */
    for (int i = 0; i < BLK_MAX_DEVICES; ++i) {
        if (g_devices[i] && g_devices[i]->parent == dev) {
            blk_unregister(g_devices[i]);
        }
    }
    for (int i = 0; i < BLK_MAX_DEVICES; ++i) {
        if (g_devices[i] == dev) {
            if (g_hotplug_cb) {
                g_hotplug_cb(dev, false);
            }
            bcache_invalidate_dev(dev);
            g_devices[i] = NULL;
            if (dev->ops && dev->ops->destroy) {
                dev->ops->destroy(dev);
            }
            return;
        }
    }
}

blkdev_t *blk_find_by_name(const char *name) {
    if (!name || name[0] == '\0') {
        return NULL;
    }
    for (int i = 0; i < BLK_MAX_DEVICES; ++i) {
        if (g_devices[i] && name_eq_ci(g_devices[i]->name, name)) {
            return g_devices[i];
        }
    }
    return NULL;
}

uint32_t blk_count(void) {
    uint32_t count = 0U;
    for (int i = 0; i < BLK_MAX_DEVICES; ++i) {
        if (g_devices[i] != NULL) {
            ++count;
        }
    }
    return count;
}

blkdev_t *blk_get_at(uint32_t index) {
    uint32_t seen = 0U;
    for (int i = 0; i < BLK_MAX_DEVICES; ++i) {
        if (g_devices[i] != NULL) {
            if (seen == index) {
                return g_devices[i];
            }
            ++seen;
        }
    }
    return NULL;
}

int blk_read(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf) {
    if (!dev || !dev->ops || !dev->ops->read || (!buf && count > 0U)) {
        return -1;
    }
    if (count == 0U) {
        return 0;
    }
    if (lba > dev->sector_count || (uint64_t)count > (dev->sector_count - lba)) {
        return -1;
    }
    return dev->ops->read(dev, lba, count, buf);
}

int blk_write(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    if (!dev || !dev->ops || !dev->ops->write || (!buf && count > 0U)) {
        return -1;
    }
    if ((dev->flags & BLK_FLAG_READONLY) != 0U) {
        return -1;
    }
    if (count == 0U) {
        return 0;
    }
    if (lba > dev->sector_count || (uint64_t)count > (dev->sector_count - lba)) {
        return -1;
    }
    return dev->ops->write(dev, lba, count, buf);
}

int blk_flush(blkdev_t *dev) {
    if (!dev || !dev->ops) {
        return -1;
    }
    if ((dev->flags & BLK_FLAG_READONLY) != 0U) {
        return 0;
    }
    if (dev->ops->flush) {
        return dev->ops->flush(dev);
    }
    return 0;
}

void blk_set_hotplug_cb(blk_hotplug_cb_t cb) {
    g_hotplug_cb = cb;
}

const char *blk_bus_name(blk_bus_type_t bus) {
    switch (bus) {
    case BLK_BUS_RAMDISK: return "ram";
    case BLK_BUS_AHCI:    return "ahci";
    case BLK_BUS_NVME:    return "nvme";
    case BLK_BUS_IDE:     return "ide";
    case BLK_BUS_USB:     return "usb";
    case BLK_BUS_PART:    return "part";
    default:              return "unk";
    }
}
