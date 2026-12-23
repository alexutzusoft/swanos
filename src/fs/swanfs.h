#ifndef SWANOS_FS_SWANFS_H
#define SWANOS_FS_SWANFS_H

#include "drivers/storage/block.h"
#include "fs/vfs.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SWANFS_MAGIC          "SWANFS01"
#define SWANFS_VERSION        1U
#define SWANFS_BLOCK_SIZE     4096U
#define SWANFS_WAL_MAGIC      0x4C415753U /* "SWAL" LE */
#define SWANFS_FLAG_CLEAN     1U
#define SWANFS_FLAG_DIRTY     2U
#define SWANFS_MAX_NAME_LEN   114U
#define SWANFS_INLINE_EXTENTS 4U
#define SWANFS_INDIRECT_MAX   (SWANFS_BLOCK_SIZE / 16U) /* 256 */

#define SWANFS_WAL_BEGIN  1U
#define SWANFS_WAL_DATA   2U
#define SWANFS_WAL_COMMIT 3U

typedef struct __attribute__((packed)) {
    uint64_t start_blk;
    uint32_t count;
    uint32_t reserved;
} swanfs_extent_t;

typedef struct __attribute__((packed)) {
    uint8_t  magic[8];
    uint32_t version;
    uint32_t block_size;
    uint64_t total_blocks;
    uint64_t journal_start;
    uint64_t journal_blocks;
    uint64_t bitmap_start;
    uint64_t bitmap_blocks;
    uint64_t inode_start;
    uint64_t inode_blocks;
    uint64_t data_start;
    uint64_t data_end;
    uint64_t inode_count;
    uint64_t free_blocks;
    uint64_t free_inodes;
    uint64_t last_tx_id;
    uint32_t flags;
    uint32_t crc32c;
    uint8_t  uuid[16];
    char     label[32];
    uint32_t root_ino;
    uint32_t reserved;
} swanfs_sb_t;

typedef struct __attribute__((packed)) {
    uint32_t        mode;
    uint32_t        attrs;
    uint32_t        nlinks;
    uint32_t        type; /* 1=FILE, 2=DIR */
    uint64_t        size;
    uint64_t        blocks;
    uint64_t        ctime;
    uint64_t        mtime;
    uint64_t        atime;
    uint64_t        indirect_blk;
    swanfs_extent_t extents[SWANFS_INLINE_EXTENTS];
} swanfs_inode_t;

typedef struct __attribute__((packed)) {
    uint32_t ino;
    uint32_t type;
    uint32_t name_hash;
    uint8_t  name_len;
    char     name[SWANFS_MAX_NAME_LEN + 1];
} swanfs_dirent_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t rec_type;
    uint64_t tx_id;
    uint64_t target_blk;
    uint32_t data_len;
    uint32_t crc32c;
} swanfs_wal_hdr_t;

const vfs_fs_driver_t *swanfs_get_driver(void);

/* Formats a block device with a fresh SwanFS v1 volume. */
int swanfs_format(blkdev_t *dev, const char *label);

/* Helper exposed for boot self-test: reports last journal replay count on most recent mount. */
uint32_t swanfs_last_replayed_tx_count(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_FS_SWANFS_H */
