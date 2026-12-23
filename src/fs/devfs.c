#include "fs/devfs.h"
#include "arch/irq.h"
#include "drivers/storage/block.h"

#include <stddef.h>

extern void *memset(void *dst, int value, size_t count);

#define DEV_KIND_ROOT    0U
#define DEV_KIND_NULL    1U
#define DEV_KIND_ZERO    2U
#define DEV_KIND_URANDOM 3U
#define DEV_KIND_BLK     4U

static uint64_t g_rng_state = 0x5357414E4F533031ULL;

static uint8_t rng_next_byte(void) {
    g_rng_state ^= pit_get_ticks() + 0x9E3779B97F4A7C15ULL;
    uint64_t x = g_rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng_state = x;
    return (uint8_t)((x * 0x2545F4914F6CDD1DULL) >> 56);
}

static const vfs_node_ops_t g_dev_ops;

static vfs_node_t *dev_make_node(vfs_mount_t *mnt, uint64_t ino,
                                 vfs_node_type_t type, uint64_t size, void *priv) {
    vfs_node_t *n = vfs_node_alloc(mnt, type, &g_dev_ops);
    if (!n) {
        return NULL;
    }
    n->ino = ino;
    n->mode = 0660U;
    n->attrs = (type == VFS_NODE_DIR) ? VFS_ATTR_DIRECTORY : VFS_ATTR_SYSTEM;
    n->size = size;
    n->priv = priv;
    return n;
}

static int dev_lookup(vfs_node_t *dir, const char *name, vfs_node_t **out) {
    if (dir->ino != 1ULL) {
        return VFS_ERR_NOTDIR;
    }
    if (vfs_str_eq_ci(name, "null")) {
        *out = dev_make_node(dir->mount, 2ULL, VFS_NODE_CHARDEV, 0ULL, (void *)(uintptr_t)DEV_KIND_NULL);
        return *out ? VFS_OK : VFS_ERR_NOMEM;
    }
    if (vfs_str_eq_ci(name, "zero")) {
        *out = dev_make_node(dir->mount, 3ULL, VFS_NODE_CHARDEV, 0ULL, (void *)(uintptr_t)DEV_KIND_ZERO);
        return *out ? VFS_OK : VFS_ERR_NOMEM;
    }
    if (vfs_str_eq_ci(name, "urandom")) {
        *out = dev_make_node(dir->mount, 4ULL, VFS_NODE_CHARDEV, 0ULL, (void *)(uintptr_t)DEV_KIND_URANDOM);
        return *out ? VFS_OK : VFS_ERR_NOMEM;
    }
    blkdev_t *bdev = blk_find_by_name(name);
    if (bdev) {
        uint64_t sz = bdev->sector_count * (uint64_t)bdev->sector_size;
        *out = dev_make_node(dir->mount, 100ULL + (uint64_t)bdev->id, VFS_NODE_BLKDEV, sz, bdev);
        return *out ? VFS_OK : VFS_ERR_NOMEM;
    }
    return VFS_ERR_NOENT;
}

static int64_t dev_read(vfs_node_t *node, uint64_t offset, void *buf, uint64_t len) {
    if (node->type == VFS_NODE_CHARDEV) {
        uintptr_t kind = (uintptr_t)node->priv;
        if (kind == DEV_KIND_NULL) {
            return 0;
        }
        if (kind == DEV_KIND_ZERO) {
            memset(buf, 0, (size_t)len);
            return (int64_t)len;
        }
        if (kind == DEV_KIND_URANDOM) {
            uint8_t *dst = (uint8_t *)buf;
            for (uint64_t i = 0; i < len; ++i) {
                dst[i] = rng_next_byte();
            }
            return (int64_t)len;
        }
        return VFS_ERR_IO;
    }
    if (node->type == VFS_NODE_BLKDEV) {
        blkdev_t *bdev = (blkdev_t *)node->priv;
        if (!bdev || bdev->sector_size == 0U) {
            return VFS_ERR_IO;
        }
        uint64_t total = bdev->sector_count * (uint64_t)bdev->sector_size;
        if (offset >= total || len == 0ULL) {
            return 0;
        }
        if ((offset % bdev->sector_size) != 0U || (len % bdev->sector_size) != 0U) {
            return VFS_ERR_INVAL;
        }
        uint64_t avail = total - offset;
        uint64_t take = (len < avail) ? len : avail;
        uint64_t lba = offset / bdev->sector_size;
        uint32_t count = (uint32_t)(take / bdev->sector_size);
        if (blk_read(bdev, lba, count, buf) != 0) {
            return VFS_ERR_IO;
        }
        return (int64_t)take;
    }
    return VFS_ERR_UNSUPPORTED;
}

static int64_t dev_write(vfs_node_t *node, uint64_t offset, const void *buf, uint64_t len) {
    if (node->type == VFS_NODE_CHARDEV) {
        uintptr_t kind = (uintptr_t)node->priv;
        if (kind == DEV_KIND_NULL || kind == DEV_KIND_ZERO || kind == DEV_KIND_URANDOM) {
            return (int64_t)len;
        }
        return VFS_ERR_IO;
    }
    if (node->type == VFS_NODE_BLKDEV) {
        blkdev_t *bdev = (blkdev_t *)node->priv;
        if (!bdev || bdev->sector_size == 0U) {
            return VFS_ERR_IO;
        }
        if ((bdev->flags & BLK_FLAG_READONLY) != 0U) {
            return VFS_ERR_ROFS;
        }
        uint64_t total = bdev->sector_count * (uint64_t)bdev->sector_size;
        if (offset >= total || len == 0ULL) {
            return 0;
        }
        if ((offset % bdev->sector_size) != 0U || (len % bdev->sector_size) != 0U) {
            return VFS_ERR_INVAL;
        }
        uint64_t avail = total - offset;
        uint64_t take = (len < avail) ? len : avail;
        uint64_t lba = offset / bdev->sector_size;
        uint32_t count = (uint32_t)(take / bdev->sector_size);
        if (blk_write(bdev, lba, count, buf) != 0) {
            return VFS_ERR_IO;
        }
        return (int64_t)take;
    }
    return VFS_ERR_UNSUPPORTED;
}

static int dev_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out) {
    if (dir->ino != 1ULL) {
        return VFS_ERR_NOTDIR;
    }
    if (index == 0ULL) {
        vfs_str_copy(out->name, sizeof(out->name), "null");
        out->ino = 2ULL;
        out->type = VFS_NODE_CHARDEV;
        out->attrs = VFS_ATTR_SYSTEM;
        return 1;
    }
    if (index == 1ULL) {
        vfs_str_copy(out->name, sizeof(out->name), "zero");
        out->ino = 3ULL;
        out->type = VFS_NODE_CHARDEV;
        out->attrs = VFS_ATTR_SYSTEM;
        return 1;
    }
    if (index == 2ULL) {
        vfs_str_copy(out->name, sizeof(out->name), "urandom");
        out->ino = 4ULL;
        out->type = VFS_NODE_CHARDEV;
        out->attrs = VFS_ATTR_SYSTEM;
        return 1;
    }
    uint32_t bidx = (uint32_t)(index - 3ULL);
    blkdev_t *bdev = blk_get_at(bidx);
    if (!bdev) {
        return 0;
    }
    vfs_str_copy(out->name, sizeof(out->name), bdev->name);
    out->ino = 100ULL + (uint64_t)bdev->id;
    out->type = VFS_NODE_BLKDEV;
    out->attrs = VFS_ATTR_SYSTEM;
    out->size = bdev->sector_count * (uint64_t)bdev->sector_size;
    return 1;
}

static int dev_stat(vfs_node_t *node, vfs_stat_t *out) {
    memset(out, 0, sizeof(*out));
    out->ino = node->ino;
    out->type = node->type;
    out->mode = node->mode;
    out->attrs = node->attrs;
    out->size = node->size;
    return VFS_OK;
}

static const vfs_node_ops_t g_dev_ops = {
    .lookup   = dev_lookup,
    .create   = NULL,
    .unlink   = NULL,
    .rmdir    = NULL,
    .rename   = NULL,
    .read     = dev_read,
    .write    = dev_write,
    .truncate = NULL,
    .readdir  = dev_readdir,
    .stat     = dev_stat,
    .sync     = NULL,
    .release  = NULL,
};

static int dev_mount(vfs_mount_t *mnt, blkdev_t *dev, uint32_t flags, const char *opts) {
    (void)dev;
    (void)flags;
    (void)opts;
    vfs_str_copy(mnt->label, sizeof(mnt->label), "DEVICES");
    mnt->root = dev_make_node(mnt, 1ULL, VFS_NODE_DIR, 0ULL, (void *)(uintptr_t)DEV_KIND_ROOT);
    return mnt->root ? VFS_OK : VFS_ERR_NOMEM;
}

static int dev_statvfs(vfs_mount_t *mnt, vfs_statvfs_t *out) {
    (void)mnt;
    out->total_bytes = 0ULL;
    out->used_bytes = 0ULL;
    out->free_bytes = 0ULL;
    out->block_size = 512U;
    return VFS_OK;
}

static const vfs_fs_driver_t g_devfs_driver = {
    .name    = "devfs",
    .probe   = NULL,
    .mount   = dev_mount,
    .unmount = NULL,
    .statvfs = dev_statvfs,
    .sync    = NULL,
};

const vfs_fs_driver_t *devfs_get_driver(void) {
    return &g_devfs_driver;
}
