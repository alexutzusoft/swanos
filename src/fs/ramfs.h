#ifndef SWANOS_FS_RAMFS_H
#define SWANOS_FS_RAMFS_H

#include "fs/vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RAMFS_DEFAULT_QUOTA (8ULL * 1024ULL * 1024ULL)

const vfs_fs_driver_t *ramfs_get_driver(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_FS_RAMFS_H */
