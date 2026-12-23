#ifndef SWANOS_FS_DEVFS_H
#define SWANOS_FS_DEVFS_H

#include "fs/vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

const vfs_fs_driver_t *devfs_get_driver(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_FS_DEVFS_H */
