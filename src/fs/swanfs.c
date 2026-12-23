#include "fs/swanfs.h"
#include "drivers/storage/bcache.h"
#include "drivers/storage/crc32.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);
extern int   memcmp(const void *lhs, const void *rhs, size_t count);

_Static_assert(sizeof(swanfs_extent_t) == 16, "swanfs_extent_t must be 16 bytes");
_Static_assert(sizeof(swanfs_inode_t) == 128, "swanfs_inode_t must be 128 bytes");
_Static_assert(sizeof(swanfs_dirent_t) == 128, "swanfs_dirent_t must be 128 bytes");
_Static_assert(sizeof(swanfs_wal_hdr_t) == 32, "swanfs_wal_hdr_t must be 32 bytes");
_Static_assert(offsetof(swanfs_sb_t, crc32c) == 0x7C, "swanfs_sb_t crc32c offset mismatch");

#define SWANFS_INODES_PER_BLK  (SWANFS_BLOCK_SIZE / sizeof(swanfs_inode_t))   /* 32 */
#define SWANFS_DIRENTS_PER_BLK (SWANFS_BLOCK_SIZE / sizeof(swanfs_dirent_t))  /* 32 */
#define SWANFS_TYPE_FILE       1U
#define SWANFS_TYPE_DIR        2U
#define SWANFS_TX_MAX_BLKS     48U

typedef struct {
    uint64_t blk;
    uint8_t *data; /* 4096 bytes */
} wal_entry_t;

typedef struct {
    blkdev_t    *dev;
    swanfs_sb_t  sb;
    bool         readonly;
    uint32_t     replayed_txs;
} swanfs_fs_t;

typedef struct {
    swanfs_fs_t *fs;
    uint64_t     tx_id;
    uint64_t     saved_free_blocks;
    uint64_t     saved_free_inodes;
    uint32_t     count;
    wal_entry_t  entries[SWANFS_TX_MAX_BLKS];
} swanfs_tx_t;

typedef struct {
    uint32_t ino;
} swanfs_node_priv_t;

static uint32_t g_last_replayed_txs = 0U;

uint32_t swanfs_last_replayed_tx_count(void) {
    return g_last_replayed_txs;
}

static char lower_c(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static uint32_t fnv1a_lower(const char *s, size_t len) {
    uint32_t h = 2166136261U;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint32_t)(uint8_t)lower_c(s[i]);
        h *= 16777619U;
    }
    return h;
}

static uint32_t calc_sb_crc(const uint8_t blk[SWANFS_BLOCK_SIZE]) {
    uint8_t copy[SWANFS_BLOCK_SIZE];
    memcpy(copy, blk, SWANFS_BLOCK_SIZE);
    memset(copy + offsetof(swanfs_sb_t, crc32c), 0, 4);
    return crc32c(copy, SWANFS_BLOCK_SIZE);
}

static void pack_sb(const swanfs_sb_t *sb, uint8_t out[SWANFS_BLOCK_SIZE]) {
    memset(out, 0, SWANFS_BLOCK_SIZE);
    memcpy(out, sb, sizeof(*sb));
    uint32_t c = calc_sb_crc(out);
    memcpy(out + offsetof(swanfs_sb_t, crc32c), &c, 4);
}

static bool validate_sb(const uint8_t blk[SWANFS_BLOCK_SIZE], swanfs_sb_t *out) {
    if (memcmp(blk, SWANFS_MAGIC, 8) != 0) {
        return false;
    }
    swanfs_sb_t sb;
    memcpy(&sb, blk, sizeof(sb));
    if (sb.version != SWANFS_VERSION || sb.block_size != SWANFS_BLOCK_SIZE) {
        return false;
    }
    if (sb.total_blocks < 16ULL || sb.data_start >= sb.data_end ||
        sb.data_end >= sb.total_blocks || sb.journal_blocks < 4ULL) {
        return false;
    }
    if (calc_sb_crc(blk) != sb.crc32c) {
        return false;
    }
    *out = sb;
    return true;
}

static uint32_t calc_wal_hdr_crc(const uint8_t blk[SWANFS_BLOCK_SIZE]) {
    uint8_t copy[SWANFS_BLOCK_SIZE];
    memcpy(copy, blk, SWANFS_BLOCK_SIZE);
    memset(copy + offsetof(swanfs_wal_hdr_t, crc32c), 0, 4);
    return crc32c(copy, SWANFS_BLOCK_SIZE);
}

static uint32_t calc_wal_data_crc(const swanfs_wal_hdr_t *hdr, const uint8_t payload[SWANFS_BLOCK_SIZE]) {
    swanfs_wal_hdr_t copy = *hdr;
    copy.crc32c = 0U;
    uint32_t c = crc32c_update(0xFFFFFFFFU, &copy, sizeof(copy));
    c = crc32c_update(c, payload, SWANFS_BLOCK_SIZE);
    return c ^ 0xFFFFFFFFU;
}

/* -------------------------------------------------------------------------
 * Transaction (WAL) helpers
 * ------------------------------------------------------------------------- */

static void tx_init(swanfs_tx_t *tx, swanfs_fs_t *fs) {
    memset(tx, 0, sizeof(*tx));
    tx->fs = fs;
    tx->tx_id = fs->sb.last_tx_id + 1ULL;
    tx->saved_free_blocks = fs->sb.free_blocks;
    tx->saved_free_inodes = fs->sb.free_inodes;
}

static void tx_free(swanfs_tx_t *tx) {
    for (uint32_t i = 0; i < tx->count; ++i) {
        kfree(tx->entries[i].data);
        tx->entries[i].data = NULL;
    }
    tx->count = 0U;
}

static void tx_abort(swanfs_tx_t *tx) {
    if (tx->fs) {
        tx->fs->sb.free_blocks = tx->saved_free_blocks;
        tx->fs->sb.free_inodes = tx->saved_free_inodes;
    }
    tx_free(tx);
}

/* Reads a block respecting any pending in-transaction modifications. */
static int tx_read_blk(swanfs_fs_t *fs, swanfs_tx_t *tx, uint64_t blk, uint8_t out[SWANFS_BLOCK_SIZE]) {
    if (tx) {
        for (uint32_t i = 0; i < tx->count; ++i) {
            if (tx->entries[i].blk == blk) {
                memcpy(out, tx->entries[i].data, SWANFS_BLOCK_SIZE);
                return VFS_OK;
            }
        }
    }
    return (bcache_read(fs->dev, blk, out) == 0) ? VFS_OK : VFS_ERR_IO;
}

/* Stages a modified metadata block into the active WAL transaction. */
static int tx_stage_blk(swanfs_tx_t *tx, uint64_t blk, const uint8_t data[SWANFS_BLOCK_SIZE]) {
    for (uint32_t i = 0; i < tx->count; ++i) {
        if (tx->entries[i].blk == blk) {
            memcpy(tx->entries[i].data, data, SWANFS_BLOCK_SIZE);
            return VFS_OK;
        }
    }
    if (tx->count >= SWANFS_TX_MAX_BLKS) {
        return VFS_ERR_NOSPC;
    }
    uint8_t *copy = (uint8_t *)kmalloc(SWANFS_BLOCK_SIZE);
    if (!copy) {
        return VFS_ERR_NOMEM;
    }
    memcpy(copy, data, SWANFS_BLOCK_SIZE);
    tx->entries[tx->count].blk = blk;
    tx->entries[tx->count].data = copy;
    ++tx->count;
    return VFS_OK;
}

/* Full WAL commit protocol:
 *   BEGIN -> DATA (hdr + post-image) -> Barrier #1 -> COMMIT -> Barrier #2
 *   -> Checkpoint home blocks + primary/backup SB -> Barrier #3
 *   -> Clear journal slot 0 -> Barrier #4. */
static int tx_commit(swanfs_fs_t *fs, swanfs_tx_t *tx) {
    if (fs->readonly) {
        tx_abort(tx);
        return VFS_ERR_ROFS;
    }
    if (tx->count == 0U) {
        return VFS_OK;
    }
    uint64_t needed_slots = 2ULL + (uint64_t)tx->count * 2ULL;
    if (needed_slots > fs->sb.journal_blocks) {
        tx_abort(tx);
        return VFS_ERR_NOSPC;
    }

    uint8_t *blk_buf = (uint8_t *)kmalloc(SWANFS_BLOCK_SIZE);
    if (!blk_buf) {
        tx_abort(tx);
        return VFS_ERR_NOMEM;
    }

    /* 1. Write BEGIN record at journal slot 0. */
    uint64_t jbase = fs->sb.journal_start;
    memset(blk_buf, 0, SWANFS_BLOCK_SIZE);
    swanfs_wal_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = SWANFS_WAL_MAGIC;
    hdr.rec_type = SWANFS_WAL_BEGIN;
    hdr.tx_id = tx->tx_id;
    hdr.data_len = tx->count;
    memcpy(blk_buf, &hdr, sizeof(hdr));
    uint32_t c = calc_wal_hdr_crc(blk_buf);
    memcpy(blk_buf + offsetof(swanfs_wal_hdr_t, crc32c), &c, 4);
    if (bcache_write(fs->dev, jbase, blk_buf, true) != 0) {
        kfree(blk_buf);
        tx_abort(tx);
        return VFS_ERR_IO;
    }

    /* 2. Write each DATA header + post-image pair. */
    uint64_t slot = 1ULL;
    for (uint32_t i = 0; i < tx->count; ++i) {
        memset(blk_buf, 0, SWANFS_BLOCK_SIZE);
        memset(&hdr, 0, sizeof(hdr));
        hdr.magic = SWANFS_WAL_MAGIC;
        hdr.rec_type = SWANFS_WAL_DATA;
        hdr.tx_id = tx->tx_id;
        hdr.target_blk = tx->entries[i].blk;
        hdr.data_len = SWANFS_BLOCK_SIZE;
        hdr.crc32c = calc_wal_data_crc(&hdr, tx->entries[i].data);
        memcpy(blk_buf, &hdr, sizeof(hdr));
        if (bcache_write(fs->dev, jbase + slot, blk_buf, true) != 0 ||
            bcache_write(fs->dev, jbase + slot + 1ULL, tx->entries[i].data, true) != 0) {
            kfree(blk_buf);
            tx_abort(tx);
            return VFS_ERR_IO;
        }
        slot += 2ULL;
    }

    /* Barrier #1: ensure BEGIN + all DATA post-images are durable before COMMIT. */
    if (blk_flush(fs->dev) != 0) {
        kfree(blk_buf);
        tx_abort(tx);
        return VFS_ERR_IO;
    }

    /* 3. Write COMMIT record. */
    memset(blk_buf, 0, SWANFS_BLOCK_SIZE);
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = SWANFS_WAL_MAGIC;
    hdr.rec_type = SWANFS_WAL_COMMIT;
    hdr.tx_id = tx->tx_id;
    hdr.data_len = tx->count;
    memcpy(blk_buf, &hdr, sizeof(hdr));
    c = calc_wal_hdr_crc(blk_buf);
    memcpy(blk_buf + offsetof(swanfs_wal_hdr_t, crc32c), &c, 4);
    if (bcache_write(fs->dev, jbase + slot, blk_buf, true) != 0) {
        kfree(blk_buf);
        tx_abort(tx);
        return VFS_ERR_IO;
    }

    /* Barrier #2: COMMIT is now durable. From here on, crash recovery will replay! */
    if (blk_flush(fs->dev) != 0) {
        kfree(blk_buf);
        tx_abort(tx);
        return VFS_ERR_IO;
    }

    /* 4. Checkpoint all staged blocks to their home locations. */
    for (uint32_t i = 0; i < tx->count; ++i) {
        if (bcache_write(fs->dev, tx->entries[i].blk, tx->entries[i].data, true) != 0) {
            kfree(blk_buf);
            tx_abort(tx);
            return VFS_ERR_IO;
        }
    }

    /* Update primary and backup superblocks. */
    fs->sb.last_tx_id = tx->tx_id;
    fs->sb.flags = SWANFS_FLAG_CLEAN;
    pack_sb(&fs->sb, blk_buf);
    (void)bcache_write(fs->dev, 0ULL, blk_buf, true);
    (void)bcache_write(fs->dev, fs->sb.total_blocks - 1ULL, blk_buf, true);

    /* Barrier #3: home blocks + superblock are durable. */
    (void)blk_flush(fs->dev);

    /* 5. Invalidate journal head so next mount sees an empty journal. */
    memset(blk_buf, 0, SWANFS_BLOCK_SIZE);
    (void)bcache_write(fs->dev, jbase, blk_buf, true);
    (void)blk_flush(fs->dev);

    kfree(blk_buf);
    tx_free(tx);
    return VFS_OK;
}

/* Mount-time WAL recovery: scans journal ring, replays committed valid CRC32C TX,
 * discards uncommitted/corrupt TX, clears journal head, marks CLEAN. */
static int wal_replay(swanfs_fs_t *fs, uint32_t *out_replayed) {
    *out_replayed = 0U;
    uint8_t *hdr_buf = (uint8_t *)kmalloc(SWANFS_BLOCK_SIZE);
    uint8_t *pay_buf = (uint8_t *)kmalloc(SWANFS_BLOCK_SIZE);
    if (!hdr_buf || !pay_buf) {
        kfree(hdr_buf);
        kfree(pay_buf);
        return VFS_ERR_NOMEM;
    }

    uint64_t jbase = fs->sb.journal_start;
    uint64_t jlen = fs->sb.journal_blocks;
    uint64_t slot = 0ULL;
    uint32_t replayed = 0U;

    while (slot + 2ULL < jlen) {
        if (bcache_read(fs->dev, jbase + slot, hdr_buf) != 0) {
            break;
        }
        swanfs_wal_hdr_t bh;
        memcpy(&bh, hdr_buf, sizeof(bh));
        if (bh.magic != SWANFS_WAL_MAGIC || bh.rec_type != SWANFS_WAL_BEGIN) {
            break;
        }
        if (calc_wal_hdr_crc(hdr_buf) != bh.crc32c) {
            break;
        }
        uint32_t expected = bh.data_len;
        if (expected == 0U || expected > SWANFS_TX_MAX_BLKS) {
            break;
        }
        uint64_t commit_slot = slot + 1ULL + (uint64_t)expected * 2ULL;
        if (commit_slot >= jlen) {
            break;
        }

        /* Verify COMMIT record first before applying any post-images. */
        if (bcache_read(fs->dev, jbase + commit_slot, hdr_buf) != 0) {
            break;
        }
        swanfs_wal_hdr_t ch;
        memcpy(&ch, hdr_buf, sizeof(ch));
        if (ch.magic != SWANFS_WAL_MAGIC || ch.rec_type != SWANFS_WAL_COMMIT ||
            ch.tx_id != bh.tx_id || ch.data_len != expected ||
            calc_wal_hdr_crc(hdr_buf) != ch.crc32c) {
            /* Uncommitted / torn TX — discard! */
            break;
        }

        /* Verify CRC32C of every DATA pair before applying. */
        bool all_valid = true;
        for (uint32_t i = 0; i < expected; ++i) {
            uint64_t ds = slot + 1ULL + (uint64_t)i * 2ULL;
            if (bcache_read(fs->dev, jbase + ds, hdr_buf) != 0 ||
                bcache_read(fs->dev, jbase + ds + 1ULL, pay_buf) != 0) {
                all_valid = false;
                break;
            }
            swanfs_wal_hdr_t dh;
            memcpy(&dh, hdr_buf, sizeof(dh));
            if (dh.magic != SWANFS_WAL_MAGIC || dh.rec_type != SWANFS_WAL_DATA ||
                dh.tx_id != bh.tx_id || dh.data_len != SWANFS_BLOCK_SIZE ||
                dh.target_blk == 0ULL || dh.target_blk >= fs->sb.total_blocks - 1ULL ||
                calc_wal_data_crc(&dh, pay_buf) != dh.crc32c) {
                all_valid = false;
                break;
            }
        }
        if (!all_valid) {
            break;
        }

        /* Apply post-images to home blocks. */
        for (uint32_t i = 0; i < expected; ++i) {
            uint64_t ds = slot + 1ULL + (uint64_t)i * 2ULL;
            (void)bcache_read(fs->dev, jbase + ds, hdr_buf);
            (void)bcache_read(fs->dev, jbase + ds + 1ULL, pay_buf);
            swanfs_wal_hdr_t dh;
            memcpy(&dh, hdr_buf, sizeof(dh));
            (void)bcache_write(fs->dev, dh.target_blk, pay_buf, true);
        }
        if (bh.tx_id > fs->sb.last_tx_id) {
            fs->sb.last_tx_id = bh.tx_id;
        }
        ++replayed;
        slot = commit_slot + 1ULL;
    }

    /* Reset journal slot 0 if anything was present or FS was dirty. */
    if (replayed > 0U || fs->sb.flags != SWANFS_FLAG_CLEAN) {
        if (!fs->readonly) {
            fs->sb.flags = SWANFS_FLAG_CLEAN;
            pack_sb(&fs->sb, hdr_buf);
            (void)bcache_write(fs->dev, 0ULL, hdr_buf, true);
            (void)bcache_write(fs->dev, fs->sb.total_blocks - 1ULL, hdr_buf, true);
            memset(hdr_buf, 0, SWANFS_BLOCK_SIZE);
            (void)bcache_write(fs->dev, jbase, hdr_buf, true);
            (void)blk_flush(fs->dev);
        }
    } else if (bcache_read(fs->dev, jbase, hdr_buf) == 0) {
        swanfs_wal_hdr_t bh;
        memcpy(&bh, hdr_buf, sizeof(bh));
        if (bh.magic == SWANFS_WAL_MAGIC && !fs->readonly) {
            /* Leftover torn BEGIN without COMMIT: clear it. */
            memset(hdr_buf, 0, SWANFS_BLOCK_SIZE);
            (void)bcache_write(fs->dev, jbase, hdr_buf, true);
            (void)blk_flush(fs->dev);
        }
    }

    kfree(hdr_buf);
    kfree(pay_buf);
    *out_replayed = replayed;
    return VFS_OK;
}

/* -------------------------------------------------------------------------
 * Bitmap, Inode, and Extent helpers
 * ------------------------------------------------------------------------- */

static int bmp_set(swanfs_fs_t *fs, swanfs_tx_t *tx, uint64_t blk, bool used) {
    if (blk < fs->sb.data_start || blk >= fs->sb.data_end) {
        return VFS_ERR_INVAL;
    }
    uint64_t bm_blk = fs->sb.bitmap_start + (blk / (SWANFS_BLOCK_SIZE * 8ULL));
    uint32_t bit_idx = (uint32_t)(blk % (SWANFS_BLOCK_SIZE * 8ULL));
    uint8_t buf[SWANFS_BLOCK_SIZE];
    int rc = tx_read_blk(fs, tx, bm_blk, buf);
    if (rc != VFS_OK) return rc;
    uint8_t mask = (uint8_t)(1U << (bit_idx & 7U));
    bool was_used = (buf[bit_idx >> 3] & mask) != 0U;
    if (used && !was_used) {
        buf[bit_idx >> 3] |= mask;
        if (fs->sb.free_blocks > 0ULL) --fs->sb.free_blocks;
        return tx_stage_blk(tx, bm_blk, buf);
    } else if (!used && was_used) {
        buf[bit_idx >> 3] &= (uint8_t)~mask;
        ++fs->sb.free_blocks;
        return tx_stage_blk(tx, bm_blk, buf);
    }
    return VFS_OK;
}

static int alloc_block(swanfs_fs_t *fs, swanfs_tx_t *tx, uint64_t *out_blk) {
    uint8_t buf[SWANFS_BLOCK_SIZE];
    for (uint64_t b = fs->sb.data_start; b < fs->sb.data_end; ++b) {
        uint64_t bm_blk = fs->sb.bitmap_start + (b / (SWANFS_BLOCK_SIZE * 8ULL));
        uint32_t bit_idx = (uint32_t)(b % (SWANFS_BLOCK_SIZE * 8ULL));
        if (tx_read_blk(fs, tx, bm_blk, buf) != VFS_OK) {
            return VFS_ERR_IO;
        }
        if ((buf[bit_idx >> 3] & (uint8_t)(1U << (bit_idx & 7U))) == 0U) {
            buf[bit_idx >> 3] |= (uint8_t)(1U << (bit_idx & 7U));
            if (fs->sb.free_blocks > 0ULL) --fs->sb.free_blocks;
            int rc = tx_stage_blk(tx, bm_blk, buf);
            if (rc != VFS_OK) return rc;
            *out_blk = b;
            return VFS_OK;
        }
    }
    return VFS_ERR_NOSPC;
}

static int read_inode(swanfs_fs_t *fs, swanfs_tx_t *tx, uint32_t ino, swanfs_inode_t *out) {
    if (ino == 0U || (uint64_t)ino >= fs->sb.inode_count) {
        return VFS_ERR_INVAL;
    }
    uint64_t blk = fs->sb.inode_start + (uint64_t)(ino / SWANFS_INODES_PER_BLK);
    uint32_t off = (uint32_t)((ino % SWANFS_INODES_PER_BLK) * sizeof(swanfs_inode_t));
    uint8_t buf[SWANFS_BLOCK_SIZE];
    int rc = tx_read_blk(fs, tx, blk, buf);
    if (rc != VFS_OK) return rc;
    memcpy(out, buf + off, sizeof(*out));
    return VFS_OK;
}

static int write_inode(swanfs_fs_t *fs, swanfs_tx_t *tx, uint32_t ino, const swanfs_inode_t *in) {
    if (ino == 0U || (uint64_t)ino >= fs->sb.inode_count) {
        return VFS_ERR_INVAL;
    }
    uint64_t blk = fs->sb.inode_start + (uint64_t)(ino / SWANFS_INODES_PER_BLK);
    uint32_t off = (uint32_t)((ino % SWANFS_INODES_PER_BLK) * sizeof(swanfs_inode_t));
    uint8_t buf[SWANFS_BLOCK_SIZE];
    int rc = tx_read_blk(fs, tx, blk, buf);
    if (rc != VFS_OK) return rc;
    memcpy(buf + off, in, sizeof(*in));
    return tx_stage_blk(tx, blk, buf);
}

static int alloc_inode(swanfs_fs_t *fs, swanfs_tx_t *tx, uint32_t *out_ino) {
    uint8_t buf[SWANFS_BLOCK_SIZE];
    for (uint32_t ino = 2U; (uint64_t)ino < fs->sb.inode_count; ++ino) {
        uint64_t blk = fs->sb.inode_start + (uint64_t)(ino / SWANFS_INODES_PER_BLK);
        uint32_t off = (uint32_t)((ino % SWANFS_INODES_PER_BLK) * sizeof(swanfs_inode_t));
        int rc = tx_read_blk(fs, tx, blk, buf);
        if (rc != VFS_OK) return rc;
        swanfs_inode_t tmp;
        memcpy(&tmp, buf + off, sizeof(tmp));
        if (tmp.type == 0U && tmp.nlinks == 0U) {
            if (fs->sb.free_inodes > 0ULL) --fs->sb.free_inodes;
            *out_ino = ino;
            return VFS_OK;
        }
    }
    return VFS_ERR_NOSPC;
}

static int extent_map_block(swanfs_fs_t *fs, swanfs_tx_t *tx,
                            const swanfs_inode_t *in, uint64_t logical_blk,
                            uint64_t *out_phys_blk) {
    uint64_t cur = 0ULL;
    for (uint32_t i = 0; i < SWANFS_INLINE_EXTENTS; ++i) {
        if (in->extents[i].start_blk == 0ULL || in->extents[i].count == 0U) {
            continue;
        }
        if (logical_blk < cur + in->extents[i].count) {
            *out_phys_blk = in->extents[i].start_blk + (logical_blk - cur);
            return VFS_OK;
        }
        cur += in->extents[i].count;
    }
    if (in->indirect_blk != 0ULL) {
        uint8_t ibuf[SWANFS_BLOCK_SIZE];
        int rc = tx_read_blk(fs, tx, in->indirect_blk, ibuf);
        if (rc != VFS_OK) return rc;
        const swanfs_extent_t *exts = (const swanfs_extent_t *)ibuf;
        for (uint32_t i = 0; i < SWANFS_INDIRECT_MAX; ++i) {
            if (exts[i].start_blk == 0ULL || exts[i].count == 0U) {
                continue;
            }
            if (logical_blk < cur + exts[i].count) {
                *out_phys_blk = exts[i].start_blk + (logical_blk - cur);
                return VFS_OK;
            }
            cur += exts[i].count;
        }
    }
    *out_phys_blk = 0ULL;
    return VFS_OK;
}

static int inode_append_block(swanfs_fs_t *fs, swanfs_tx_t *tx,
                              swanfs_inode_t *in, uint64_t phys_blk) {
    /* Try coalescing or filling inline extents. */
    for (uint32_t i = 0; i < SWANFS_INLINE_EXTENTS; ++i) {
        if (in->extents[i].start_blk != 0ULL &&
            in->extents[i].start_blk + in->extents[i].count == phys_blk) {
            ++in->extents[i].count;
            ++in->blocks;
            return VFS_OK;
        }
        if (in->extents[i].start_blk == 0ULL) {
            in->extents[i].start_blk = phys_blk;
            in->extents[i].count = 1U;
            in->extents[i].reserved = 0U;
            ++in->blocks;
            return VFS_OK;
        }
    }

    /* Fall back to indirect extent block. */
    uint8_t ibuf[SWANFS_BLOCK_SIZE];
    if (in->indirect_blk == 0ULL) {
        uint64_t iblk = 0ULL;
        int rc = alloc_block(fs, tx, &iblk);
        if (rc != VFS_OK) return rc;
        in->indirect_blk = iblk;
        memset(ibuf, 0, sizeof(ibuf));
    } else {
        int rc = tx_read_blk(fs, tx, in->indirect_blk, ibuf);
        if (rc != VFS_OK) return rc;
    }
    swanfs_extent_t *exts = (swanfs_extent_t *)ibuf;
    for (uint32_t i = 0; i < SWANFS_INDIRECT_MAX; ++i) {
        if (exts[i].start_blk != 0ULL &&
            exts[i].start_blk + exts[i].count == phys_blk) {
            ++exts[i].count;
            ++in->blocks;
            return tx_stage_blk(tx, in->indirect_blk, ibuf);
        }
        if (exts[i].start_blk == 0ULL) {
            exts[i].start_blk = phys_blk;
            exts[i].count = 1U;
            exts[i].reserved = 0U;
            ++in->blocks;
            return tx_stage_blk(tx, in->indirect_blk, ibuf);
        }
    }
    return VFS_ERR_NOSPC;
}

static int inode_free_all_blocks(swanfs_fs_t *fs, swanfs_tx_t *tx, swanfs_inode_t *in) {
    for (uint32_t i = 0; i < SWANFS_INLINE_EXTENTS; ++i) {
        for (uint32_t j = 0; j < in->extents[i].count; ++j) {
            (void)bmp_set(fs, tx, in->extents[i].start_blk + j, false);
        }
        in->extents[i].start_blk = 0ULL;
        in->extents[i].count = 0U;
    }
    if (in->indirect_blk != 0ULL) {
        uint8_t ibuf[SWANFS_BLOCK_SIZE];
        if (tx_read_blk(fs, tx, in->indirect_blk, ibuf) == VFS_OK) {
            const swanfs_extent_t *exts = (const swanfs_extent_t *)ibuf;
            for (uint32_t i = 0; i < SWANFS_INDIRECT_MAX; ++i) {
                for (uint32_t j = 0; j < exts[i].count; ++j) {
                    (void)bmp_set(fs, tx, exts[i].start_blk + j, false);
                }
            }
        }
        (void)bmp_set(fs, tx, in->indirect_blk, false);
        in->indirect_blk = 0ULL;
    }
    in->blocks = 0ULL;
    return VFS_OK;
}

/* -------------------------------------------------------------------------
 * Directory helpers
 * ------------------------------------------------------------------------- */

static int dir_find_entry(swanfs_fs_t *fs, swanfs_tx_t *tx,
                          const swanfs_inode_t *dir_in, const char *name,
                          uint64_t *out_blk, uint32_t *out_slot, swanfs_dirent_t *out_de) {
    size_t nlen = 0;
    while (name[nlen]) ++nlen;
    uint32_t hash = fnv1a_lower(name, nlen);
    uint8_t buf[SWANFS_BLOCK_SIZE];

    for (uint64_t lb = 0ULL; lb < dir_in->blocks; ++lb) {
        uint64_t pblk = 0ULL;
        if (extent_map_block(fs, tx, dir_in, lb, &pblk) != VFS_OK || pblk == 0ULL) {
            continue;
        }
        if (tx_read_blk(fs, tx, pblk, buf) != VFS_OK) {
            return VFS_ERR_IO;
        }
        const swanfs_dirent_t *ents = (const swanfs_dirent_t *)buf;
        for (uint32_t i = 0; i < SWANFS_DIRENTS_PER_BLK; ++i) {
            if (ents[i].ino == 0U || ents[i].name_hash != hash || ents[i].name_len != nlen) {
                continue;
            }
            if (vfs_str_eq_ci(ents[i].name, name)) {
                if (out_blk)  *out_blk = pblk;
                if (out_slot) *out_slot = i;
                if (out_de)   *out_de = ents[i];
                return VFS_OK;
            }
        }
    }
    return VFS_ERR_NOENT;
}

static int dir_add_entry(swanfs_fs_t *fs, swanfs_tx_t *tx,
                         uint32_t dir_ino, swanfs_inode_t *dir_in,
                         const char *name, uint32_t child_ino, uint32_t child_type) {
    size_t nlen = 0;
    while (name[nlen]) ++nlen;
    if (nlen == 0 || nlen > SWANFS_MAX_NAME_LEN) {
        return VFS_ERR_NAMETOOLONG;
    }

    swanfs_dirent_t de;
    memset(&de, 0, sizeof(de));
    de.ino = child_ino;
    de.type = child_type;
    de.name_hash = fnv1a_lower(name, nlen);
    de.name_len = (uint8_t)nlen;
    memcpy(de.name, name, nlen);
    de.name[nlen] = '\0';

    uint8_t buf[SWANFS_BLOCK_SIZE];
    for (uint64_t lb = 0ULL; lb < dir_in->blocks; ++lb) {
        uint64_t pblk = 0ULL;
        if (extent_map_block(fs, tx, dir_in, lb, &pblk) != VFS_OK || pblk == 0ULL) {
            continue;
        }
        int rc = tx_read_blk(fs, tx, pblk, buf);
        if (rc != VFS_OK) return rc;
        swanfs_dirent_t *ents = (swanfs_dirent_t *)buf;
        for (uint32_t i = 0; i < SWANFS_DIRENTS_PER_BLK; ++i) {
            if (ents[i].ino == 0U) {
                ents[i] = de;
                dir_in->mtime = vfs_now_epoch();
                rc = tx_stage_blk(tx, pblk, buf);
                if (rc != VFS_OK) return rc;
                return write_inode(fs, tx, dir_ino, dir_in);
            }
        }
    }

    /* Allocate a new directory block. */
    uint64_t new_blk = 0ULL;
    int rc = alloc_block(fs, tx, &new_blk);
    if (rc != VFS_OK) return rc;
    memset(buf, 0, sizeof(buf));
    memcpy(buf, &de, sizeof(de));
    rc = tx_stage_blk(tx, new_blk, buf);
    if (rc != VFS_OK) return rc;
    rc = inode_append_block(fs, tx, dir_in, new_blk);
    if (rc != VFS_OK) return rc;
    dir_in->size = dir_in->blocks * SWANFS_BLOCK_SIZE;
    dir_in->mtime = vfs_now_epoch();
    return write_inode(fs, tx, dir_ino, dir_in);
}

static bool dir_is_empty(swanfs_fs_t *fs, swanfs_tx_t *tx, const swanfs_inode_t *dir_in) {
    uint8_t buf[SWANFS_BLOCK_SIZE];
    for (uint64_t lb = 0ULL; lb < dir_in->blocks; ++lb) {
        uint64_t pblk = 0ULL;
        if (extent_map_block(fs, tx, dir_in, lb, &pblk) != VFS_OK || pblk == 0ULL) {
            continue;
        }
        if (tx_read_blk(fs, tx, pblk, buf) != VFS_OK) {
            return false;
        }
        const swanfs_dirent_t *ents = (const swanfs_dirent_t *)buf;
        for (uint32_t i = 0; i < SWANFS_DIRENTS_PER_BLK; ++i) {
            if (ents[i].ino != 0U) {
                return false;
            }
        }
    }
    return true;
}

/* -------------------------------------------------------------------------
 * VFS node ops
 * ------------------------------------------------------------------------- */

static const vfs_node_ops_t g_swan_ops;

static vfs_node_t *swan_wrap(vfs_mount_t *mnt, uint32_t ino, const swanfs_inode_t *in) {
    vfs_node_type_t vt = (in->type == SWANFS_TYPE_DIR) ? VFS_NODE_DIR : VFS_NODE_FILE;
    vfs_node_t *vn = vfs_node_alloc(mnt, vt, &g_swan_ops);
    swanfs_node_priv_t *np = (swanfs_node_priv_t *)kcalloc(1, sizeof(swanfs_node_priv_t));
    if (!vn || !np) {
        if (vn) vfs_node_unref(vn);
        kfree(np);
        return NULL;
    }
    np->ino = ino;
    vn->ino = ino;
    vn->mode = in->mode;
    vn->attrs = in->attrs;
    vn->size = in->size;
    vn->ctime = in->ctime;
    vn->mtime = in->mtime;
    vn->atime = in->atime;
    vn->priv = np;
    return vn;
}

static int swan_lookup(vfs_node_t *dir, const char *name, vfs_node_t **out) {
    swanfs_fs_t *fs = (swanfs_fs_t *)dir->mount->priv;
    swanfs_node_priv_t *dp = (swanfs_node_priv_t *)dir->priv;
    swanfs_inode_t dir_in;
    int rc = read_inode(fs, NULL, dp->ino, &dir_in);
    if (rc != VFS_OK) return rc;
    swanfs_dirent_t de;
    rc = dir_find_entry(fs, NULL, &dir_in, name, NULL, NULL, &de);
    if (rc != VFS_OK) return rc;
    swanfs_inode_t child_in;
    rc = read_inode(fs, NULL, de.ino, &child_in);
    if (rc != VFS_OK) return rc;
    vfs_node_t *vn = swan_wrap(dir->mount, de.ino, &child_in);
    if (!vn) return VFS_ERR_NOMEM;
    *out = vn;
    return VFS_OK;
}

static int swan_create(vfs_node_t *dir, const char *name, vfs_node_type_t type,
                       uint32_t mode, vfs_node_t **out) {
    swanfs_fs_t *fs = (swanfs_fs_t *)dir->mount->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    if (type != VFS_NODE_FILE && type != VFS_NODE_DIR) return VFS_ERR_UNSUPPORTED;
    size_t nlen = 0;
    while (name[nlen]) ++nlen;
    if (nlen == 0 || nlen > SWANFS_MAX_NAME_LEN) return VFS_ERR_NAMETOOLONG;

    swanfs_node_priv_t *dp = (swanfs_node_priv_t *)dir->priv;
    swanfs_inode_t dir_in;
    int rc = read_inode(fs, NULL, dp->ino, &dir_in);
    if (rc != VFS_OK) return rc;
    if (dir_find_entry(fs, NULL, &dir_in, name, NULL, NULL, NULL) == VFS_OK) {
        return VFS_ERR_EXIST;
    }

    swanfs_tx_t tx;
    tx_init(&tx, fs);

    uint32_t new_ino = 0U;
    rc = alloc_inode(fs, &tx, &new_ino);
    if (rc != VFS_OK) {
        tx_abort(&tx);
        return rc;
    }

    uint64_t now = vfs_now_epoch();
    swanfs_inode_t child;
    memset(&child, 0, sizeof(child));
    child.mode = mode;
    child.attrs = (type == VFS_NODE_DIR) ? VFS_ATTR_DIRECTORY : VFS_ATTR_ARCHIVE;
    child.nlinks = 1U;
    child.type = (type == VFS_NODE_DIR) ? SWANFS_TYPE_DIR : SWANFS_TYPE_FILE;
    child.ctime = now;
    child.mtime = now;
    child.atime = now;

    rc = write_inode(fs, &tx, new_ino, &child);
    if (rc == VFS_OK) {
        rc = dir_add_entry(fs, &tx, dp->ino, &dir_in, name, new_ino, child.type);
    }
    if (rc != VFS_OK) {
        tx_abort(&tx);
        return rc;
    }
    rc = tx_commit(fs, &tx);
    if (rc != VFS_OK) return rc;

    vfs_node_t *vn = swan_wrap(dir->mount, new_ino, &child);
    if (!vn) return VFS_ERR_NOMEM;
    *out = vn;
    return VFS_OK;
}

static int swan_unlink_or_rmdir(vfs_node_t *dir, const char *name, bool want_dir) {
    swanfs_fs_t *fs = (swanfs_fs_t *)dir->mount->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    swanfs_node_priv_t *dp = (swanfs_node_priv_t *)dir->priv;

    swanfs_inode_t dir_in;
    int rc = read_inode(fs, NULL, dp->ino, &dir_in);
    if (rc != VFS_OK) return rc;

    uint64_t de_blk = 0ULL;
    uint32_t de_slot = 0U;
    swanfs_dirent_t de;
    rc = dir_find_entry(fs, NULL, &dir_in, name, &de_blk, &de_slot, &de);
    if (rc != VFS_OK) return rc;

    swanfs_inode_t target;
    rc = read_inode(fs, NULL, de.ino, &target);
    if (rc != VFS_OK) return rc;

    if (want_dir) {
        if (target.type != SWANFS_TYPE_DIR) return VFS_ERR_NOTDIR;
        if (!dir_is_empty(fs, NULL, &target)) return VFS_ERR_NOTEMPTY;
    } else {
        if (target.type == SWANFS_TYPE_DIR) return VFS_ERR_ISDIR;
    }

    swanfs_tx_t tx;
    tx_init(&tx, fs);

    uint8_t buf[SWANFS_BLOCK_SIZE];
    rc = tx_read_blk(fs, &tx, de_blk, buf);
    if (rc != VFS_OK) { tx_abort(&tx); return rc; }
    swanfs_dirent_t *ents = (swanfs_dirent_t *)buf;
    memset(&ents[de_slot], 0, sizeof(swanfs_dirent_t));
    rc = tx_stage_blk(&tx, de_blk, buf);
    if (rc != VFS_OK) { tx_abort(&tx); return rc; }

    rc = inode_free_all_blocks(fs, &tx, &target);
    if (rc == VFS_OK) {
        memset(&target, 0, sizeof(target));
        ++fs->sb.free_inodes;
        rc = write_inode(fs, &tx, de.ino, &target);
    }
    if (rc == VFS_OK) {
        dir_in.mtime = vfs_now_epoch();
        rc = write_inode(fs, &tx, dp->ino, &dir_in);
    }
    if (rc != VFS_OK) { tx_abort(&tx); return rc; }
    return tx_commit(fs, &tx);
}

static int swan_unlink(vfs_node_t *dir, const char *name) {
    return swan_unlink_or_rmdir(dir, name, false);
}

static int swan_rmdir(vfs_node_t *dir, const char *name) {
    return swan_unlink_or_rmdir(dir, name, true);
}

static bool swan_is_descendant(swanfs_fs_t *fs, uint32_t ancestor_ino, uint32_t target_ino) {
    if (ancestor_ino == target_ino) {
        return true;
    }
    uint32_t stack[64];
    int sp = 0;
    stack[sp++] = ancestor_ino;
    uint8_t *buf = (uint8_t *)kmalloc(SWANFS_BLOCK_SIZE);
    if (!buf) {
        return false;
    }
    bool found = false;
    while (sp > 0 && !found) {
        uint32_t cur = stack[--sp];
        swanfs_inode_t in;
        if (read_inode(fs, NULL, cur, &in) != VFS_OK || in.type != SWANFS_TYPE_DIR) {
            continue;
        }
        for (uint64_t lb = 0ULL; lb < in.blocks && !found; ++lb) {
            uint64_t pblk = 0ULL;
            if (extent_map_block(fs, NULL, &in, lb, &pblk) != VFS_OK || pblk == 0ULL) {
                continue;
            }
            if (bcache_read(fs->dev, pblk, buf) != 0) {
                continue;
            }
            const swanfs_dirent_t *ents = (const swanfs_dirent_t *)buf;
            for (uint32_t i = 0; i < SWANFS_DIRENTS_PER_BLK; ++i) {
                if (ents[i].ino == 0U || ents[i].type != SWANFS_TYPE_DIR) {
                    continue;
                }
                if (ents[i].ino == target_ino) {
                    found = true;
                    break;
                }
                if (sp < 64) {
                    stack[sp++] = ents[i].ino;
                }
            }
        }
    }
    kfree(buf);
    return found;
}

static int swan_rename(vfs_node_t *old_dir, const char *old_name,
                       vfs_node_t *new_dir, const char *new_name) {
    swanfs_fs_t *fs = (swanfs_fs_t *)old_dir->mount->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    swanfs_node_priv_t *odp = (swanfs_node_priv_t *)old_dir->priv;
    swanfs_node_priv_t *ndp = (swanfs_node_priv_t *)new_dir->priv;

    swanfs_inode_t old_in, new_in;
    int rc = read_inode(fs, NULL, odp->ino, &old_in);
    if (rc != VFS_OK) return rc;
    rc = read_inode(fs, NULL, ndp->ino, &new_in);
    if (rc != VFS_OK) return rc;

    uint64_t src_blk = 0ULL;
    uint32_t src_slot = 0U;
    swanfs_dirent_t src_de;
    rc = dir_find_entry(fs, NULL, &old_in, old_name, &src_blk, &src_slot, &src_de);
    if (rc != VFS_OK) return rc;

    if (src_de.type == SWANFS_TYPE_DIR && swan_is_descendant(fs, src_de.ino, ndp->ino)) {
        return VFS_ERR_INVAL;
    }

    uint64_t dst_blk = 0ULL;
    uint32_t dst_slot = 0U;
    swanfs_dirent_t dst_de;
    bool dst_exists = (dir_find_entry(fs, NULL, &new_in, new_name, &dst_blk, &dst_slot, &dst_de) == VFS_OK);

    swanfs_tx_t tx;
    tx_init(&tx, fs);

    if (dst_exists && dst_de.ino != src_de.ino) {
        swanfs_inode_t di;
        rc = read_inode(fs, &tx, dst_de.ino, &di);
        if (rc != VFS_OK) { tx_abort(&tx); return rc; }
        if (di.type == SWANFS_TYPE_DIR) { tx_abort(&tx); return VFS_ERR_EXIST; }
        (void)inode_free_all_blocks(fs, &tx, &di);
        memset(&di, 0, sizeof(di));
        ++fs->sb.free_inodes;
        (void)write_inode(fs, &tx, dst_de.ino, &di);

        uint8_t buf[SWANFS_BLOCK_SIZE];
        rc = tx_read_blk(fs, &tx, dst_blk, buf);
        if (rc != VFS_OK) { tx_abort(&tx); return rc; }
        memset(&((swanfs_dirent_t *)buf)[dst_slot], 0, sizeof(swanfs_dirent_t));
        rc = tx_stage_blk(&tx, dst_blk, buf);
        if (rc != VFS_OK) { tx_abort(&tx); return rc; }
    }

    uint8_t sbuf[SWANFS_BLOCK_SIZE];
    rc = tx_read_blk(fs, &tx, src_blk, sbuf);
    if (rc != VFS_OK) { tx_abort(&tx); return rc; }
    memset(&((swanfs_dirent_t *)sbuf)[src_slot], 0, sizeof(swanfs_dirent_t));
    rc = tx_stage_blk(&tx, src_blk, sbuf);
    if (rc != VFS_OK) { tx_abort(&tx); return rc; }

    rc = dir_add_entry(fs, &tx, ndp->ino, &new_in, new_name, src_de.ino, src_de.type);
    if (rc != VFS_OK) { tx_abort(&tx); return rc; }

    if (odp->ino != ndp->ino) {
        old_in.mtime = vfs_now_epoch();
        rc = write_inode(fs, &tx, odp->ino, &old_in);
        if (rc != VFS_OK) { tx_abort(&tx); return rc; }
    }
    return tx_commit(fs, &tx);
}

static int64_t swan_read(vfs_node_t *node, uint64_t offset, void *buf, uint64_t len) {
    swanfs_fs_t *fs = (swanfs_fs_t *)node->mount->priv;
    swanfs_node_priv_t *np = (swanfs_node_priv_t *)node->priv;
    swanfs_inode_t in;
    int rc = read_inode(fs, NULL, np->ino, &in);
    if (rc != VFS_OK) return rc;
    if (offset >= in.size || len == 0ULL) return 0;

    uint64_t rem = in.size - offset;
    if (rem > len) rem = len;
    uint64_t done = 0ULL;
    uint8_t *dst = (uint8_t *)buf;
    uint8_t blk_buf[SWANFS_BLOCK_SIZE];

    while (rem > 0ULL) {
        uint64_t lb = (offset + done) / SWANFS_BLOCK_SIZE;
        uint32_t in_blk = (uint32_t)((offset + done) % SWANFS_BLOCK_SIZE);
        uint32_t chunk = SWANFS_BLOCK_SIZE - in_blk;
        if ((uint64_t)chunk > rem) chunk = (uint32_t)rem;

        uint64_t pblk = 0ULL;
        rc = extent_map_block(fs, NULL, &in, lb, &pblk);
        if (rc != VFS_OK) return (done > 0ULL) ? (int64_t)done : rc;
        if (pblk == 0ULL) {
            memset(dst, 0, chunk);
        } else {
            if (bcache_read(fs->dev, pblk, blk_buf) != 0) {
                return (done > 0ULL) ? (int64_t)done : VFS_ERR_IO;
            }
            memcpy(dst, blk_buf + in_blk, chunk);
        }
        dst += chunk;
        done += chunk;
        rem -= chunk;
    }
    return (int64_t)done;
}

static int64_t swan_write(vfs_node_t *node, uint64_t offset, const void *buf, uint64_t len) {
    swanfs_fs_t *fs = (swanfs_fs_t *)node->mount->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    if (len == 0ULL) return 0;

    swanfs_node_priv_t *np = (swanfs_node_priv_t *)node->priv;
    swanfs_inode_t in;
    int rc = read_inode(fs, NULL, np->ino, &in);
    if (rc != VFS_OK) return rc;

    const uint8_t *src = (const uint8_t *)buf;
    uint64_t done = 0ULL;
    uint8_t blk_buf[SWANFS_BLOCK_SIZE];

    /* Process in chunks so WAL transaction never overflows SWANFS_TX_MAX_BLKS. */
    while (done < len) {
        swanfs_tx_t tx;
        tx_init(&tx, fs);

        uint64_t chunk_done = 0ULL;
        uint32_t blocks_added = 0U;
        while (done + chunk_done < len && blocks_added < 16U) {
            uint64_t pos = offset + done + chunk_done;
            uint64_t lb = pos / SWANFS_BLOCK_SIZE;
            uint32_t in_blk = (uint32_t)(pos % SWANFS_BLOCK_SIZE);
            uint32_t take = SWANFS_BLOCK_SIZE - in_blk;
            uint64_t left = len - (done + chunk_done);
            if ((uint64_t)take > left) take = (uint32_t)left;

            uint64_t pblk = 0ULL;
            while (lb >= in.blocks) {
                uint64_t nb = 0ULL;
                rc = alloc_block(fs, &tx, &nb);
                if (rc != VFS_OK) { tx_abort(&tx); return (done > 0ULL) ? (int64_t)done : rc; }
                memset(blk_buf, 0, sizeof(blk_buf));
                /* Ordered data write: zero new block directly to disk before metadata TX commits. */
                if (bcache_write(fs->dev, nb, blk_buf, true) != 0) {
                    tx_abort(&tx);
                    return (done > 0ULL) ? (int64_t)done : VFS_ERR_IO;
                }
                rc = inode_append_block(fs, &tx, &in, nb);
                if (rc != VFS_OK) { tx_abort(&tx); return (done > 0ULL) ? (int64_t)done : rc; }
                ++blocks_added;
            }
            rc = extent_map_block(fs, &tx, &in, lb, &pblk);
            if (rc != VFS_OK || pblk == 0ULL) {
                tx_abort(&tx);
                return (done > 0ULL) ? (int64_t)done : VFS_ERR_IO;
            }

            if (in_blk == 0U && take == SWANFS_BLOCK_SIZE) {
                memcpy(blk_buf, src + done + chunk_done, SWANFS_BLOCK_SIZE);
            } else {
                if (bcache_read(fs->dev, pblk, blk_buf) != 0) {
                    tx_abort(&tx);
                    return (done > 0ULL) ? (int64_t)done : VFS_ERR_IO;
                }
                memcpy(blk_buf + in_blk, src + done + chunk_done, take);
            }
            /* Ordered data write: persist data block directly BEFORE committing metadata TX. */
            if (bcache_write(fs->dev, pblk, blk_buf, true) != 0) {
                tx_abort(&tx);
                return (done > 0ULL) ? (int64_t)done : VFS_ERR_IO;
            }
            chunk_done += take;
            if (blocks_added == 0U && in_blk + take == SWANFS_BLOCK_SIZE) {
                ++blocks_added;
            }
        }
        (void)blk_flush(fs->dev);

        uint64_t new_end = offset + done + chunk_done;
        if (new_end > in.size) in.size = new_end;
        in.mtime = vfs_now_epoch();
        rc = write_inode(fs, &tx, np->ino, &in);
        if (rc != VFS_OK) { tx_abort(&tx); return (done > 0ULL) ? (int64_t)done : rc; }
        rc = tx_commit(fs, &tx);
        if (rc != VFS_OK) return (done > 0ULL) ? (int64_t)done : rc;

        done += chunk_done;
    }

    node->size = in.size;
    node->mtime = in.mtime;
    return (int64_t)done;
}

static int inode_free_tail_blocks(swanfs_fs_t *fs, swanfs_tx_t *tx,
                                  swanfs_inode_t *in, uint64_t keep_blocks) {
    uint64_t cur = 0ULL;
    for (uint32_t i = 0; i < SWANFS_INLINE_EXTENTS; ++i) {
        uint64_t sb = in->extents[i].start_blk;
        uint32_t cnt = in->extents[i].count;
        if (sb == 0ULL || cnt == 0U) {
            continue;
        }
        if (cur >= keep_blocks) {
            for (uint32_t j = 0; j < cnt; ++j) {
                int rc = bmp_set(fs, tx, sb + j, false);
                if (rc != VFS_OK) return rc;
            }
            in->extents[i].start_blk = 0ULL;
            in->extents[i].count = 0U;
        } else if (cur + cnt > keep_blocks) {
            uint32_t keep = (uint32_t)(keep_blocks - cur);
            for (uint32_t j = keep; j < cnt; ++j) {
                int rc = bmp_set(fs, tx, sb + j, false);
                if (rc != VFS_OK) return rc;
            }
            in->extents[i].count = keep;
        }
        cur += cnt;
    }

    if (in->indirect_blk != 0ULL) {
        uint8_t ibuf[SWANFS_BLOCK_SIZE];
        int rc = tx_read_blk(fs, tx, in->indirect_blk, ibuf);
        if (rc != VFS_OK) return rc;
        swanfs_extent_t *exts = (swanfs_extent_t *)ibuf;
        bool any_left = false;
        bool modified = false;
        for (uint32_t i = 0; i < SWANFS_INDIRECT_MAX; ++i) {
            uint64_t sb = exts[i].start_blk;
            uint32_t cnt = exts[i].count;
            if (sb == 0ULL || cnt == 0U) {
                continue;
            }
            if (cur >= keep_blocks) {
                for (uint32_t j = 0; j < cnt; ++j) {
                    rc = bmp_set(fs, tx, sb + j, false);
                    if (rc != VFS_OK) return rc;
                }
                exts[i].start_blk = 0ULL;
                exts[i].count = 0U;
                modified = true;
            } else if (cur + cnt > keep_blocks) {
                uint32_t keep = (uint32_t)(keep_blocks - cur);
                for (uint32_t j = keep; j < cnt; ++j) {
                    rc = bmp_set(fs, tx, sb + j, false);
                    if (rc != VFS_OK) return rc;
                }
                exts[i].count = keep;
                any_left = true;
                modified = true;
            } else {
                any_left = true;
            }
            cur += cnt;
        }
        if (!any_left) {
            rc = bmp_set(fs, tx, in->indirect_blk, false);
            if (rc != VFS_OK) return rc;
            in->indirect_blk = 0ULL;
        } else if (modified) {
            rc = tx_stage_blk(tx, in->indirect_blk, ibuf);
            if (rc != VFS_OK) return rc;
        }
    }

    if (in->blocks > keep_blocks) {
        in->blocks = keep_blocks;
    }
    return VFS_OK;
}

static int swan_truncate(vfs_node_t *node, uint64_t new_size) {
    swanfs_fs_t *fs = (swanfs_fs_t *)node->mount->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    swanfs_node_priv_t *np = (swanfs_node_priv_t *)node->priv;
    swanfs_inode_t in;
    int rc = read_inode(fs, NULL, np->ino, &in);
    if (rc != VFS_OK) return rc;

    if (new_size == 0ULL) {
        swanfs_tx_t tx;
        tx_init(&tx, fs);
        rc = inode_free_all_blocks(fs, &tx, &in);
        if (rc == VFS_OK) {
            in.size = 0ULL;
            in.mtime = vfs_now_epoch();
            rc = write_inode(fs, &tx, np->ino, &in);
        }
        if (rc != VFS_OK) { tx_abort(&tx); return rc; }
        rc = tx_commit(fs, &tx);
        if (rc != VFS_OK) return rc;
    } else if (new_size < in.size) {
        uint64_t keep_blocks = (new_size + SWANFS_BLOCK_SIZE - 1ULL) / SWANFS_BLOCK_SIZE;
        uint32_t tail_off = (uint32_t)(new_size % SWANFS_BLOCK_SIZE);
        swanfs_tx_t tx;
        tx_init(&tx, fs);
        if (tail_off != 0U) {
            uint64_t last_phys = 0ULL;
            rc = extent_map_block(fs, &tx, &in, keep_blocks - 1ULL, &last_phys);
            if (rc != VFS_OK) { tx_abort(&tx); return rc; }
            if (last_phys != 0ULL) {
                uint8_t blk_buf[SWANFS_BLOCK_SIZE];
                rc = tx_read_blk(fs, &tx, last_phys, blk_buf);
                if (rc != VFS_OK) { tx_abort(&tx); return rc; }
                memset(blk_buf + tail_off, 0, SWANFS_BLOCK_SIZE - tail_off);
                rc = tx_stage_blk(&tx, last_phys, blk_buf);
                if (rc != VFS_OK) { tx_abort(&tx); return rc; }
            }
        }
        rc = inode_free_tail_blocks(fs, &tx, &in, keep_blocks);
        if (rc == VFS_OK) {
            in.size = new_size;
            in.mtime = vfs_now_epoch();
            rc = write_inode(fs, &tx, np->ino, &in);
        }
        if (rc != VFS_OK) { tx_abort(&tx); return rc; }
        rc = tx_commit(fs, &tx);
        if (rc != VFS_OK) return rc;
    } else if (new_size > in.size) {
        uint64_t need_blocks = (new_size + SWANFS_BLOCK_SIZE - 1ULL) / SWANFS_BLOCK_SIZE;
        uint8_t zero_blk[SWANFS_BLOCK_SIZE];
        memset(zero_blk, 0, sizeof(zero_blk));

        while (in.blocks < need_blocks) {
            swanfs_tx_t tx;
            tx_init(&tx, fs);
            uint32_t added = 0U;
            while (in.blocks < need_blocks && added < 16U) {
                uint64_t nb = 0ULL;
                rc = alloc_block(fs, &tx, &nb);
                if (rc != VFS_OK) { tx_abort(&tx); return rc; }
                /* Ordered write: zero new block before metadata TX commits. */
                if (bcache_write(fs->dev, nb, zero_blk, true) != 0) {
                    tx_abort(&tx);
                    return VFS_ERR_IO;
                }
                rc = inode_append_block(fs, &tx, &in, nb);
                if (rc != VFS_OK) { tx_abort(&tx); return rc; }
                ++added;
            }
            (void)blk_flush(fs->dev);
            uint64_t max_covered = in.blocks * SWANFS_BLOCK_SIZE;
            in.size = (max_covered < new_size) ? max_covered : new_size;
            in.mtime = vfs_now_epoch();
            rc = write_inode(fs, &tx, np->ino, &in);
            if (rc != VFS_OK) { tx_abort(&tx); return rc; }
            rc = tx_commit(fs, &tx);
            if (rc != VFS_OK) return rc;
        }
        if (in.size < new_size) {
            swanfs_tx_t tx;
            tx_init(&tx, fs);
            in.size = new_size;
            in.mtime = vfs_now_epoch();
            rc = write_inode(fs, &tx, np->ino, &in);
            if (rc != VFS_OK) { tx_abort(&tx); return rc; }
            rc = tx_commit(fs, &tx);
            if (rc != VFS_OK) return rc;
        }
    }

    node->size = in.size;
    node->mtime = in.mtime;
    return VFS_OK;
}

static int swan_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out) {
    swanfs_fs_t *fs = (swanfs_fs_t *)dir->mount->priv;
    swanfs_node_priv_t *dp = (swanfs_node_priv_t *)dir->priv;
    swanfs_inode_t dir_in;
    int rc = read_inode(fs, NULL, dp->ino, &dir_in);
    if (rc != VFS_OK) return rc;

    uint64_t seen = 0ULL;
    uint8_t buf[SWANFS_BLOCK_SIZE];
    for (uint64_t lb = 0ULL; lb < dir_in.blocks; ++lb) {
        uint64_t pblk = 0ULL;
        if (extent_map_block(fs, NULL, &dir_in, lb, &pblk) != VFS_OK || pblk == 0ULL) {
            continue;
        }
        if (bcache_read(fs->dev, pblk, buf) != 0) {
            return VFS_ERR_IO;
        }
        const swanfs_dirent_t *ents = (const swanfs_dirent_t *)buf;
        for (uint32_t i = 0; i < SWANFS_DIRENTS_PER_BLK; ++i) {
            if (ents[i].ino == 0U) continue;
            if (seen == index) {
                vfs_str_copy(out->name, sizeof(out->name), ents[i].name);
                out->ino = ents[i].ino;
                out->type = (ents[i].type == SWANFS_TYPE_DIR) ? VFS_NODE_DIR : VFS_NODE_FILE;
                swanfs_inode_t ci;
                if (read_inode(fs, NULL, ents[i].ino, &ci) == VFS_OK) {
                    out->attrs = ci.attrs;
                    out->size = (out->type == VFS_NODE_DIR) ? 0ULL : ci.size;
                    out->mtime = ci.mtime;
                }
                return 1;
            }
            ++seen;
        }
    }
    return 0;
}

static int swan_stat(vfs_node_t *node, vfs_stat_t *out) {
    swanfs_fs_t *fs = (swanfs_fs_t *)node->mount->priv;
    swanfs_node_priv_t *np = (swanfs_node_priv_t *)node->priv;
    swanfs_inode_t in;
    int rc = read_inode(fs, NULL, np->ino, &in);
    if (rc != VFS_OK) return rc;
    memset(out, 0, sizeof(*out));
    out->ino = np->ino;
    out->type = (in.type == SWANFS_TYPE_DIR) ? VFS_NODE_DIR : VFS_NODE_FILE;
    out->mode = in.mode;
    out->attrs = in.attrs;
    out->size = in.size;
    out->blocks = in.blocks;
    out->ctime = in.ctime;
    out->mtime = in.mtime;
    out->atime = in.atime;
    return VFS_OK;
}

static void swan_release(vfs_node_t *node) {
    if (node->priv) {
        kfree(node->priv);
        node->priv = NULL;
    }
}

static const vfs_node_ops_t g_swan_ops = {
    .lookup   = swan_lookup,
    .create   = swan_create,
    .unlink   = swan_unlink,
    .rmdir    = swan_rmdir,
    .rename   = swan_rename,
    .read     = swan_read,
    .write    = swan_write,
    .truncate = swan_truncate,
    .readdir  = swan_readdir,
    .stat     = swan_stat,
    .sync     = NULL,
    .release  = swan_release,
};

/* -------------------------------------------------------------------------
 * Mount / Unmount / Probe / Format
 * ------------------------------------------------------------------------- */

static bool swan_probe(blkdev_t *dev) {
    if (!dev || dev->sector_size == 0U) return false;
    uint64_t total_blocks = (dev->sector_count * (uint64_t)dev->sector_size) / SWANFS_BLOCK_SIZE;
    if (total_blocks < 16ULL) return false;
    uint8_t blk[SWANFS_BLOCK_SIZE];
    swanfs_sb_t sb;
    if (bcache_read(dev, 0ULL, blk) == 0 && validate_sb(blk, &sb)) {
        return true;
    }
    if (bcache_read(dev, total_blocks - 1ULL, blk) == 0 && validate_sb(blk, &sb)) {
        return true;
    }
    return false;
}

static int swan_mount(vfs_mount_t *mnt, blkdev_t *dev, uint32_t flags, const char *opts) {
    (void)opts;
    if (!dev) return VFS_ERR_INVAL;
    uint64_t total_blocks = (dev->sector_count * (uint64_t)dev->sector_size) / SWANFS_BLOCK_SIZE;
    if (total_blocks < 16ULL) return VFS_ERR_CORRUPT;

    swanfs_fs_t *fs = (swanfs_fs_t *)kcalloc(1, sizeof(swanfs_fs_t));
    if (!fs) return VFS_ERR_NOMEM;
    fs->dev = dev;
    fs->readonly = (flags & VFS_MNT_READONLY) != 0U;

    uint8_t blk[SWANFS_BLOCK_SIZE];
    bool sb_ok = (bcache_read(dev, 0ULL, blk) == 0 && validate_sb(blk, &fs->sb));
    if (!sb_ok) {
        sb_ok = (bcache_read(dev, total_blocks - 1ULL, blk) == 0 && validate_sb(blk, &fs->sb));
        if (sb_ok && !fs->readonly) {
            /* Restore damaged primary superblock from valid backup. */
            (void)bcache_write(dev, 0ULL, blk, true);
            (void)blk_flush(dev);
        }
    }
    if (!sb_ok) {
        kfree(fs);
        return VFS_ERR_CORRUPT;
    }

    uint32_t replayed = 0U;
    (void)wal_replay(fs, &replayed);
    fs->replayed_txs = replayed;
    g_last_replayed_txs = replayed;

    swanfs_inode_t root_in;
    if (read_inode(fs, NULL, fs->sb.root_ino, &root_in) != VFS_OK ||
        root_in.type != SWANFS_TYPE_DIR) {
        kfree(fs);
        return VFS_ERR_CORRUPT;
    }

    vfs_str_copy(mnt->label, sizeof(mnt->label), fs->sb.label);
    mnt->priv = fs;
    mnt->root = swan_wrap(mnt, fs->sb.root_ino, &root_in);
    if (!mnt->root) {
        kfree(fs);
        mnt->priv = NULL;
        return VFS_ERR_NOMEM;
    }
    return VFS_OK;
}

static int swan_unmount(vfs_mount_t *mnt) {
    swanfs_fs_t *fs = (swanfs_fs_t *)mnt->priv;
    if (fs) {
        if (!fs->readonly) {
            (void)bcache_sync_dev(fs->dev);
        }
        kfree(fs);
        mnt->priv = NULL;
    }
    return VFS_OK;
}

static int swan_statvfs(vfs_mount_t *mnt, vfs_statvfs_t *out) {
    swanfs_fs_t *fs = (swanfs_fs_t *)mnt->priv;
    uint64_t data_blks = fs->sb.data_end - fs->sb.data_start;
    out->total_bytes = data_blks * SWANFS_BLOCK_SIZE;
    out->free_bytes = fs->sb.free_blocks * SWANFS_BLOCK_SIZE;
    out->used_bytes = (out->total_bytes > out->free_bytes)
                          ? (out->total_bytes - out->free_bytes) : 0ULL;
    out->block_size = SWANFS_BLOCK_SIZE;
    return VFS_OK;
}

static int swan_sync(vfs_mount_t *mnt) {
    swanfs_fs_t *fs = (swanfs_fs_t *)mnt->priv;
    if (fs && !fs->readonly) {
        return (bcache_sync_dev(fs->dev) == 0) ? VFS_OK : VFS_ERR_IO;
    }
    return VFS_OK;
}

int swanfs_format(blkdev_t *dev, const char *label) {
    if (!dev || dev->sector_size == 0U || (dev->flags & BLK_FLAG_READONLY) != 0U) {
        return VFS_ERR_INVAL;
    }
    uint64_t total_blocks = (dev->sector_count * (uint64_t)dev->sector_size) / SWANFS_BLOCK_SIZE;
    if (total_blocks < 64ULL) {
        return VFS_ERR_NOSPC;
    }

    uint64_t jblocks = (total_blocks >= 1024ULL) ? 256ULL : 32ULL;
    uint64_t bm_blocks = (total_blocks + (SWANFS_BLOCK_SIZE * 8ULL) - 1ULL) / (SWANFS_BLOCK_SIZE * 8ULL);
    uint64_t inode_blocks = (total_blocks >= 4096ULL) ? 128ULL : 16ULL;

    swanfs_sb_t sb;
    memset(&sb, 0, sizeof(sb));
    memcpy(sb.magic, SWANFS_MAGIC, 8);
    sb.version = SWANFS_VERSION;
    sb.block_size = SWANFS_BLOCK_SIZE;
    sb.total_blocks = total_blocks;
    sb.journal_start = 1ULL;
    sb.journal_blocks = jblocks;
    sb.bitmap_start = sb.journal_start + jblocks;
    sb.bitmap_blocks = bm_blocks;
    sb.inode_start = sb.bitmap_start + bm_blocks;
    sb.inode_blocks = inode_blocks;
    sb.data_start = sb.inode_start + inode_blocks;
    sb.data_end = total_blocks - 1ULL;
    if (sb.data_start >= sb.data_end) {
        return VFS_ERR_NOSPC;
    }
    sb.inode_count = inode_blocks * SWANFS_INODES_PER_BLK;
    sb.free_blocks = sb.data_end - sb.data_start;
    sb.free_inodes = sb.inode_count - 2ULL; /* ino 0 reserved, ino 1 = root */
    sb.last_tx_id = 0ULL;
    sb.flags = SWANFS_FLAG_CLEAN;
    sb.root_ino = 1U;
    vfs_str_copy(sb.label, sizeof(sb.label), label ? label : "SWANOS");

    uint8_t zero[SWANFS_BLOCK_SIZE];
    memset(zero, 0, sizeof(zero));

    /* Zero journal, bitmap, and inode table. */
    for (uint64_t b = 1ULL; b < sb.data_start; ++b) {
        if (bcache_write(dev, b, zero, false) != 0) {
            return VFS_ERR_IO;
        }
    }

    /* Mark metadata blocks and backup SB allocated in bitmap. */
    uint8_t bm[SWANFS_BLOCK_SIZE];
    for (uint64_t i = 0; i < sb.bitmap_blocks; ++i) {
        memset(bm, 0, sizeof(bm));
        uint64_t base = i * SWANFS_BLOCK_SIZE * 8ULL;
        for (uint64_t bit = 0; bit < SWANFS_BLOCK_SIZE * 8ULL; ++bit) {
            uint64_t blk = base + bit;
            if (blk < sb.data_start || blk >= sb.data_end) {
                bm[bit >> 3] |= (uint8_t)(1U << (bit & 7U));
            }
        }
        if (bcache_write(dev, sb.bitmap_start + i, bm, false) != 0) {
            return VFS_ERR_IO;
        }
    }

    /* Write root directory inode (ino 1). */
    uint64_t now = vfs_now_epoch();
    swanfs_inode_t root;
    memset(&root, 0, sizeof(root));
    root.mode = 0755U;
    root.attrs = VFS_ATTR_DIRECTORY;
    root.nlinks = 1U;
    root.type = SWANFS_TYPE_DIR;
    root.ctime = now;
    root.mtime = now;
    root.atime = now;
    memset(zero, 0, sizeof(zero));
    memcpy(zero + sizeof(swanfs_inode_t), &root, sizeof(root));
    if (bcache_write(dev, sb.inode_start, zero, false) != 0) {
        return VFS_ERR_IO;
    }

    /* Write primary & backup superblocks. */
    pack_sb(&sb, zero);
    if (bcache_write(dev, 0ULL, zero, true) != 0 ||
        bcache_write(dev, sb.total_blocks - 1ULL, zero, true) != 0) {
        return VFS_ERR_IO;
    }
    return (bcache_sync_dev(dev) == 0) ? VFS_OK : VFS_ERR_IO;
}

static const vfs_fs_driver_t g_swanfs_driver = {
    .name    = "swanfs",
    .probe   = swan_probe,
    .mount   = swan_mount,
    .unmount = swan_unmount,
    .statvfs = swan_statvfs,
    .sync    = swan_sync,
};

const vfs_fs_driver_t *swanfs_get_driver(void) {
    return &g_swanfs_driver;
}
