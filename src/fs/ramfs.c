#include "fs/ramfs.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);

typedef struct ram_inode {
    uint64_t          ino;
    vfs_node_type_t   type;
    uint32_t          mode;
    uint32_t          attrs;
    char              name[VFS_NAME_MAX + 1];
    uint64_t          ctime;
    uint64_t          mtime;
    uint64_t          atime;
    uint8_t          *data;
    uint64_t          size;
    uint64_t          cap;
    struct ram_inode *parent;
    struct ram_inode *first_child;
    struct ram_inode *next_sibling;
    bool              unlinked;
    uint32_t          refs;
} ram_inode_t;

typedef struct {
    uint64_t     next_ino;
    uint64_t     quota_bytes;
    uint64_t     used_bytes;
    ram_inode_t *root;
} ram_fs_t;

static void ram_inode_free_data(ram_fs_t *fs, ram_inode_t *ri) {
    if (ri->data) {
        if (fs && fs->used_bytes >= ri->cap) {
            fs->used_bytes -= ri->cap;
        }
        kfree(ri->data);
        ri->data = NULL;
        ri->cap = 0ULL;
        ri->size = 0ULL;
    }
}

static void ram_inode_release_ref(ram_fs_t *fs, ram_inode_t *ri) {
    if (!ri) {
        return;
    }
    if (ri->refs > 0U) {
        --ri->refs;
    }
    if (ri->refs == 0U && ri->unlinked) {
        ram_inode_free_data(fs, ri);
        kfree(ri);
    }
}

static ram_inode_t *ram_find_child(ram_inode_t *dir, const char *name) {
    for (ram_inode_t *c = dir->first_child; c; c = c->next_sibling) {
        if (vfs_str_eq_ci(c->name, name)) {
            return c;
        }
    }
    return NULL;
}

static void ram_unlink_from_parent(ram_inode_t *node) {
    ram_inode_t *parent = node->parent;
    if (!parent) {
        return;
    }
    ram_inode_t **pp = &parent->first_child;
    while (*pp) {
        if (*pp == node) {
            *pp = node->next_sibling;
            node->next_sibling = NULL;
            node->parent = NULL;
            return;
        }
        pp = &(*pp)->next_sibling;
    }
}

static const vfs_node_ops_t g_ram_ops;

static vfs_node_t *ram_wrap(vfs_mount_t *mnt, ram_inode_t *ri) {
    vfs_node_t *vn = vfs_node_alloc(mnt, ri->type, &g_ram_ops);
    if (!vn) {
        return NULL;
    }
    ++ri->refs;
    vn->ino = ri->ino;
    vn->mode = ri->mode;
    vn->attrs = ri->attrs;
    vn->size = ri->size;
    vn->ctime = ri->ctime;
    vn->mtime = ri->mtime;
    vn->atime = ri->atime;
    vn->priv = ri;
    return vn;
}

static int ram_lookup(vfs_node_t *dir, const char *name, vfs_node_t **out) {
    ram_inode_t *ri = (ram_inode_t *)dir->priv;
    ram_inode_t *child = ram_find_child(ri, name);
    if (!child) {
        return VFS_ERR_NOENT;
    }
    vfs_node_t *vn = ram_wrap(dir->mount, child);
    if (!vn) {
        return VFS_ERR_NOMEM;
    }
    *out = vn;
    return VFS_OK;
}

static int ram_create(vfs_node_t *dir, const char *name, vfs_node_type_t type,
                      uint32_t mode, vfs_node_t **out) {
    ram_fs_t *fs = (ram_fs_t *)dir->mount->priv;
    ram_inode_t *parent = (ram_inode_t *)dir->priv;
    if (type != VFS_NODE_FILE && type != VFS_NODE_DIR) {
        return VFS_ERR_UNSUPPORTED;
    }
    if (ram_find_child(parent, name)) {
        return VFS_ERR_EXIST;
    }
    ram_inode_t *ri = (ram_inode_t *)kcalloc(1, sizeof(ram_inode_t));
    if (!ri) {
        return VFS_ERR_NOMEM;
    }
    uint64_t now = vfs_now_epoch();
    ri->ino = fs->next_ino++;
    ri->type = type;
    ri->mode = mode;
    ri->attrs = (type == VFS_NODE_DIR) ? VFS_ATTR_DIRECTORY : VFS_ATTR_ARCHIVE;
    vfs_str_copy(ri->name, sizeof(ri->name), name);
    ri->ctime = now;
    ri->mtime = now;
    ri->atime = now;
    ri->parent = parent;
    ri->next_sibling = parent->first_child;
    parent->first_child = ri;
    parent->mtime = now;

    vfs_node_t *vn = ram_wrap(dir->mount, ri);
    if (!vn) {
        ram_unlink_from_parent(ri);
        kfree(ri);
        return VFS_ERR_NOMEM;
    }
    *out = vn;
    return VFS_OK;
}

static int ram_unlink(vfs_node_t *dir, const char *name) {
    ram_fs_t *fs = (ram_fs_t *)dir->mount->priv;
    ram_inode_t *parent = (ram_inode_t *)dir->priv;
    ram_inode_t *child = ram_find_child(parent, name);
    if (!child) {
        return VFS_ERR_NOENT;
    }
    if (child->type == VFS_NODE_DIR) {
        return VFS_ERR_ISDIR;
    }
    ram_unlink_from_parent(child);
    parent->mtime = vfs_now_epoch();
    child->unlinked = true;
    if (child->refs == 0U) {
        ram_inode_free_data(fs, child);
        kfree(child);
    }
    return VFS_OK;
}

static int ram_rmdir(vfs_node_t *dir, const char *name) {
    ram_fs_t *fs = (ram_fs_t *)dir->mount->priv;
    ram_inode_t *parent = (ram_inode_t *)dir->priv;
    ram_inode_t *child = ram_find_child(parent, name);
    if (!child) {
        return VFS_ERR_NOENT;
    }
    if (child->type != VFS_NODE_DIR) {
        return VFS_ERR_NOTDIR;
    }
    if (child->first_child != NULL) {
        return VFS_ERR_NOTEMPTY;
    }
    ram_unlink_from_parent(child);
    parent->mtime = vfs_now_epoch();
    child->unlinked = true;
    if (child->refs == 0U) {
        ram_inode_free_data(fs, child);
        kfree(child);
    }
    return VFS_OK;
}

static bool is_descendant(ram_inode_t *node, ram_inode_t *possible_ancestor) {
    for (ram_inode_t *p = node; p; p = p->parent) {
        if (p == possible_ancestor) {
            return true;
        }
    }
    return false;
}

static int ram_rename(vfs_node_t *old_dir, const char *old_name,
                      vfs_node_t *new_dir, const char *new_name) {
    ram_fs_t *fs = (ram_fs_t *)old_dir->mount->priv;
    ram_inode_t *op = (ram_inode_t *)old_dir->priv;
    ram_inode_t *np = (ram_inode_t *)new_dir->priv;
    ram_inode_t *src = ram_find_child(op, old_name);
    if (!src) {
        return VFS_ERR_NOENT;
    }
    if (src->type == VFS_NODE_DIR && is_descendant(np, src)) {
        return VFS_ERR_INVAL;
    }
    ram_inode_t *dst = ram_find_child(np, new_name);
    if (dst && dst != src) {
        if (dst->type == VFS_NODE_DIR) {
            if (src->type != VFS_NODE_DIR) {
                return VFS_ERR_ISDIR;
            }
            if (dst->first_child != NULL) {
                return VFS_ERR_NOTEMPTY;
            }
        } else if (src->type == VFS_NODE_DIR) {
            return VFS_ERR_NOTDIR;
        }
        ram_unlink_from_parent(dst);
        dst->unlinked = true;
        if (dst->refs == 0U) {
            ram_inode_free_data(fs, dst);
            kfree(dst);
        }
    }
    if (op != np) {
        ram_unlink_from_parent(src);
        src->parent = np;
        src->next_sibling = np->first_child;
        np->first_child = src;
    }
    vfs_str_copy(src->name, sizeof(src->name), new_name);
    uint64_t now = vfs_now_epoch();
    src->mtime = now;
    op->mtime = now;
    np->mtime = now;
    return VFS_OK;
}

static int ram_ensure_cap(ram_fs_t *fs, ram_inode_t *ri, uint64_t needed) {
    if (needed <= ri->cap) {
        return VFS_OK;
    }
    uint64_t new_cap = (ri->cap == 0ULL) ? 256ULL : ri->cap;
    while (new_cap < needed) {
        new_cap *= 2ULL;
    }
    uint64_t grow = new_cap - ri->cap;
    if (fs->used_bytes + grow > fs->quota_bytes) {
        return VFS_ERR_NOSPC;
    }
    uint8_t *nb = (uint8_t *)krealloc(ri->data, (size_t)new_cap);
    if (!nb) {
        return VFS_ERR_NOMEM;
    }
    if (new_cap > ri->cap) {
        memset(nb + ri->cap, 0, (size_t)(new_cap - ri->cap));
    }
    ri->data = nb;
    ri->cap = new_cap;
    fs->used_bytes += grow;
    return VFS_OK;
}

static int64_t ram_read(vfs_node_t *node, uint64_t offset, void *buf, uint64_t len) {
    ram_inode_t *ri = (ram_inode_t *)node->priv;
    if (offset >= ri->size || len == 0ULL) {
        return 0;
    }
    uint64_t avail = ri->size - offset;
    uint64_t take = (len < avail) ? len : avail;
    memcpy(buf, ri->data + offset, (size_t)take);
    return (int64_t)take;
}

static int64_t ram_write(vfs_node_t *node, uint64_t offset, const void *buf, uint64_t len) {
    ram_fs_t *fs = (ram_fs_t *)node->mount->priv;
    ram_inode_t *ri = (ram_inode_t *)node->priv;
    if (len == 0ULL) {
        return 0;
    }
    if (offset > UINT64_MAX - len) {
        return VFS_ERR_NOSPC;
    }
    uint64_t end = offset + len;
    int rc = ram_ensure_cap(fs, ri, end);
    if (rc != VFS_OK) {
        return rc;
    }
    memcpy(ri->data + offset, buf, (size_t)len);
    if (end > ri->size) {
        ri->size = end;
        node->size = end;
    }
    uint64_t now = vfs_now_epoch();
    ri->mtime = now;
    node->mtime = now;
    return (int64_t)len;
}

static int ram_truncate(vfs_node_t *node, uint64_t new_size) {
    ram_fs_t *fs = (ram_fs_t *)node->mount->priv;
    ram_inode_t *ri = (ram_inode_t *)node->priv;
    if (new_size == 0ULL) {
        ram_inode_free_data(fs, ri);
    } else if (new_size > ri->size) {
        int rc = ram_ensure_cap(fs, ri, new_size);
        if (rc != VFS_OK) {
            return rc;
        }
        memset(ri->data + ri->size, 0, (size_t)(new_size - ri->size));
        ri->size = new_size;
    } else {
        ri->size = new_size;
    }
    node->size = ri->size;
    uint64_t now = vfs_now_epoch();
    ri->mtime = now;
    node->mtime = now;
    return VFS_OK;
}

static int ram_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out) {
    ram_inode_t *ri = (ram_inode_t *)dir->priv;
    uint64_t cur = 0ULL;
    for (ram_inode_t *c = ri->first_child; c; c = c->next_sibling) {
        if (cur == index) {
            vfs_str_copy(out->name, sizeof(out->name), c->name);
            out->ino = c->ino;
            out->type = c->type;
            out->attrs = c->attrs;
            out->size = c->size;
            out->mtime = c->mtime;
            return 1;
        }
        ++cur;
    }
    return 0;
}

static int ram_stat(vfs_node_t *node, vfs_stat_t *out) {
    ram_inode_t *ri = (ram_inode_t *)node->priv;
    memset(out, 0, sizeof(*out));
    out->ino = ri->ino;
    out->type = ri->type;
    out->mode = ri->mode;
    out->attrs = ri->attrs;
    out->size = ri->size;
    out->blocks = (ri->size + 4095ULL) / 4096ULL;
    out->ctime = ri->ctime;
    out->mtime = ri->mtime;
    out->atime = ri->atime;
    return VFS_OK;
}

static void ram_release(vfs_node_t *node) {
    ram_fs_t *fs = node->mount ? (ram_fs_t *)node->mount->priv : NULL;
    ram_inode_t *ri = (ram_inode_t *)node->priv;
    if (fs && ri) {
        ram_inode_release_ref(fs, ri);
    }
    node->priv = NULL;
}

static const vfs_node_ops_t g_ram_ops = {
    .lookup   = ram_lookup,
    .create   = ram_create,
    .unlink   = ram_unlink,
    .rmdir    = ram_rmdir,
    .rename   = ram_rename,
    .read     = ram_read,
    .write    = ram_write,
    .truncate = ram_truncate,
    .readdir  = ram_readdir,
    .stat     = ram_stat,
    .sync     = NULL,
    .release  = ram_release,
};

static void ram_destroy_tree(ram_fs_t *fs, ram_inode_t *node) {
    ram_inode_t *c = node->first_child;
    while (c) {
        ram_inode_t *next = c->next_sibling;
        ram_destroy_tree(fs, c);
        c = next;
    }
    ram_inode_free_data(fs, node);
    kfree(node);
}

static int ram_mount(vfs_mount_t *mnt, blkdev_t *dev, uint32_t flags, const char *opts) {
    (void)dev;
    (void)flags;
    (void)opts;
    ram_fs_t *fs = (ram_fs_t *)kcalloc(1, sizeof(ram_fs_t));
    ram_inode_t *root = (ram_inode_t *)kcalloc(1, sizeof(ram_inode_t));
    if (!fs || !root) {
        kfree(fs);
        kfree(root);
        return VFS_ERR_NOMEM;
    }
    uint64_t now = vfs_now_epoch();
    fs->next_ino = 2ULL;
    fs->quota_bytes = RAMFS_DEFAULT_QUOTA;
    fs->root = root;

    root->ino = 1ULL;
    root->type = VFS_NODE_DIR;
    root->mode = 0755U;
    root->attrs = VFS_ATTR_DIRECTORY;
    root->ctime = now;
    root->mtime = now;
    root->atime = now;
    vfs_str_copy(mnt->label, sizeof(mnt->label), "RAMDISK");
    mnt->priv = fs;
    mnt->root = ram_wrap(mnt, root);
    if (!mnt->root) {
        kfree(root);
        kfree(fs);
        mnt->priv = NULL;
        return VFS_ERR_NOMEM;
    }
    return VFS_OK;
}

static int ram_unmount(vfs_mount_t *mnt) {
    ram_fs_t *fs = (ram_fs_t *)mnt->priv;
    if (fs) {
        if (fs->root) {
            ram_destroy_tree(fs, fs->root);
            fs->root = NULL;
        }
        kfree(fs);
        mnt->priv = NULL;
    }
    return VFS_OK;
}

static int ram_statvfs(vfs_mount_t *mnt, vfs_statvfs_t *out) {
    ram_fs_t *fs = (ram_fs_t *)mnt->priv;
    out->total_bytes = fs->quota_bytes;
    out->used_bytes = fs->used_bytes;
    out->free_bytes = (fs->quota_bytes > fs->used_bytes)
                          ? (fs->quota_bytes - fs->used_bytes) : 0ULL;
    out->block_size = 4096U;
    return VFS_OK;
}

static const vfs_fs_driver_t g_ramfs_driver = {
    .name    = "ramfs",
    .probe   = NULL,
    .mount   = ram_mount,
    .unmount = ram_unmount,
    .statvfs = ram_statvfs,
    .sync    = NULL,
};

const vfs_fs_driver_t *ramfs_get_driver(void) {
    return &g_ramfs_driver;
}
