#ifndef SWANOS_FS_VFS_H
#define SWANOS_FS_VFS_H

#include "drivers/storage/block.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VFS_NAME_MAX   127
#define VFS_PATH_MAX   260
#define VFS_MAX_FDS    64
#define VFS_NUM_DRIVES 26
#define VFS_MAX_FS     12

/* Error codes (negative on failure, 0 = VFS_OK) */
typedef enum {
    VFS_OK              = 0,
    VFS_ERR_NOENT       = -2,
    VFS_ERR_IO          = -5,
    VFS_ERR_BADF        = -9,
    VFS_ERR_NOMEM       = -12,
    VFS_ERR_BUSY        = -16,
    VFS_ERR_EXIST       = -17,
    VFS_ERR_NOTDIR      = -20,
    VFS_ERR_ISDIR       = -21,
    VFS_ERR_INVAL       = -22,
    VFS_ERR_NOSPC       = -28,
    VFS_ERR_ROFS        = -30,
    VFS_ERR_NAMETOOLONG = -36,
    VFS_ERR_NOTEMPTY    = -39,
    VFS_ERR_UNSUPPORTED = -95,
    VFS_ERR_CORRUPT     = -117,
} vfs_err_t;

/* Open flags */
#define VFS_O_RDONLY    0x0000U
#define VFS_O_WRONLY    0x0001U
#define VFS_O_RDWR      0x0002U
#define VFS_O_ACCMODE   0x0003U
#define VFS_O_CREAT     0x0040U
#define VFS_O_EXCL      0x0080U
#define VFS_O_TRUNC     0x0200U
#define VFS_O_APPEND    0x0400U
#define VFS_O_DIRECTORY 0x1000U

/* Seek origins */
#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

/* Node types */
typedef enum {
    VFS_NODE_UNKNOWN = 0,
    VFS_NODE_FILE    = 1,
    VFS_NODE_DIR     = 2,
    VFS_NODE_CHARDEV = 3,
    VFS_NODE_BLKDEV  = 4,
} vfs_node_type_t;

/* Windows-style file attributes */
#define VFS_ATTR_READONLY  0x01U
#define VFS_ATTR_HIDDEN    0x02U
#define VFS_ATTR_SYSTEM    0x04U
#define VFS_ATTR_DIRECTORY 0x10U
#define VFS_ATTR_ARCHIVE   0x20U

/* Mount flags */
#define VFS_MNT_READONLY 0x01U

typedef struct vfs_node      vfs_node_t;
typedef struct vfs_mount     vfs_mount_t;
typedef struct vfs_fs_driver vfs_fs_driver_t;

typedef struct {
    uint64_t        ino;
    vfs_node_type_t type;
    uint32_t        mode;
    uint32_t        attrs;
    uint64_t        size;
    uint64_t        blocks;
    uint64_t        ctime;
    uint64_t        mtime;
    uint64_t        atime;
} vfs_stat_t;

typedef struct {
    char            name[VFS_NAME_MAX + 1];
    uint64_t        ino;
    vfs_node_type_t type;
    uint32_t        attrs;
    uint64_t        size;
    uint64_t        mtime;
} vfs_dirent_t;

typedef struct {
    char     fs_name[16];
    char     label[32];
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
    uint32_t block_size;
    uint32_t flags;
} vfs_statvfs_t;

typedef struct {
    int  (*lookup)(vfs_node_t *dir, const char *name, vfs_node_t **out);
    int  (*create)(vfs_node_t *dir, const char *name, vfs_node_type_t type,
                   uint32_t mode, vfs_node_t **out);
    int  (*unlink)(vfs_node_t *dir, const char *name);
    int  (*rmdir)(vfs_node_t *dir, const char *name);
    int  (*rename)(vfs_node_t *old_dir, const char *old_name,
                   vfs_node_t *new_dir, const char *new_name);
    int64_t (*read)(vfs_node_t *node, uint64_t offset, void *buf, uint64_t len);
    int64_t (*write)(vfs_node_t *node, uint64_t offset, const void *buf, uint64_t len);
    int  (*truncate)(vfs_node_t *node, uint64_t new_size);
    int  (*readdir)(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out);
    int  (*stat)(vfs_node_t *node, vfs_stat_t *out);
    int  (*sync)(vfs_node_t *node);
    void (*release)(vfs_node_t *node);
} vfs_node_ops_t;

struct vfs_node {
    uint64_t              ino;
    vfs_node_type_t       type;
    uint32_t              mode;
    uint32_t              attrs;
    uint64_t              size;
    uint64_t              ctime;
    uint64_t              mtime;
    uint64_t              atime;
    uint32_t              refcount;
    vfs_mount_t          *mount;
    const vfs_node_ops_t *ops;
    void                 *priv;
};

struct vfs_fs_driver {
    const char *name;
    bool (*probe)(blkdev_t *dev);
    int  (*mount)(vfs_mount_t *mnt, blkdev_t *dev, uint32_t flags, const char *opts);
    int  (*unmount)(vfs_mount_t *mnt);
    int  (*statvfs)(vfs_mount_t *mnt, vfs_statvfs_t *out);
    int  (*sync)(vfs_mount_t *mnt);
};

struct vfs_mount {
    char                   drive; /* 'A'..'Z' */
    char                   fs_name[16];
    char                   label[32];
    uint32_t               flags;
    blkdev_t              *dev;
    const vfs_fs_driver_t *driver;
    vfs_node_t            *root;
    void                  *priv;
};

typedef struct {
    bool        in_use;
    bool        is_dir;
    uint32_t    flags;
    uint64_t    offset;
    uint64_t    dir_index;
    vfs_node_t *node;
} vfs_fd_t;

typedef struct {
    char     current_drive; /* 'A'..'Z', defaults to 'C' */
    char     cwd[VFS_NUM_DRIVES][VFS_PATH_MAX];
    vfs_fd_t fds[VFS_MAX_FDS];
} vfs_context_t;

/* Lifecycle & driver registration */
void vfs_init(void);
int  vfs_register_fs(const vfs_fs_driver_t *drv);
const vfs_fs_driver_t *vfs_find_fs(const char *name);

/* Mount management */
int          vfs_mount(char drive, const char *fs_name, blkdev_t *dev,
                       uint32_t flags, const char *opts);
int          vfs_mount_auto(char drive, blkdev_t *dev, uint32_t flags);
int          vfs_unmount(char drive);
int          vfs_unmount_dev(blkdev_t *dev);
vfs_mount_t *vfs_get_mount(char drive);
int          vfs_statvfs(char drive, vfs_statvfs_t *out);
int          vfs_sync_all(void);
int          vfs_sync_drive(char drive);

/* Context, drive letter & cwd helpers */
vfs_context_t *vfs_kernel_ctx(void);
void           vfs_ctx_init(vfs_context_t *ctx);
char           vfs_get_drive(void);
int            vfs_set_drive(char drive);
int            vfs_getcwd(char *out, size_t cap);
int            vfs_chdir(const char *path);
int            vfs_normalize_path(const char *input, char *out_drive,
                                  char *out_rel, size_t rel_cap);
int            vfs_format_full_path(const char *input, char *out, size_t cap);

/* Vnode refcount helpers */
vfs_node_t *vfs_node_alloc(vfs_mount_t *mnt, vfs_node_type_t type,
                           const vfs_node_ops_t *ops);
void        vfs_node_ref(vfs_node_t *node);
void        vfs_node_unref(vfs_node_t *node);

/* FD operations */
int     vfs_open(const char *path, uint32_t flags);
int     vfs_close(int fd);
int64_t vfs_read(int fd, void *buf, uint64_t len);
int64_t vfs_write(int fd, const void *buf, uint64_t len);
int64_t vfs_seek(int fd, int64_t offset, int whence);
int64_t vfs_tell(int fd);
int     vfs_fstat(int fd, vfs_stat_t *out);
int     vfs_fsync(int fd);

/* Directory iteration */
int vfs_opendir(const char *path);
int vfs_readdir(int dfd, vfs_dirent_t *out);
int vfs_closedir(int dfd);

/* Path operations */
int vfs_stat(const char *path, vfs_stat_t *out);
int vfs_mkdir(const char *path);
int vfs_unlink(const char *path);
int vfs_rmdir(const char *path);
int vfs_rename(const char *old_path, const char *new_path);
int vfs_truncate(const char *path, uint64_t new_size);

/* Convenience helpers */
int vfs_read_all(const char *path, void **out_buf, uint64_t *out_size, uint64_t max_bytes);
int vfs_write_all(const char *path, const void *buf, uint64_t size);
int vfs_copy_file(const char *src_path, const char *dst_path);

/* Utility helpers */
const char *vfs_strerror(int err);
uint64_t    vfs_now_epoch(void);
uint64_t    vfs_datetime_to_epoch(uint16_t year, uint8_t month, uint8_t day,
                                  uint8_t hour, uint8_t min, uint8_t sec);
void        vfs_epoch_to_datetime(uint64_t epoch, uint16_t *year, uint8_t *month,
                                  uint8_t *day, uint8_t *hour, uint8_t *min, uint8_t *sec);
void        vfs_format_epoch(uint64_t epoch, char *buf, size_t cap);
int         vfs_str_eq_ci(const char *a, const char *b);
size_t      vfs_str_copy(char *dst, size_t cap, const char *src);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_FS_VFS_H */
