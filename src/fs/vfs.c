#include "fs/vfs.h"
#include "drivers/storage/bcache.h"
#include "drivers/rtc.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);

static const vfs_fs_driver_t *g_drivers[VFS_MAX_FS];
static vfs_mount_t           *g_mounts[VFS_NUM_DRIVES];
static vfs_context_t          g_kctx;
static bool                   g_inited = false;

static char upper_c(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static char lower_c(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int drive_index(char drive) {
    char u = upper_c(drive);
    if (u < 'A' || u > 'Z') {
        return -1;
    }
    return (int)(u - 'A');
}

size_t vfs_str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) {
        return 0;
    }
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    size_t i = 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
    return i;
}

int vfs_str_eq_ci(const char *a, const char *b) {
    if (!a || !b) {
        return 0;
    }
    while (*a && *b) {
        if (lower_c(*a) != lower_c(*b)) {
            return 0;
        }
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static bool is_leap_year(uint32_t y) {
    return ((y % 4U) == 0U && (y % 100U) != 0U) || ((y % 400U) == 0U);
}

static uint32_t days_in_month(uint32_t y, uint32_t m) {
    static const uint8_t mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1U || m > 12U) {
        return 30U;
    }
    if (m == 2U && is_leap_year(y)) {
        return 29U;
    }
    return mdays[m - 1U];
}

uint64_t vfs_datetime_to_epoch(uint16_t year, uint8_t month, uint8_t day,
                               uint8_t hour, uint8_t min, uint8_t sec) {
    if (year < 1970U) {
        return 0ULL;
    }
    uint64_t days = 0ULL;
    for (uint32_t y = 1970U; y < (uint32_t)year; ++y) {
        days += is_leap_year(y) ? 366ULL : 365ULL;
    }
    for (uint32_t m = 1U; m < (uint32_t)month && m <= 12U; ++m) {
        days += (uint64_t)days_in_month(year, m);
    }
    if (day > 0U) {
        days += (uint64_t)(day - 1U);
    }
    return days * 86400ULL + (uint64_t)hour * 3600ULL +
           (uint64_t)min * 60ULL + (uint64_t)sec;
}

void vfs_epoch_to_datetime(uint64_t epoch, uint16_t *year, uint8_t *month,
                           uint8_t *day, uint8_t *hour, uint8_t *min, uint8_t *sec) {
    uint64_t rem = epoch;
    uint32_t s = (uint32_t)(rem % 60ULL); rem /= 60ULL;
    uint32_t mi = (uint32_t)(rem % 60ULL); rem /= 60ULL;
    uint32_t h = (uint32_t)(rem % 24ULL); rem /= 24ULL;
    uint32_t y = 1970U;
    while (y < 2199U) {
        uint64_t dy = is_leap_year(y) ? 366ULL : 365ULL;
        if (rem < dy) {
            break;
        }
        rem -= dy;
        ++y;
    }
    uint32_t m = 1U;
    while (m <= 12U) {
        uint64_t dm = (uint64_t)days_in_month(y, m);
        if (rem < dm) {
            break;
        }
        rem -= dm;
        ++m;
    }
    uint32_t d = (uint32_t)rem + 1U;
    if (year)  *year  = (uint16_t)y;
    if (month) *month = (uint8_t)m;
    if (day)   *day   = (uint8_t)d;
    if (hour)  *hour  = (uint8_t)h;
    if (min)   *min   = (uint8_t)mi;
    if (sec)   *sec   = (uint8_t)s;
}

static void put_2d(char *p, uint32_t v) {
    p[0] = (char)('0' + ((v / 10U) % 10U));
    p[1] = (char)('0' + (v % 10U));
}

void vfs_format_epoch(uint64_t epoch, char *buf, size_t cap) {
    if (!buf || cap == 0) {
        return;
    }
    if (epoch == 0ULL || cap < 17) {
        vfs_str_copy(buf, cap, "-");
        return;
    }
    uint16_t y; uint8_t mo, d, h, mi, s;
    vfs_epoch_to_datetime(epoch, &y, &mo, &d, &h, &mi, &s);
    buf[0] = (char)('0' + ((y / 1000U) % 10U));
    buf[1] = (char)('0' + ((y / 100U) % 10U));
    buf[2] = (char)('0' + ((y / 10U) % 10U));
    buf[3] = (char)('0' + (y % 10U));
    buf[4] = '-';
    put_2d(buf + 5, mo);
    buf[7] = '-';
    put_2d(buf + 8, d);
    buf[10] = ' ';
    put_2d(buf + 11, h);
    buf[13] = ':';
    put_2d(buf + 14, mi);
    buf[16] = '\0';
}

uint64_t vfs_now_epoch(void) {
    rtc_time_t t;
    if (rtc_get_time(&t)) {
        return vfs_datetime_to_epoch(t.year, t.month, t.day, t.hour, t.minute, t.second);
    }
    return vfs_datetime_to_epoch(2026, 1, 1, 0, 0, 0);
}

const char *vfs_strerror(int err) {
    switch (err) {
    case VFS_OK:              return "OK";
    case VFS_ERR_NOENT:       return "Not found";
    case VFS_ERR_IO:          return "I/O error";
    case VFS_ERR_BADF:        return "Bad file descriptor";
    case VFS_ERR_NOMEM:       return "Out of memory";
    case VFS_ERR_BUSY:        return "Busy";
    case VFS_ERR_EXIST:       return "Already exists";
    case VFS_ERR_NOTDIR:      return "Not a directory";
    case VFS_ERR_ISDIR:       return "Is a directory";
    case VFS_ERR_INVAL:       return "Invalid argument";
    case VFS_ERR_NOSPC:       return "No space left";
    case VFS_ERR_ROFS:        return "Read-only filesystem";
    case VFS_ERR_NAMETOOLONG: return "Name too long";
    case VFS_ERR_NOTEMPTY:    return "Directory not empty";
    case VFS_ERR_UNSUPPORTED: return "Unsupported";
    case VFS_ERR_CORRUPT:     return "Corrupt filesystem";
    default:                  return "Error";
    }
}

void vfs_ctx_init(vfs_context_t *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->current_drive = 'C';
    for (int i = 0; i < VFS_NUM_DRIVES; ++i) {
        ctx->cwd[i][0] = '\\';
        ctx->cwd[i][1] = '\0';
    }
}

void vfs_init(void) {
    memset(g_drivers, 0, sizeof(g_drivers));
    memset(g_mounts, 0, sizeof(g_mounts));
    vfs_ctx_init(&g_kctx);
    g_inited = true;
}

vfs_context_t *vfs_kernel_ctx(void) {
    return &g_kctx;
}

int vfs_register_fs(const vfs_fs_driver_t *drv) {
    if (!drv || !drv->name || !drv->mount) {
        return VFS_ERR_INVAL;
    }
    for (int i = 0; i < VFS_MAX_FS; ++i) {
        if (g_drivers[i] == drv) {
            return VFS_OK;
        }
    }
    for (int i = 0; i < VFS_MAX_FS; ++i) {
        if (!g_drivers[i]) {
            g_drivers[i] = drv;
            return VFS_OK;
        }
    }
    return VFS_ERR_NOSPC;
}

const vfs_fs_driver_t *vfs_find_fs(const char *name) {
    if (!name) {
        return NULL;
    }
    for (int i = 0; i < VFS_MAX_FS; ++i) {
        if (g_drivers[i] && vfs_str_eq_ci(g_drivers[i]->name, name)) {
            return g_drivers[i];
        }
    }
    return NULL;
}

vfs_node_t *vfs_node_alloc(vfs_mount_t *mnt, vfs_node_type_t type,
                           const vfs_node_ops_t *ops) {
    vfs_node_t *n = (vfs_node_t *)kcalloc(1, sizeof(vfs_node_t));
    if (!n) {
        return NULL;
    }
    n->mount = mnt;
    n->type = type;
    n->ops = ops;
    n->refcount = 1U;
    return n;
}

void vfs_node_ref(vfs_node_t *node) {
    if (node) {
        ++node->refcount;
    }
}

void vfs_node_unref(vfs_node_t *node) {
    if (!node) {
        return;
    }
    if (node->refcount > 1U) {
        --node->refcount;
        return;
    }
    node->refcount = 0U;
    if (node->ops && node->ops->release) {
        node->ops->release(node);
    }
    kfree(node);
}

int vfs_mount(char drive, const char *fs_name, blkdev_t *dev,
              uint32_t flags, const char *opts) {
    int di = drive_index(drive);
    if (di < 0 || !fs_name) {
        return VFS_ERR_INVAL;
    }
    if (g_mounts[di] != NULL) {
        return VFS_ERR_BUSY;
    }
    const vfs_fs_driver_t *drv = vfs_find_fs(fs_name);
    if (!drv) {
        return VFS_ERR_NOENT;
    }

    vfs_mount_t *mnt = (vfs_mount_t *)kcalloc(1, sizeof(vfs_mount_t));
    if (!mnt) {
        return VFS_ERR_NOMEM;
    }
    mnt->drive = (char)('A' + di);
    mnt->flags = flags;
    if (dev && (dev->flags & BLK_FLAG_READONLY) != 0U) {
        mnt->flags |= VFS_MNT_READONLY;
    }
    mnt->dev = dev;
    mnt->driver = drv;
    vfs_str_copy(mnt->fs_name, sizeof(mnt->fs_name), drv->name);

    int rc = drv->mount(mnt, dev, mnt->flags, opts);
    if (rc != VFS_OK || !mnt->root) {
        kfree(mnt);
        return (rc != VFS_OK) ? rc : VFS_ERR_IO;
    }
    g_mounts[di] = mnt;
    g_kctx.cwd[di][0] = '\\';
    g_kctx.cwd[di][1] = '\0';
    return VFS_OK;
}

int vfs_mount_auto(char drive, blkdev_t *dev, uint32_t flags) {
    if (!dev) {
        return VFS_ERR_INVAL;
    }
    for (int i = 0; i < VFS_MAX_FS; ++i) {
        const vfs_fs_driver_t *drv = g_drivers[i];
        if (drv && drv->probe && drv->probe(dev)) {
            return vfs_mount(drive, drv->name, dev, flags, NULL);
        }
    }
    return VFS_ERR_UNSUPPORTED;
}

int vfs_unmount(char drive) {
    int di = drive_index(drive);
    if (di < 0 || !g_mounts[di]) {
        return VFS_ERR_NOENT;
    }
    vfs_mount_t *mnt = g_mounts[di];
    /* Reject unmount if any FD is still open on this drive. */
    for (int i = 0; i < VFS_MAX_FDS; ++i) {
        if (g_kctx.fds[i].in_use && g_kctx.fds[i].node &&
            g_kctx.fds[i].node->mount == mnt) {
            return VFS_ERR_BUSY;
        }
    }
    if (mnt->driver && mnt->driver->sync) {
        (void)mnt->driver->sync(mnt);
    }
    if (mnt->dev) {
        (void)bcache_sync_dev(mnt->dev);
    }
    if (mnt->root) {
        vfs_node_unref(mnt->root);
        mnt->root = NULL;
    }
    int rc = VFS_OK;
    if (mnt->driver && mnt->driver->unmount) {
        rc = mnt->driver->unmount(mnt);
    }
    g_mounts[di] = NULL;
    kfree(mnt);
    return rc;
}

int vfs_unmount_dev(blkdev_t *dev) {
    if (!dev) {
        return VFS_ERR_INVAL;
    }
    for (int i = 0; i < VFS_NUM_DRIVES; ++i) {
        if (g_mounts[i] && g_mounts[i]->dev == dev) {
            /* Force-close any stale FDs referencing removed device. */
            vfs_mount_t *mnt = g_mounts[i];
            for (int f = 0; f < VFS_MAX_FDS; ++f) {
                if (g_kctx.fds[f].in_use && g_kctx.fds[f].node &&
                    g_kctx.fds[f].node->mount == mnt) {
                    vfs_node_unref(g_kctx.fds[f].node);
                    memset(&g_kctx.fds[f], 0, sizeof(vfs_fd_t));
                }
            }
            return vfs_unmount((char)('A' + i));
        }
    }
    return VFS_ERR_NOENT;
}

vfs_mount_t *vfs_get_mount(char drive) {
    int di = drive_index(drive);
    if (di < 0) {
        return NULL;
    }
    return g_mounts[di];
}

int vfs_statvfs(char drive, vfs_statvfs_t *out) {
    if (!out) {
        return VFS_ERR_INVAL;
    }
    vfs_mount_t *mnt = vfs_get_mount(drive);
    if (!mnt) {
        return VFS_ERR_NOENT;
    }
    memset(out, 0, sizeof(*out));
    vfs_str_copy(out->fs_name, sizeof(out->fs_name), mnt->fs_name);
    vfs_str_copy(out->label, sizeof(out->label), mnt->label);
    out->flags = mnt->flags;
    if (mnt->driver && mnt->driver->statvfs) {
        return mnt->driver->statvfs(mnt, out);
    }
    return VFS_OK;
}

int vfs_sync_drive(char drive) {
    vfs_mount_t *mnt = vfs_get_mount(drive);
    if (!mnt) {
        return VFS_ERR_NOENT;
    }
    int rc = VFS_OK;
    if (mnt->driver && mnt->driver->sync) {
        rc = mnt->driver->sync(mnt);
    }
    if (mnt->dev) {
        if (bcache_sync_dev(mnt->dev) != 0 && rc == VFS_OK) {
            rc = VFS_ERR_IO;
        }
    }
    return rc;
}

int vfs_sync_all(void) {
    int rc = VFS_OK;
    for (int i = 0; i < VFS_NUM_DRIVES; ++i) {
        if (g_mounts[i]) {
            int r = vfs_sync_drive((char)('A' + i));
            if (r != VFS_OK && rc == VFS_OK) {
                rc = r;
            }
        }
    }
    if (bcache_sync_all() != 0 && rc == VFS_OK) {
        rc = VFS_ERR_IO;
    }
    return rc;
}

char vfs_get_drive(void) {
    return g_kctx.current_drive;
}

int vfs_set_drive(char drive) {
    int di = drive_index(drive);
    if (di < 0 || !g_mounts[di]) {
        return VFS_ERR_NOENT;
    }
    g_kctx.current_drive = (char)('A' + di);
    return VFS_OK;
}

int vfs_getcwd(char *out, size_t cap) {
    if (!out || cap < 4) {
        return VFS_ERR_INVAL;
    }
    int di = drive_index(g_kctx.current_drive);
    if (di < 0) {
        return VFS_ERR_INVAL;
    }
    out[0] = (char)('A' + di);
    out[1] = ':';
    vfs_str_copy(out + 2, cap - 2, g_kctx.cwd[di]);
    return VFS_OK;
}

int vfs_normalize_path(const char *input, char *out_drive,
                       char *out_rel, size_t rel_cap) {
    if (!input || !out_drive || !out_rel || rel_cap < 2) {
        return VFS_ERR_INVAL;
    }
    const char *p = input;
    char drv = g_kctx.current_drive;

    if (p[0] && upper_c(p[0]) >= 'A' && upper_c(p[0]) <= 'Z' && p[1] == ':') {
        drv = upper_c(p[0]);
        p += 2;
    }
    int di = drive_index(drv);
    if (di < 0) {
        return VFS_ERR_INVAL;
    }

    char joined[VFS_PATH_MAX * 2];
    if (p[0] == '\\' || p[0] == '/') {
        vfs_str_copy(joined, sizeof(joined), p);
    } else {
        size_t n = vfs_str_copy(joined, sizeof(joined), g_kctx.cwd[di]);
        if (n > 0 && joined[n - 1] != '\\' && joined[n - 1] != '/' && n + 1 < sizeof(joined)) {
            joined[n++] = '\\';
            joined[n] = '\0';
        }
        vfs_str_copy(joined + n, sizeof(joined) - n, p);
    }

    /* Split and resolve '.' and '..' segments, clamping '..' at root. */
    char segs[32][VFS_NAME_MAX + 1];
    int nsegs = 0;
    const char *s = joined;
    while (*s) {
        while (*s == '\\' || *s == '/') {
            ++s;
        }
        if (*s == '\0') {
            break;
        }
        char comp[VFS_NAME_MAX + 1];
        size_t clen = 0;
        while (*s && *s != '\\' && *s != '/') {
            if (clen >= VFS_NAME_MAX) {
                return VFS_ERR_NAMETOOLONG;
            }
            comp[clen++] = *s++;
        }
        comp[clen] = '\0';
        if (clen == 1 && comp[0] == '.') {
            continue;
        }
        if (clen == 2 && comp[0] == '.' && comp[1] == '.') {
            if (nsegs > 0) {
                --nsegs;
            }
            continue;
        }
        if (nsegs >= 32) {
            return VFS_ERR_NAMETOOLONG;
        }
        vfs_str_copy(segs[nsegs++], VFS_NAME_MAX + 1, comp);
    }

    size_t pos = 0;
    out_rel[pos++] = '\\';
    out_rel[pos] = '\0';
    for (int i = 0; i < nsegs; ++i) {
        if (i > 0) {
            if (pos + 1 >= rel_cap) {
                return VFS_ERR_NAMETOOLONG;
            }
            out_rel[pos++] = '\\';
        }
        size_t slen = 0;
        while (segs[i][slen]) {
            if (pos + 1 >= rel_cap) {
                return VFS_ERR_NAMETOOLONG;
            }
            out_rel[pos++] = segs[i][slen++];
        }
        out_rel[pos] = '\0';
    }

    *out_drive = drv;
    return VFS_OK;
}

int vfs_format_full_path(const char *input, char *out, size_t cap) {
    if (!input || !out || cap < 4) {
        return VFS_ERR_INVAL;
    }
    char drv = 'C';
    char rel[VFS_PATH_MAX];
    int rc = vfs_normalize_path(input, &drv, rel, sizeof(rel));
    if (rc != VFS_OK) {
        return rc;
    }
    out[0] = drv;
    out[1] = ':';
    vfs_str_copy(out + 2, cap - 2, rel);
    return VFS_OK;
}

/* Resolves `path` to its vnode (caller must vfs_node_unref). */
static int resolve_node(const char *path, vfs_node_t **out_node, char *out_drive) {
    char drv = 'C';
    char rel[VFS_PATH_MAX];
    int rc = vfs_normalize_path(path, &drv, rel, sizeof(rel));
    if (rc != VFS_OK) {
        return rc;
    }
    vfs_mount_t *mnt = vfs_get_mount(drv);
    if (!mnt || !mnt->root) {
        return VFS_ERR_NOENT;
    }
    if (out_drive) {
        *out_drive = drv;
    }

    vfs_node_t *cur = mnt->root;
    vfs_node_ref(cur);

    const char *p = rel;
    while (*p) {
        while (*p == '\\') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        char comp[VFS_NAME_MAX + 1];
        size_t clen = 0;
        while (*p && *p != '\\') {
            if (clen >= VFS_NAME_MAX) {
                vfs_node_unref(cur);
                return VFS_ERR_NAMETOOLONG;
            }
            comp[clen++] = *p++;
        }
        comp[clen] = '\0';

        if (cur->type != VFS_NODE_DIR) {
            vfs_node_unref(cur);
            return VFS_ERR_NOTDIR;
        }
        if (!cur->ops || !cur->ops->lookup) {
            vfs_node_unref(cur);
            return VFS_ERR_UNSUPPORTED;
        }
        vfs_node_t *next = NULL;
        rc = cur->ops->lookup(cur, comp, &next);
        vfs_node_unref(cur);
        if (rc != VFS_OK || !next) {
            return (rc != VFS_OK) ? rc : VFS_ERR_NOENT;
        }
        cur = next;
    }

    *out_node = cur;
    return VFS_OK;
}

/* Resolves the parent directory of `path` and extracts the leaf component name. */
static int resolve_parent(const char *path, vfs_node_t **out_parent,
                          char *out_name, size_t name_cap, char *out_drive) {
    char drv = 'C';
    char rel[VFS_PATH_MAX];
    int rc = vfs_normalize_path(path, &drv, rel, sizeof(rel));
    if (rc != VFS_OK) {
        return rc;
    }
    if (rel[0] == '\\' && rel[1] == '\0') {
        return VFS_ERR_INVAL; /* Root has no parent/leaf */
    }
    /* Find last backslash. */
    size_t len = 0;
    size_t last_sep = 0;
    while (rel[len]) {
        if (rel[len] == '\\') {
            last_sep = len;
        }
        ++len;
    }
    vfs_str_copy(out_name, name_cap, rel + last_sep + 1);
    if (out_name[0] == '\0') {
        return VFS_ERR_INVAL;
    }

    char parent_full[VFS_PATH_MAX];
    parent_full[0] = drv;
    parent_full[1] = ':';
    if (last_sep == 0) {
        parent_full[2] = '\\';
        parent_full[3] = '\0';
    } else {
        memcpy(parent_full + 2, rel, last_sep);
        parent_full[2 + last_sep] = '\0';
    }

    vfs_node_t *parent = NULL;
    rc = resolve_node(parent_full, &parent, out_drive);
    if (rc != VFS_OK) {
        return rc;
    }
    if (parent->type != VFS_NODE_DIR) {
        vfs_node_unref(parent);
        return VFS_ERR_NOTDIR;
    }
    *out_parent = parent;
    return VFS_OK;
}

static int alloc_fd(void) {
    for (int i = 0; i < VFS_MAX_FDS; ++i) {
        if (!g_kctx.fds[i].in_use) {
            return i;
        }
    }
    return VFS_ERR_NOSPC;
}

int vfs_chdir(const char *path) {
    char drv = 'C';
    char rel[VFS_PATH_MAX];
    int rc = vfs_normalize_path(path, &drv, rel, sizeof(rel));
    if (rc != VFS_OK) {
        return rc;
    }
    char full[VFS_PATH_MAX];
    full[0] = drv;
    full[1] = ':';
    vfs_str_copy(full + 2, sizeof(full) - 2, rel);

    vfs_node_t *node = NULL;
    rc = resolve_node(full, &node, NULL);
    if (rc != VFS_OK) {
        return rc;
    }
    if (node->type != VFS_NODE_DIR) {
        vfs_node_unref(node);
        return VFS_ERR_NOTDIR;
    }
    vfs_node_unref(node);

    int di = drive_index(drv);
    g_kctx.current_drive = drv;
    vfs_str_copy(g_kctx.cwd[di], VFS_PATH_MAX, rel);
    return VFS_OK;
}

int vfs_open(const char *path, uint32_t flags) {
    if (!g_inited || !path) {
        return VFS_ERR_INVAL;
    }
    int fd = alloc_fd();
    if (fd < 0) {
        return fd;
    }

    uint32_t acc = flags & VFS_O_ACCMODE;
    bool wants_write = (acc == VFS_O_WRONLY || acc == VFS_O_RDWR ||
                        (flags & (VFS_O_CREAT | VFS_O_TRUNC | VFS_O_APPEND)) != 0U);

    vfs_node_t *node = NULL;
    int rc = resolve_node(path, &node, NULL);
    if (rc == VFS_OK) {
        if ((flags & VFS_O_CREAT) != 0U && (flags & VFS_O_EXCL) != 0U) {
            vfs_node_unref(node);
            return VFS_ERR_EXIST;
        }
    } else if (rc == VFS_ERR_NOENT && (flags & VFS_O_CREAT) != 0U) {
        vfs_node_t *parent = NULL;
        char leaf[VFS_NAME_MAX + 1];
        rc = resolve_parent(path, &parent, leaf, sizeof(leaf), NULL);
        if (rc != VFS_OK) {
            return rc;
        }
        if ((parent->mount->flags & VFS_MNT_READONLY) != 0U) {
            vfs_node_unref(parent);
            return VFS_ERR_ROFS;
        }
        if (!parent->ops || !parent->ops->create) {
            vfs_node_unref(parent);
            return VFS_ERR_UNSUPPORTED;
        }
        rc = parent->ops->create(parent, leaf, VFS_NODE_FILE, 0644U, &node);
        vfs_node_unref(parent);
        if (rc != VFS_OK) {
            return rc;
        }
    } else {
        return rc;
    }

    if ((flags & VFS_O_DIRECTORY) != 0U && node->type != VFS_NODE_DIR) {
        vfs_node_unref(node);
        return VFS_ERR_NOTDIR;
    }
    if (wants_write && node->type == VFS_NODE_DIR) {
        vfs_node_unref(node);
        return VFS_ERR_ISDIR;
    }
    if (wants_write && (node->mount->flags & VFS_MNT_READONLY) != 0U &&
        node->type == VFS_NODE_FILE) {
        vfs_node_unref(node);
        return VFS_ERR_ROFS;
    }
    if ((flags & VFS_O_TRUNC) != 0U && node->type == VFS_NODE_FILE) {
        if (node->ops && node->ops->truncate) {
            rc = node->ops->truncate(node, 0ULL);
            if (rc != VFS_OK) {
                vfs_node_unref(node);
                return rc;
            }
        }
    }

    vfs_fd_t *f = &g_kctx.fds[fd];
    memset(f, 0, sizeof(*f));
    f->in_use = true;
    f->is_dir = (node->type == VFS_NODE_DIR);
    f->flags = flags;
    f->offset = ((flags & VFS_O_APPEND) != 0U) ? node->size : 0ULL;
    f->dir_index = 0ULL;
    f->node = node;
    return fd;
}

int vfs_close(int fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_kctx.fds[fd].in_use) {
        return VFS_ERR_BADF;
    }
    vfs_node_t *node = g_kctx.fds[fd].node;
    memset(&g_kctx.fds[fd], 0, sizeof(vfs_fd_t));
    if (node) {
        vfs_node_unref(node);
    }
    return VFS_OK;
}

int64_t vfs_read(int fd, void *buf, uint64_t len) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_kctx.fds[fd].in_use) {
        return VFS_ERR_BADF;
    }
    vfs_fd_t *f = &g_kctx.fds[fd];
    if (f->is_dir) {
        return VFS_ERR_ISDIR;
    }
    if ((f->flags & VFS_O_ACCMODE) == VFS_O_WRONLY) {
        return VFS_ERR_BADF;
    }
    if (!buf && len > 0ULL) {
        return VFS_ERR_INVAL;
    }
    if (!f->node->ops || !f->node->ops->read) {
        return VFS_ERR_UNSUPPORTED;
    }
    int64_t n = f->node->ops->read(f->node, f->offset, buf, len);
    if (n > 0) {
        f->offset += (uint64_t)n;
    }
    return n;
}

int64_t vfs_write(int fd, const void *buf, uint64_t len) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_kctx.fds[fd].in_use) {
        return VFS_ERR_BADF;
    }
    vfs_fd_t *f = &g_kctx.fds[fd];
    if (f->is_dir) {
        return VFS_ERR_ISDIR;
    }
    if ((f->flags & VFS_O_ACCMODE) == VFS_O_RDONLY) {
        return VFS_ERR_BADF;
    }
    if (!buf && len > 0ULL) {
        return VFS_ERR_INVAL;
    }
    if (!f->node->ops || !f->node->ops->write) {
        return VFS_ERR_UNSUPPORTED;
    }
    if ((f->flags & VFS_O_APPEND) != 0U) {
        f->offset = f->node->size;
    }
    int64_t n = f->node->ops->write(f->node, f->offset, buf, len);
    if (n > 0) {
        f->offset += (uint64_t)n;
    }
    return n;
}

int64_t vfs_seek(int fd, int64_t offset, int whence) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_kctx.fds[fd].in_use) {
        return VFS_ERR_BADF;
    }
    vfs_fd_t *f = &g_kctx.fds[fd];
    int64_t base = 0;
    if (whence == VFS_SEEK_SET) {
        base = 0;
    } else if (whence == VFS_SEEK_CUR) {
        base = (int64_t)f->offset;
    } else if (whence == VFS_SEEK_END) {
        base = (int64_t)f->node->size;
    } else {
        return VFS_ERR_INVAL;
    }
    int64_t next = base + offset;
    if (next < 0) {
        return VFS_ERR_INVAL;
    }
    f->offset = (uint64_t)next;
    return next;
}

int64_t vfs_tell(int fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_kctx.fds[fd].in_use) {
        return VFS_ERR_BADF;
    }
    return (int64_t)g_kctx.fds[fd].offset;
}

int vfs_fstat(int fd, vfs_stat_t *out) {
    if (!out) {
        return VFS_ERR_INVAL;
    }
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_kctx.fds[fd].in_use) {
        return VFS_ERR_BADF;
    }
    vfs_node_t *n = g_kctx.fds[fd].node;
    if (n->ops && n->ops->stat) {
        return n->ops->stat(n, out);
    }
    memset(out, 0, sizeof(*out));
    out->ino = n->ino;
    out->type = n->type;
    out->mode = n->mode;
    out->attrs = n->attrs;
    out->size = n->size;
    out->ctime = n->ctime;
    out->mtime = n->mtime;
    out->atime = n->atime;
    return VFS_OK;
}

int vfs_fsync(int fd) {
    if (fd < 0 || fd >= VFS_MAX_FDS || !g_kctx.fds[fd].in_use) {
        return VFS_ERR_BADF;
    }
    vfs_node_t *n = g_kctx.fds[fd].node;
    int rc = VFS_OK;
    if (n->ops && n->ops->sync) {
        rc = n->ops->sync(n);
    }
    if (rc == VFS_OK && n->mount && n->mount->dev) {
        if (bcache_sync_dev(n->mount->dev) != 0) {
            rc = VFS_ERR_IO;
        }
    }
    return rc;
}

int vfs_opendir(const char *path) {
    return vfs_open(path, VFS_O_RDONLY | VFS_O_DIRECTORY);
}

int vfs_readdir(int dfd, vfs_dirent_t *out) {
    if (!out) {
        return VFS_ERR_INVAL;
    }
    if (dfd < 0 || dfd >= VFS_MAX_FDS || !g_kctx.fds[dfd].in_use) {
        return VFS_ERR_BADF;
    }
    vfs_fd_t *f = &g_kctx.fds[dfd];
    if (!f->is_dir) {
        return VFS_ERR_NOTDIR;
    }
    if (!f->node->ops || !f->node->ops->readdir) {
        return VFS_ERR_UNSUPPORTED;
    }
    memset(out, 0, sizeof(*out));
    int rc = f->node->ops->readdir(f->node, f->dir_index, out);
    if (rc == 1) {
        ++f->dir_index;
    }
    return rc; /* 1 = got entry, 0 = EOF, <0 = error */
}

int vfs_closedir(int dfd) {
    return vfs_close(dfd);
}

int vfs_stat(const char *path, vfs_stat_t *out) {
    if (!out) {
        return VFS_ERR_INVAL;
    }
    vfs_node_t *node = NULL;
    int rc = resolve_node(path, &node, NULL);
    if (rc != VFS_OK) {
        return rc;
    }
    if (node->ops && node->ops->stat) {
        rc = node->ops->stat(node, out);
    } else {
        memset(out, 0, sizeof(*out));
        out->ino = node->ino;
        out->type = node->type;
        out->mode = node->mode;
        out->attrs = node->attrs;
        out->size = node->size;
        out->ctime = node->ctime;
        out->mtime = node->mtime;
        out->atime = node->atime;
    }
    vfs_node_unref(node);
    return rc;
}

int vfs_mkdir(const char *path) {
    vfs_node_t *parent = NULL;
    char leaf[VFS_NAME_MAX + 1];
    int rc = resolve_parent(path, &parent, leaf, sizeof(leaf), NULL);
    if (rc != VFS_OK) {
        return rc;
    }
    if ((parent->mount->flags & VFS_MNT_READONLY) != 0U) {
        vfs_node_unref(parent);
        return VFS_ERR_ROFS;
    }
    if (!parent->ops || !parent->ops->create) {
        vfs_node_unref(parent);
        return VFS_ERR_UNSUPPORTED;
    }
    vfs_node_t *created = NULL;
    rc = parent->ops->create(parent, leaf, VFS_NODE_DIR, 0755U, &created);
    if (created) {
        vfs_node_unref(created);
    }
    vfs_node_unref(parent);
    return rc;
}

int vfs_unlink(const char *path) {
    vfs_node_t *parent = NULL;
    char leaf[VFS_NAME_MAX + 1];
    int rc = resolve_parent(path, &parent, leaf, sizeof(leaf), NULL);
    if (rc != VFS_OK) {
        return rc;
    }
    if ((parent->mount->flags & VFS_MNT_READONLY) != 0U) {
        vfs_node_unref(parent);
        return VFS_ERR_ROFS;
    }
    if (!parent->ops || !parent->ops->unlink) {
        vfs_node_unref(parent);
        return VFS_ERR_UNSUPPORTED;
    }
    rc = parent->ops->unlink(parent, leaf);
    vfs_node_unref(parent);
    return rc;
}

int vfs_rmdir(const char *path) {
    vfs_node_t *parent = NULL;
    char leaf[VFS_NAME_MAX + 1];
    int rc = resolve_parent(path, &parent, leaf, sizeof(leaf), NULL);
    if (rc != VFS_OK) {
        return rc;
    }
    if ((parent->mount->flags & VFS_MNT_READONLY) != 0U) {
        vfs_node_unref(parent);
        return VFS_ERR_ROFS;
    }
    if (!parent->ops || !parent->ops->rmdir) {
        vfs_node_unref(parent);
        return VFS_ERR_UNSUPPORTED;
    }
    rc = parent->ops->rmdir(parent, leaf);
    vfs_node_unref(parent);
    return rc;
}

int vfs_rename(const char *old_path, const char *new_path) {
    vfs_node_t *old_parent = NULL;
    vfs_node_t *new_parent = NULL;
    char old_name[VFS_NAME_MAX + 1];
    char new_name[VFS_NAME_MAX + 1];
    char old_drv = 0;
    char new_drv = 0;

    int rc = resolve_parent(old_path, &old_parent, old_name, sizeof(old_name), &old_drv);
    if (rc != VFS_OK) {
        return rc;
    }
    rc = resolve_parent(new_path, &new_parent, new_name, sizeof(new_name), &new_drv);
    if (rc != VFS_OK) {
        vfs_node_unref(old_parent);
        return rc;
    }
    if (old_drv != new_drv || old_parent->mount != new_parent->mount) {
        vfs_node_unref(old_parent);
        vfs_node_unref(new_parent);
        return VFS_ERR_UNSUPPORTED;
    }
    if ((old_parent->mount->flags & VFS_MNT_READONLY) != 0U) {
        vfs_node_unref(old_parent);
        vfs_node_unref(new_parent);
        return VFS_ERR_ROFS;
    }
    if (!old_parent->ops || !old_parent->ops->rename) {
        vfs_node_unref(old_parent);
        vfs_node_unref(new_parent);
        return VFS_ERR_UNSUPPORTED;
    }
    rc = old_parent->ops->rename(old_parent, old_name, new_parent, new_name);
    vfs_node_unref(old_parent);
    vfs_node_unref(new_parent);
    return rc;
}

int vfs_truncate(const char *path, uint64_t new_size) {
    vfs_node_t *node = NULL;
    int rc = resolve_node(path, &node, NULL);
    if (rc != VFS_OK) {
        return rc;
    }
    if (node->type != VFS_NODE_FILE) {
        vfs_node_unref(node);
        return VFS_ERR_ISDIR;
    }
    if ((node->mount->flags & VFS_MNT_READONLY) != 0U) {
        vfs_node_unref(node);
        return VFS_ERR_ROFS;
    }
    if (!node->ops || !node->ops->truncate) {
        vfs_node_unref(node);
        return VFS_ERR_UNSUPPORTED;
    }
    rc = node->ops->truncate(node, new_size);
    vfs_node_unref(node);
    return rc;
}

int vfs_read_all(const char *path, void **out_buf, uint64_t *out_size, uint64_t max_bytes) {
    if (!path || !out_buf || !out_size) {
        return VFS_ERR_INVAL;
    }
    *out_buf = NULL;
    *out_size = 0ULL;
    int fd = vfs_open(path, VFS_O_RDONLY);
    if (fd < 0) {
        return fd;
    }
    vfs_stat_t st;
    int rc = vfs_fstat(fd, &st);
    if (rc != VFS_OK) {
        vfs_close(fd);
        return rc;
    }
    if (st.type == VFS_NODE_DIR) {
        vfs_close(fd);
        return VFS_ERR_ISDIR;
    }
    uint64_t to_read = st.size;
    if (max_bytes > 0ULL && to_read > max_bytes) {
        to_read = max_bytes;
    }
    uint8_t *buf = (uint8_t *)kmalloc((size_t)(to_read + 1ULL));
    if (!buf) {
        vfs_close(fd);
        return VFS_ERR_NOMEM;
    }
    uint64_t got = 0ULL;
    while (got < to_read) {
        int64_t n = vfs_read(fd, buf + got, to_read - got);
        if (n < 0) {
            kfree(buf);
            vfs_close(fd);
            return (int)n;
        }
        if (n == 0) {
            break;
        }
        got += (uint64_t)n;
    }
    buf[got] = '\0';
    vfs_close(fd);
    *out_buf = buf;
    *out_size = got;
    return VFS_OK;
}

int vfs_write_all(const char *path, const void *buf, uint64_t size) {
    if (!path || (!buf && size > 0ULL)) {
        return VFS_ERR_INVAL;
    }
    int fd = vfs_open(path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (fd < 0) {
        return fd;
    }
    uint64_t sent = 0ULL;
    const uint8_t *p = (const uint8_t *)buf;
    while (sent < size) {
        int64_t n = vfs_write(fd, p + sent, size - sent);
        if (n < 0) {
            vfs_close(fd);
            return (int)n;
        }
        sent += (uint64_t)n;
    }
    int rc = vfs_fsync(fd);
    vfs_close(fd);
    return rc;
}

int vfs_copy_file(const char *src_path, const char *dst_path) {
    int sfd = vfs_open(src_path, VFS_O_RDONLY);
    if (sfd < 0) {
        return sfd;
    }
    int dfd = vfs_open(dst_path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (dfd < 0) {
        vfs_close(sfd);
        return dfd;
    }
    uint8_t *buf = (uint8_t *)kmalloc(4096);
    if (!buf) {
        vfs_close(sfd);
        vfs_close(dfd);
        return VFS_ERR_NOMEM;
    }
    int rc = VFS_OK;
    for (;;) {
        int64_t r = vfs_read(sfd, buf, 4096);
        if (r < 0) {
            rc = (int)r;
            break;
        }
        if (r == 0) {
            break;
        }
        uint64_t off = 0ULL;
        while (off < (uint64_t)r) {
            int64_t w = vfs_write(dfd, buf + off, (uint64_t)r - off);
            if (w < 0) {
                rc = (int)w;
                break;
            }
            off += (uint64_t)w;
        }
        if (rc != VFS_OK) {
            break;
        }
    }
    if (rc == VFS_OK) {
        rc = vfs_fsync(dfd);
    }
    kfree(buf);
    vfs_close(sfd);
    vfs_close(dfd);
    return rc;
}
