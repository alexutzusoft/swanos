#ifndef SWANOS_FS_FAT_H
#define SWANOS_FS_FAT_H

#include "fs/vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

const vfs_fs_driver_t *fat_get_driver(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_FS_FAT_H */
