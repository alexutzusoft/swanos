#ifndef SWANOS_FS_STORAGE_INIT_H
#define SWANOS_FS_STORAGE_INIT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initializes block registry, cache, AHCI/NVMe/IDE/USB-MSC, partition scan, VFS,
 * filesystems, auto-mounts C:\, B:\, R:\, V:\ (+ extra drives on D:\..Z:\),
 * and runs boot self-tests (incl. WAL crash replay). */
bool storage_init(void);

/* Drains queued USB/block hot-plug attach events, scans partitions, and
 * auto-mounts volumes on the first free drive letter in D:\..Z:\. */
void storage_poll(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_FS_STORAGE_INIT_H */
