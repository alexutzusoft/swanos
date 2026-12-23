#ifndef SWANOS_FS_STORAGE_INIT_H
#define SWANOS_FS_STORAGE_INIT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initializes block registry, cache, AHCI, partition scan, VFS, filesystems,
 * auto-mounts C:\, B:\, R:\, V:\, and runs boot self-tests (incl. WAL crash replay). */
bool storage_init(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_FS_STORAGE_INIT_H */
