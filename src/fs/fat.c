#include "fs/fat.h"
#include "drivers/storage/bcache.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);
extern int   memcmp(const void *lhs, const void *rhs, size_t count);

#define FAT_ATTR_RO      0x01U
#define FAT_ATTR_HIDDEN  0x02U
#define FAT_ATTR_SYSTEM  0x04U
#define FAT_ATTR_VOLID   0x08U
#define FAT_ATTR_DIR     0x10U
#define FAT_ATTR_ARCHIVE 0x20U
#define FAT_ATTR_LFN     0x0FU

typedef enum {
    FAT_TYPE_12 = 12,
    FAT_TYPE_16 = 16,
    FAT_TYPE_32 = 32,
} fat_type_t;

typedef struct __attribute__((packed)) {
    uint8_t  name[11];
    uint8_t  attr;
    uint8_t  nt_res;
    uint8_t  crt_time_tenth;
    uint16_t crt_time;
    uint16_t crt_date;
    uint16_t lst_acc_date;
    uint16_t fst_clus_hi;
    uint16_t wrt_time;
    uint16_t wrt_date;
    uint16_t fst_clus_lo;
    uint32_t file_size;
} fat_dirent_t;

typedef struct __attribute__((packed)) {
    uint8_t  ord;
    uint16_t name1[5];
    uint8_t  attr;
    uint8_t  type;
    uint8_t  chksum;
    uint16_t name2[6];
    uint16_t fst_clus_lo;
    uint16_t name3[2];
} fat_lfn_t;

typedef struct {
    blkdev_t  *dev;
    fat_type_t type;
    uint32_t   bps;             /* bytes per sector */
    uint32_t   spc;             /* sectors per cluster */
    uint32_t   bpc;             /* bytes per cluster */
    uint32_t   reserved_secs;
    uint32_t   num_fats;
    uint32_t   fat_size_secs;
    uint32_t   root_entry_cnt;  /* FAT12/16 only */
    uint32_t   root_dir_secs;
    uint32_t   first_fat_sec;
    uint32_t   first_root_sec;  /* FAT12/16 only */
    uint32_t   first_data_sec;
    uint32_t   total_secs;
    uint32_t   cluster_count;
    uint32_t   root_cluster;    /* FAT32 only */
    uint32_t   fsinfo_sec;      /* FAT32 only */
    uint32_t   free_clusters;
    uint32_t   next_free_hint;
    bool       readonly;
} fat_fs_t;

typedef struct {
    bool     is_root_fixed; /* true for FAT12/16 fixed root directory */
    uint32_t first_cluster;
    uint32_t parent_dir_cluster; /* 0 = FAT12/16 fixed root */
    bool     parent_is_fixed_root;
    uint32_t dir_entry_off; /* byte offset of 32B short entry within parent dir */
    uint32_t file_size;
    uint8_t  attr;
    bool     is_dir;
} fat_node_priv_t;

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static char upper_c(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static char lower_c(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool is_eoc(const fat_fs_t *fs, uint32_t c) {
    if (fs->type == FAT_TYPE_12) return c >= 0xFF8U;
    if (fs->type == FAT_TYPE_16) return c >= 0xFFF8U;
    return c >= 0x0FFFFFF8U;
}

static uint32_t eoc_val(const fat_fs_t *fs) {
    if (fs->type == FAT_TYPE_12) return 0xFFFU;
    if (fs->type == FAT_TYPE_16) return 0xFFFFU;
    return 0x0FFFFFFFU;
}

static uint8_t fat_lfn_checksum(const uint8_t short_name[11]) {
    uint8_t sum = 0U;
    for (int i = 0; i < 11; ++i) {
        sum = (uint8_t)(((sum & 1U) ? 0x80U : 0U) + (sum >> 1) + short_name[i]);
    }
    return sum;
}

static uint64_t fat_dt_to_epoch(uint16_t date, uint16_t time) {
    if (date == 0U) {
        return 0ULL;
    }
    uint16_t year = (uint16_t)(1980U + ((date >> 9) & 0x7FU));
    uint8_t  mon  = (uint8_t)((date >> 5) & 0x0FU);
    uint8_t  day  = (uint8_t)(date & 0x1FU);
    uint8_t  hr   = (uint8_t)((time >> 11) & 0x1FU);
    uint8_t  mi   = (uint8_t)((time >> 5) & 0x3FU);
    uint8_t  sec  = (uint8_t)((time & 0x1FU) * 2U);
    if (mon < 1U || mon > 12U) mon = 1U;
    if (day < 1U || day > 31U) day = 1U;
    return vfs_datetime_to_epoch(year, mon, day, hr, mi, sec);
}

static void epoch_to_fat_dt(uint64_t epoch, uint16_t *out_date, uint16_t *out_time) {
    uint16_t y; uint8_t mo, d, h, mi, s;
    vfs_epoch_to_datetime(epoch, &y, &mo, &d, &h, &mi, &s);
    if (y < 1980U) y = 1980U;
    if (y > 2107U) y = 2107U;
    *out_date = (uint16_t)(((uint16_t)(y - 1980U) << 9) | ((uint16_t)mo << 5) | (uint16_t)d);
    *out_time = (uint16_t)(((uint16_t)h << 11) | ((uint16_t)mi << 5) | (uint16_t)(s / 2U));
}

static bool parse_bpb(blkdev_t *dev, fat_fs_t *fs) {
    uint8_t bpb[512];
    if (bcache_read_bytes(dev, 0ULL, 512U, bpb) != 0) {
        return false;
    }
    if (bpb[510] != 0x55U || bpb[511] != 0xAAU) {
        return false;
    }
    bool jmp_ok = (bpb[0] == 0xEBU && bpb[2] == 0x90U) || (bpb[0] == 0xE9U);
    if (!jmp_ok) {
        return false;
    }
    uint16_t bps = rd16(bpb + 11);
    uint8_t  spc = bpb[13];
    uint16_t rsv = rd16(bpb + 14);
    uint8_t  nf  = bpb[16];
    if (!(bps == 512U || bps == 1024U || bps == 2048U || bps == 4096U)) {
        return false;
    }
    if (spc == 0U || (spc & (spc - 1U)) != 0U) {
        return false;
    }
    if (rsv == 0U || (nf != 1U && nf != 2U)) {
        return false;
    }

    uint16_t root_cnt = rd16(bpb + 17);
    uint16_t tot16    = rd16(bpb + 19);
    uint16_t fsz16    = rd16(bpb + 22);
    uint32_t tot32    = rd32(bpb + 32);
    uint32_t fsz32    = rd32(bpb + 36);

    uint32_t total_secs = (tot16 != 0U) ? (uint32_t)tot16 : tot32;
    uint32_t fat_sz     = (fsz16 != 0U) ? (uint32_t)fsz16 : fsz32;
    if (total_secs == 0U || fat_sz == 0U) {
        return false;
    }
    if ((uint64_t)total_secs * (uint64_t)bps > dev->sector_count * (uint64_t)dev->sector_size) {
        return false;
    }

    uint32_t root_dir_secs = ((uint32_t)root_cnt * 32U + (uint32_t)bps - 1U) / (uint32_t)bps;
    uint32_t first_data = (uint32_t)rsv + ((uint32_t)nf * fat_sz) + root_dir_secs;
    if (first_data >= total_secs) {
        return false;
    }
    uint32_t data_secs = total_secs - first_data;
    uint32_t cluster_cnt = data_secs / (uint32_t)spc;
    if (cluster_cnt == 0U) {
        return false;
    }

    memset(fs, 0, sizeof(*fs));
    fs->dev = dev;
    fs->bps = bps;
    fs->spc = spc;
    fs->bpc = (uint32_t)bps * (uint32_t)spc;
    fs->reserved_secs = rsv;
    fs->num_fats = nf;
    fs->fat_size_secs = fat_sz;
    fs->root_entry_cnt = root_cnt;
    fs->root_dir_secs = root_dir_secs;
    fs->first_fat_sec = rsv;
    fs->first_root_sec = (uint32_t)rsv + ((uint32_t)nf * fat_sz);
    fs->first_data_sec = first_data;
    fs->total_secs = total_secs;
    fs->cluster_count = cluster_cnt;
    fs->free_clusters = 0xFFFFFFFFU;
    fs->next_free_hint = 2U;

    if (cluster_cnt < 4085U) {
        fs->type = FAT_TYPE_12;
        fs->readonly = true;
    } else if (cluster_cnt < 65525U) {
        fs->type = FAT_TYPE_16;
        fs->readonly = false;
    } else {
        fs->type = FAT_TYPE_32;
        fs->root_cluster = rd32(bpb + 44);
        fs->fsinfo_sec = rd16(bpb + 48);
        if (fs->root_cluster < 2U) {
            return false;
        }
        fs->readonly = false;
    }
    return true;
}

static uint64_t cluster_to_byte(const fat_fs_t *fs, uint32_t cluster) {
    return ((uint64_t)fs->first_data_sec + (uint64_t)(cluster - 2U) * (uint64_t)fs->spc) *
           (uint64_t)fs->bps;
}

static int fat_table_read(fat_fs_t *fs, uint32_t cluster, uint32_t *out_val) {
    if (cluster < 2U || cluster >= fs->cluster_count + 2U) {
        return VFS_ERR_CORRUPT;
    }
    uint64_t fat_base = (uint64_t)fs->first_fat_sec * (uint64_t)fs->bps;
    if (fs->type == FAT_TYPE_12) {
        uint64_t off = fat_base + cluster + (cluster / 2U);
        uint8_t b[2];
        if (bcache_read_bytes(fs->dev, off, 2U, b) != 0) {
            return VFS_ERR_IO;
        }
        uint16_t v = rd16(b);
        *out_val = (cluster & 1U) ? (uint32_t)(v >> 4) : (uint32_t)(v & 0x0FFFU);
        return VFS_OK;
    }
    if (fs->type == FAT_TYPE_16) {
        uint64_t off = fat_base + (uint64_t)cluster * 2ULL;
        uint8_t b[2];
        if (bcache_read_bytes(fs->dev, off, 2U, b) != 0) {
            return VFS_ERR_IO;
        }
        *out_val = rd16(b);
        return VFS_OK;
    }
    uint64_t off = fat_base + (uint64_t)cluster * 4ULL;
    uint8_t b[4];
    if (bcache_read_bytes(fs->dev, off, 4U, b) != 0) {
        return VFS_ERR_IO;
    }
    *out_val = rd32(b) & 0x0FFFFFFFU;
    return VFS_OK;
}

static int fat_table_write(fat_fs_t *fs, uint32_t cluster, uint32_t val) {
    if (fs->readonly || fs->type == FAT_TYPE_12) {
        return VFS_ERR_ROFS;
    }
    if (cluster < 2U || cluster >= fs->cluster_count + 2U) {
        return VFS_ERR_CORRUPT;
    }
    for (uint32_t f = 0; f < fs->num_fats; ++f) {
        uint64_t fat_base = ((uint64_t)fs->first_fat_sec +
                             (uint64_t)f * (uint64_t)fs->fat_size_secs) * (uint64_t)fs->bps;
        if (fs->type == FAT_TYPE_16) {
            uint8_t b[2];
            b[0] = (uint8_t)(val & 0xFFU);
            b[1] = (uint8_t)((val >> 8) & 0xFFU);
            if (bcache_write_bytes(fs->dev, fat_base + (uint64_t)cluster * 2ULL, 2U, b, false) != 0) {
                return VFS_ERR_IO;
            }
        } else {
            uint64_t off = fat_base + (uint64_t)cluster * 4ULL;
            uint8_t b[4];
            if (bcache_read_bytes(fs->dev, off, 4U, b) != 0) {
                return VFS_ERR_IO;
            }
            uint32_t old = rd32(b);
            uint32_t nv = (old & 0xF0000000U) | (val & 0x0FFFFFFFU);
            wr32(b, nv);
            if (bcache_write_bytes(fs->dev, off, 4U, b, false) != 0) {
                return VFS_ERR_IO;
            }
        }
    }
    return VFS_OK;
}

static void fat_update_fsinfo(fat_fs_t *fs) {
    if (fs->type != FAT_TYPE_32 || fs->readonly || fs->fsinfo_sec == 0U) {
        return;
    }
    uint8_t sec[512];
    uint64_t off = (uint64_t)fs->fsinfo_sec * (uint64_t)fs->bps;
    if (bcache_read_bytes(fs->dev, off, 512U, sec) != 0) {
        return;
    }
    if (rd32(sec) != 0x41615252U || rd32(sec + 484) != 0x61417272U) {
        return;
    }
    wr32(sec + 488, fs->free_clusters);
    wr32(sec + 492, fs->next_free_hint);
    (void)bcache_write_bytes(fs->dev, off, 512U, sec, false);
}

static int fat_alloc_cluster(fat_fs_t *fs, uint32_t *out_clus) {
    if (fs->readonly || fs->type == FAT_TYPE_12) {
        return VFS_ERR_ROFS;
    }
    uint32_t total = fs->cluster_count;
    uint32_t start = fs->next_free_hint;
    if (start < 2U || start >= total + 2U) {
        start = 2U;
    }
    for (uint32_t i = 0; i < total; ++i) {
        uint32_t c = 2U + ((start - 2U + i) % total);
        uint32_t val = 0U;
        int rc = fat_table_read(fs, c, &val);
        if (rc != VFS_OK) {
            return rc;
        }
        if (val == 0U) {
            rc = fat_table_write(fs, c, eoc_val(fs));
            if (rc != VFS_OK) {
                return rc;
            }
            /* Zero-fill newly allocated cluster. */
            uint8_t zero[512];
            memset(zero, 0, sizeof(zero));
            uint64_t base = cluster_to_byte(fs, c);
            for (uint32_t off = 0; off < fs->bpc; off += sizeof(zero)) {
                uint32_t chunk = fs->bpc - off;
                if (chunk > sizeof(zero)) chunk = sizeof(zero);
                if (bcache_write_bytes(fs->dev, base + off, chunk, zero, false) != 0) {
                    return VFS_ERR_IO;
                }
            }
            fs->next_free_hint = (c + 1U >= total + 2U) ? 2U : (c + 1U);
            if (fs->free_clusters != 0xFFFFFFFFU && fs->free_clusters > 0U) {
                --fs->free_clusters;
            }
            *out_clus = c;
            return VFS_OK;
        }
    }
    return VFS_ERR_NOSPC;
}

static int fat_free_chain(fat_fs_t *fs, uint32_t start_clus) {
    uint32_t c = start_clus;
    uint32_t guard = 0U;
    while (c >= 2U && !is_eoc(fs, c) && guard < fs->cluster_count + 2U) {
        uint32_t next = 0U;
        int rc = fat_table_read(fs, c, &next);
        if (rc != VFS_OK) {
            return rc;
        }
        rc = fat_table_write(fs, c, 0U);
        if (rc != VFS_OK) {
            return rc;
        }
        if (fs->free_clusters != 0xFFFFFFFFU) {
            ++fs->free_clusters;
        }
        if (c < fs->next_free_hint) {
            fs->next_free_hint = c;
        }
        c = next;
        ++guard;
    }
    return VFS_OK;
}

static int fat_dir_read_at(fat_fs_t *fs, bool fixed_root, uint32_t first_clus,
                           uint32_t byte_off, void *out, uint32_t len, bool *eof) {
    if (eof) *eof = false;
    if (fixed_root) {
        uint32_t total = fs->root_entry_cnt * 32U;
        if (byte_off + len > total) {
            if (eof) *eof = true;
            return VFS_OK;
        }
        uint64_t base = (uint64_t)fs->first_root_sec * (uint64_t)fs->bps;
        return (bcache_read_bytes(fs->dev, base + byte_off, len, out) == 0) ? VFS_OK : VFS_ERR_IO;
    }
    uint32_t clus_idx = byte_off / fs->bpc;
    uint32_t in_clus = byte_off % fs->bpc;
    uint32_t c = first_clus;
    for (uint32_t i = 0; i < clus_idx; ++i) {
        if (c < 2U || is_eoc(fs, c)) {
            if (eof) *eof = true;
            return VFS_OK;
        }
        int rc = fat_table_read(fs, c, &c);
        if (rc != VFS_OK) return rc;
    }
    if (c < 2U || is_eoc(fs, c)) {
        if (eof) *eof = true;
        return VFS_OK;
    }
    return (bcache_read_bytes(fs->dev, cluster_to_byte(fs, c) + in_clus, len, out) == 0)
               ? VFS_OK : VFS_ERR_IO;
}

static int fat_dir_write_at(fat_fs_t *fs, bool fixed_root, uint32_t first_clus,
                            uint32_t byte_off, const void *in, uint32_t len, bool grow) {
    if (fixed_root) {
        uint32_t total = fs->root_entry_cnt * 32U;
        if (byte_off + len > total) {
            return VFS_ERR_NOSPC;
        }
        uint64_t base = (uint64_t)fs->first_root_sec * (uint64_t)fs->bps;
        return (bcache_write_bytes(fs->dev, base + byte_off, len, in, false) == 0)
                   ? VFS_OK : VFS_ERR_IO;
    }
    uint32_t clus_idx = byte_off / fs->bpc;
    uint32_t in_clus = byte_off % fs->bpc;
    uint32_t c = first_clus;
    if (c < 2U) {
        return VFS_ERR_CORRUPT;
    }
    for (uint32_t i = 0; i < clus_idx; ++i) {
        uint32_t next = 0U;
        int rc = fat_table_read(fs, c, &next);
        if (rc != VFS_OK) return rc;
        if (is_eoc(fs, next)) {
            if (!grow) return VFS_ERR_NOSPC;
            uint32_t nc = 0U;
            rc = fat_alloc_cluster(fs, &nc);
            if (rc != VFS_OK) return rc;
            rc = fat_table_write(fs, c, nc);
            if (rc != VFS_OK) return rc;
            next = nc;
        }
        c = next;
    }
    return (bcache_write_bytes(fs->dev, cluster_to_byte(fs, c) + in_clus, len, in, false) == 0)
               ? VFS_OK : VFS_ERR_IO;
}

static void decode_short_name(const fat_dirent_t *de, char out[VFS_NAME_MAX + 1]) {
    size_t pos = 0;
    int end_base = 7;
    while (end_base >= 0 && de->name[end_base] == ' ') --end_base;
    bool lc_base = (de->nt_res & 0x08U) != 0U;
    bool lc_ext  = (de->nt_res & 0x10U) != 0U;

    for (int i = 0; i <= end_base; ++i) {
        char ch = (char)de->name[i];
        if (i == 0 && (uint8_t)ch == 0x05U) ch = (char)0xE5;
        if (lc_base) ch = lower_c(ch);
        out[pos++] = ch;
    }
    int end_ext = 10;
    while (end_ext >= 8 && de->name[end_ext] == ' ') --end_ext;
    if (end_ext >= 8) {
        out[pos++] = '.';
        for (int i = 8; i <= end_ext; ++i) {
            char ch = (char)de->name[i];
            if (lc_ext) ch = lower_c(ch);
            out[pos++] = ch;
        }
    }
    out[pos] = '\0';
}

static void lfn_append_chars(const fat_lfn_t *lfn, char *dst, size_t cap) {
    uint16_t chars[13];
    for (int i = 0; i < 5; ++i) chars[i] = lfn->name1[i];
    for (int i = 0; i < 6; ++i) chars[5 + i] = lfn->name2[i];
    for (int i = 0; i < 2; ++i) chars[11 + i] = lfn->name3[i];

    int seq = (int)(lfn->ord & 0x1FU);
    if (seq < 1 || seq > 20) return;
    size_t base = (size_t)(seq - 1) * 13U;
    for (int i = 0; i < 13; ++i) {
        if (base + (size_t)i + 1U >= cap) break;
        uint16_t u = chars[i];
        if (u == 0x0000U || u == 0xFFFFU) {
            dst[base + (size_t)i] = '\0';
            break;
        }
        dst[base + (size_t)i] = (u < 0x80U) ? (char)u : '?';
    }
}

typedef struct {
    char         name[VFS_NAME_MAX + 1];
    fat_dirent_t de;
    uint32_t     entry_off;
    uint32_t     lfn_start_off;
    uint32_t     lfn_count;
} fat_found_entry_t;

static int fat_scan_dir(fat_fs_t *fs, bool fixed_root, uint32_t first_clus,
                        const char *target_name, uint64_t target_index,
                        bool by_name, fat_found_entry_t *out) {
    char lfn_buf[261];
    bool lfn_active = false;
    uint8_t lfn_cksum = 0U;
    uint32_t lfn_start_off = 0U;
    uint32_t lfn_count = 0U;
    uint64_t seen = 0ULL;

    for (uint32_t off = 0U; off < 65536U * 32U; off += 32U) {
        uint8_t raw[32];
        bool eof = false;
        int rc = fat_dir_read_at(fs, fixed_root, first_clus, off, raw, 32U, &eof);
        if (rc != VFS_OK) return rc;
        if (eof || raw[0] == 0x00U) {
            return by_name ? VFS_ERR_NOENT : 0;
        }
        if (raw[0] == 0xE5U) {
            lfn_active = false;
            lfn_count = 0U;
            continue;
        }
        uint8_t attr = raw[11];
        if (attr == FAT_ATTR_LFN) {
            fat_lfn_t lfn;
            memcpy(&lfn, raw, 32);
            if ((lfn.ord & 0x40U) != 0U) {
                memset(lfn_buf, 0, sizeof(lfn_buf));
                lfn_active = true;
                lfn_cksum = lfn.chksum;
                lfn_start_off = off;
                lfn_count = 1U;
            } else if (lfn_active && lfn.chksum == lfn_cksum) {
                ++lfn_count;
            } else {
                lfn_active = false;
                lfn_count = 0U;
            }
            if (lfn_active) {
                lfn_append_chars(&lfn, lfn_buf, sizeof(lfn_buf));
            }
            continue;
        }
        if ((attr & FAT_ATTR_VOLID) != 0U) {
            lfn_active = false;
            lfn_count = 0U;
            continue;
        }

        fat_dirent_t de;
        memcpy(&de, raw, 32);
        char name[VFS_NAME_MAX + 1];
        if (lfn_active && fat_lfn_checksum(de.name) == lfn_cksum && lfn_buf[0] != '\0') {
            vfs_str_copy(name, sizeof(name), lfn_buf);
        } else {
            decode_short_name(&de, name);
        }
        uint32_t saved_lfn_start = lfn_active ? lfn_start_off : off;
        uint32_t saved_lfn_count = lfn_active ? lfn_count : 0U;
        lfn_active = false;
        lfn_count = 0U;

        /* Skip '.' and '..' in readdir enumeration. */
        if (!by_name && (vfs_str_eq_ci(name, ".") || vfs_str_eq_ci(name, ".."))) {
            continue;
        }

        if (by_name) {
            if (vfs_str_eq_ci(name, target_name)) {
                out->de = de;
                vfs_str_copy(out->name, sizeof(out->name), name);
                out->entry_off = off;
                out->lfn_start_off = saved_lfn_start;
                out->lfn_count = saved_lfn_count;
                return VFS_OK;
            }
        } else {
            if (seen == target_index) {
                out->de = de;
                vfs_str_copy(out->name, sizeof(out->name), name);
                out->entry_off = off;
                out->lfn_start_off = saved_lfn_start;
                out->lfn_count = saved_lfn_count;
                return 1;
            }
            ++seen;
        }
    }
    return by_name ? VFS_ERR_NOENT : 0;
}

static bool is_valid_short_char(char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '(': case ')': case '-': case '@': case '^': case '_':
    case '`': case '{': case '}': case '~':
        return true;
    default:
        return false;
    }
}

static bool make_short_name(const char *name, uint8_t out[11], bool *needs_lfn) {
    memset(out, ' ', 11);
    *needs_lfn = false;
    size_t len = 0;
    while (name[len]) ++len;
    if (len == 0 || len > VFS_NAME_MAX) return false;

    const char *dot = NULL;
    for (size_t i = 0; i < len; ++i) {
        if (name[i] == '.') dot = &name[i];
    }
    size_t base_len = dot ? (size_t)(dot - name) : len;
    size_t ext_len  = dot ? (len - base_len - 1U) : 0U;

    bool has_multi_dot = false;
    if (dot) {
        for (size_t i = 0; i < base_len; ++i) {
            if (name[i] == '.') { has_multi_dot = true; break; }
        }
    }
    if (base_len == 0 || base_len > 8 || ext_len > 3 || has_multi_dot) {
        *needs_lfn = true;
    }

    size_t bi = 0;
    for (size_t i = 0; i < base_len && bi < 8; ++i) {
        char ch = name[i];
        if (ch == ' ' || ch == '.') { *needs_lfn = true; continue; }
        char u = upper_c(ch);
        if (u != ch) *needs_lfn = true;
        if (!is_valid_short_char(u)) { u = '_'; *needs_lfn = true; }
        out[bi++] = (uint8_t)u;
    }
    if (bi == 0) {
        out[0] = '_';
        *needs_lfn = true;
    }
    if (dot && ext_len > 0) {
        size_t ei = 0;
        for (size_t i = 0; i < ext_len && ei < 3; ++i) {
            char ch = dot[1 + i];
            if (ch == ' ') { *needs_lfn = true; continue; }
            char u = upper_c(ch);
            if (u != ch) *needs_lfn = true;
            if (!is_valid_short_char(u)) { u = '_'; *needs_lfn = true; }
            out[8 + ei++] = (uint8_t)u;
        }
    }
    return true;
}

static bool short_name_exists(fat_fs_t *fs, bool fixed_root, uint32_t dir_clus,
                              const uint8_t sname[11]) {
    for (uint32_t off = 0U; off < 65536U * 32U; off += 32U) {
        uint8_t raw[32];
        bool eof = false;
        if (fat_dir_read_at(fs, fixed_root, dir_clus, off, raw, 32U, &eof) != VFS_OK || eof) {
            return false;
        }
        if (raw[0] == 0x00U) return false;
        if (raw[0] == 0xE5U || raw[11] == FAT_ATTR_LFN) continue;
        if (memcmp(raw, sname, 11) == 0) return true;
    }
    return false;
}

static void apply_numeric_tail(uint8_t sname[11], uint32_t n) {
    char tail[8];
    int tlen = 0;
    tail[tlen++] = '~';
    char digits[8];
    int d = 0;
    uint32_t v = n;
    while (v > 0U && d < 6) {
        digits[d++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (d > 0) tail[tlen++] = digits[--d];

    int base_len = 8;
    while (base_len > 0 && sname[base_len - 1] == ' ') --base_len;
    int keep = 8 - tlen;
    if (base_len < keep) keep = base_len;
    for (int i = 0; i < tlen; ++i) {
        sname[keep + i] = (uint8_t)tail[i];
    }
    for (int i = keep + tlen; i < 8; ++i) {
        sname[i] = ' ';
    }
}

static int fat_find_free_slots(fat_fs_t *fs, bool fixed_root, uint32_t dir_clus,
                               uint32_t needed, uint32_t *out_off) {
    uint32_t run = 0U;
    uint32_t run_start = 0U;
    uint32_t limit = fixed_root ? (fs->root_entry_cnt * 32U) : (65536U * 32U);
    for (uint32_t off = 0U; off < limit; off += 32U) {
        uint8_t raw[32];
        bool eof = false;
        int rc = fat_dir_read_at(fs, fixed_root, dir_clus, off, raw, 32U, &eof);
        if (rc != VFS_OK) return rc;
        if (eof) {
            if (fixed_root) return VFS_ERR_NOSPC;
            /* Grow directory by 1 cluster and return start of new cluster or run. */
            if (run == 0U) run_start = off;
            *out_off = run_start;
            return VFS_OK;
        }
        if (raw[0] == 0x00U || raw[0] == 0xE5U) {
            if (run == 0U) run_start = off;
            ++run;
            if (run >= needed) {
                *out_off = run_start;
                return VFS_OK;
            }
        } else {
            run = 0U;
        }
    }
    return VFS_ERR_NOSPC;
}

static int fat_write_new_dirent(fat_fs_t *fs, bool fixed_root, uint32_t dir_clus,
                                const char *name, const fat_dirent_t *template_de,
                                uint32_t *out_short_off) {
    uint8_t sname[11];
    bool needs_lfn = false;
    if (!make_short_name(name, sname, &needs_lfn)) {
        return VFS_ERR_INVAL;
    }
    if (needs_lfn || short_name_exists(fs, fixed_root, dir_clus, sname)) {
        uint8_t base[11];
        memcpy(base, sname, 11);
        for (uint32_t n = 1U; n <= 999U; ++n) {
            memcpy(sname, base, 11);
            apply_numeric_tail(sname, n);
            if (!short_name_exists(fs, fixed_root, dir_clus, sname)) {
                break;
            }
        }
        needs_lfn = true;
    }

    size_t nlen = 0;
    while (name[nlen]) ++nlen;
    uint32_t lfn_count = needs_lfn ? (uint32_t)((nlen + 12U) / 13U) : 0U;
    uint32_t total_slots = lfn_count + 1U;
    uint32_t slot_off = 0U;
    int rc = fat_find_free_slots(fs, fixed_root, dir_clus, total_slots, &slot_off);
    if (rc != VFS_OK) return rc;

    uint8_t cksum = fat_lfn_checksum(sname);
    for (uint32_t i = 0; i < lfn_count; ++i) {
        uint32_t seq = lfn_count - i;
        fat_lfn_t lfn;
        memset(&lfn, 0xFF, sizeof(lfn));
        lfn.ord = (uint8_t)(seq | ((i == 0U) ? 0x40U : 0x00U));
        lfn.attr = FAT_ATTR_LFN;
        lfn.type = 0U;
        lfn.chksum = cksum;
        lfn.fst_clus_lo = 0U;
        size_t base_idx = (size_t)(seq - 1U) * 13U;
        for (int c = 0; c < 13; ++c) {
            size_t si = base_idx + (size_t)c;
            uint16_t u = (si < nlen) ? (uint16_t)(uint8_t)name[si]
                       : (si == nlen) ? 0x0000U : 0xFFFFU;
            if (c < 5) lfn.name1[c] = u;
            else if (c < 11) lfn.name2[c - 5] = u;
            else lfn.name3[c - 11] = u;
        }
        rc = fat_dir_write_at(fs, fixed_root, dir_clus, slot_off + i * 32U, &lfn, 32U, true);
        if (rc != VFS_OK) return rc;
    }

    fat_dirent_t de = *template_de;
    memcpy(de.name, sname, 11);
    uint32_t short_off = slot_off + lfn_count * 32U;
    rc = fat_dir_write_at(fs, fixed_root, dir_clus, short_off, &de, 32U, true);
    if (rc != VFS_OK) return rc;
    if (out_short_off) *out_short_off = short_off;
    return VFS_OK;
}

static int fat_update_dirent(fat_fs_t *fs, const fat_node_priv_t *np, uint32_t first_clus,
                             uint32_t file_size, uint64_t mtime_epoch) {
    fat_dirent_t de;
    bool eof = false;
    int rc = fat_dir_read_at(fs, np->parent_is_fixed_root, np->parent_dir_cluster,
                             np->dir_entry_off, &de, 32U, &eof);
    if (rc != VFS_OK || eof) return VFS_ERR_IO;
    de.fst_clus_lo = (uint16_t)(first_clus & 0xFFFFU);
    de.fst_clus_hi = (uint16_t)((fs->type == FAT_TYPE_32) ? (first_clus >> 16) : 0U);
    de.file_size = file_size;
    uint16_t wd = 0U, wt = 0U;
    epoch_to_fat_dt(mtime_epoch, &wd, &wt);
    de.wrt_date = wd;
    de.wrt_time = wt;
    return fat_dir_write_at(fs, np->parent_is_fixed_root, np->parent_dir_cluster,
                            np->dir_entry_off, &de, 32U, false);
}

static const vfs_node_ops_t g_fat_ops;

static vfs_node_t *fat_make_vnode(vfs_mount_t *mnt, const fat_dirent_t *de,
                                  bool parent_fixed_root, uint32_t parent_clus,
                                  uint32_t entry_off) {
    fat_fs_t *fs = (fat_fs_t *)mnt->priv;
    bool is_dir = (de->attr & FAT_ATTR_DIR) != 0U;
    uint32_t clus = (uint32_t)de->fst_clus_lo;
    if (fs->type == FAT_TYPE_32) {
        clus |= ((uint32_t)de->fst_clus_hi << 16);
    }
    vfs_node_t *vn = vfs_node_alloc(mnt, is_dir ? VFS_NODE_DIR : VFS_NODE_FILE, &g_fat_ops);
    fat_node_priv_t *np = (fat_node_priv_t *)kcalloc(1, sizeof(fat_node_priv_t));
    if (!vn || !np) {
        if (vn) vfs_node_unref(vn);
        kfree(np);
        return NULL;
    }
    np->is_root_fixed = false;
    np->first_cluster = clus;
    np->parent_is_fixed_root = parent_fixed_root;
    np->parent_dir_cluster = parent_clus;
    np->dir_entry_off = entry_off;
    np->file_size = is_dir ? 0U : de->file_size;
    np->attr = de->attr;
    np->is_dir = is_dir;

    vn->ino = ((uint64_t)parent_clus << 32) | (uint64_t)(entry_off + 2U);
    vn->mode = is_dir ? 0755U : 0644U;
    vn->attrs = de->attr;
    vn->size = np->file_size;
    vn->ctime = fat_dt_to_epoch(de->crt_date, de->crt_time);
    vn->mtime = fat_dt_to_epoch(de->wrt_date, de->wrt_time);
    vn->atime = fat_dt_to_epoch(de->lst_acc_date, 0U);
    vn->priv = np;
    return vn;
}

static int fat_lookup(vfs_node_t *dir, const char *name, vfs_node_t **out) {
    fat_fs_t *fs = (fat_fs_t *)dir->mount->priv;
    fat_node_priv_t *dp = (fat_node_priv_t *)dir->priv;
    fat_found_entry_t found;
    int rc = fat_scan_dir(fs, dp->is_root_fixed, dp->first_cluster, name, 0ULL, true, &found);
    if (rc != VFS_OK) return rc;
    vfs_node_t *vn = fat_make_vnode(dir->mount, &found.de, dp->is_root_fixed,
                                    dp->first_cluster, found.entry_off);
    if (!vn) return VFS_ERR_NOMEM;
    *out = vn;
    return VFS_OK;
}

static int fat_create(vfs_node_t *dir, const char *name, vfs_node_type_t type,
                      uint32_t mode, vfs_node_t **out) {
    (void)mode;
    fat_fs_t *fs = (fat_fs_t *)dir->mount->priv;
    fat_node_priv_t *dp = (fat_node_priv_t *)dir->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    if (type != VFS_NODE_FILE && type != VFS_NODE_DIR) return VFS_ERR_UNSUPPORTED;

    fat_found_entry_t existing;
    if (fat_scan_dir(fs, dp->is_root_fixed, dp->first_cluster, name, 0ULL, true, &existing) == VFS_OK) {
        return VFS_ERR_EXIST;
    }

    uint64_t now = vfs_now_epoch();
    uint16_t d = 0U, t = 0U;
    epoch_to_fat_dt(now, &d, &t);

    fat_dirent_t de;
    memset(&de, 0, sizeof(de));
    de.attr = (type == VFS_NODE_DIR) ? FAT_ATTR_DIR : FAT_ATTR_ARCHIVE;
    de.crt_date = d; de.crt_time = t;
    de.wrt_date = d; de.wrt_time = t;
    de.lst_acc_date = d;

    uint32_t new_clus = 0U;
    if (type == VFS_NODE_DIR) {
        int rc = fat_alloc_cluster(fs, &new_clus);
        if (rc != VFS_OK) return rc;
        de.fst_clus_lo = (uint16_t)(new_clus & 0xFFFFU);
        de.fst_clus_hi = (uint16_t)((fs->type == FAT_TYPE_32) ? (new_clus >> 16) : 0U);

        /* Initialize '.' and '..' entries in the new directory. */
        fat_dirent_t dot;
        memset(&dot, 0, sizeof(dot));
        memset(dot.name, ' ', 11);
        dot.name[0] = '.';
        dot.attr = FAT_ATTR_DIR;
        dot.wrt_date = d; dot.wrt_time = t;
        dot.fst_clus_lo = de.fst_clus_lo;
        dot.fst_clus_hi = de.fst_clus_hi;

        fat_dirent_t dotdot;
        memset(&dotdot, 0, sizeof(dotdot));
        memset(dotdot.name, ' ', 11);
        dotdot.name[0] = '.';
        dotdot.name[1] = '.';
        dotdot.attr = FAT_ATTR_DIR;
        dotdot.wrt_date = d; dotdot.wrt_time = t;
        uint32_t pclus = dp->is_root_fixed ? 0U :
                         ((fs->type == FAT_TYPE_32 && dp->first_cluster == fs->root_cluster) ? 0U : dp->first_cluster);
        dotdot.fst_clus_lo = (uint16_t)(pclus & 0xFFFFU);
        dotdot.fst_clus_hi = (uint16_t)((fs->type == FAT_TYPE_32) ? (pclus >> 16) : 0U);

        (void)bcache_write_bytes(fs->dev, cluster_to_byte(fs, new_clus), 32U, &dot, false);
        (void)bcache_write_bytes(fs->dev, cluster_to_byte(fs, new_clus) + 32ULL, 32U, &dotdot, false);
    }

    uint32_t short_off = 0U;
    int rc = fat_write_new_dirent(fs, dp->is_root_fixed, dp->first_cluster, name, &de, &short_off);
    if (rc != VFS_OK) {
        if (new_clus >= 2U) (void)fat_free_chain(fs, new_clus);
        return rc;
    }
    fat_update_fsinfo(fs);
    vfs_node_t *vn = fat_make_vnode(dir->mount, &de, dp->is_root_fixed, dp->first_cluster, short_off);
    if (!vn) return VFS_ERR_NOMEM;
    *out = vn;
    return VFS_OK;
}

static int fat_mark_deleted(fat_fs_t *fs, bool fixed_root, uint32_t dir_clus,
                            const fat_found_entry_t *fe) {
    uint8_t del = 0xE5U;
    for (uint32_t off = fe->lfn_start_off; off <= fe->entry_off; off += 32U) {
        int rc = fat_dir_write_at(fs, fixed_root, dir_clus, off, &del, 1U, false);
        if (rc != VFS_OK) return rc;
    }
    return VFS_OK;
}

static int fat_unlink(vfs_node_t *dir, const char *name) {
    fat_fs_t *fs = (fat_fs_t *)dir->mount->priv;
    fat_node_priv_t *dp = (fat_node_priv_t *)dir->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    fat_found_entry_t fe;
    int rc = fat_scan_dir(fs, dp->is_root_fixed, dp->first_cluster, name, 0ULL, true, &fe);
    if (rc != VFS_OK) return rc;
    if ((fe.de.attr & FAT_ATTR_DIR) != 0U) return VFS_ERR_ISDIR;

    uint32_t clus = (uint32_t)fe.de.fst_clus_lo |
                    ((fs->type == FAT_TYPE_32) ? ((uint32_t)fe.de.fst_clus_hi << 16) : 0U);
    rc = fat_mark_deleted(fs, dp->is_root_fixed, dp->first_cluster, &fe);
    if (rc != VFS_OK) return rc;
    if (clus >= 2U) {
        (void)fat_free_chain(fs, clus);
        fat_update_fsinfo(fs);
    }
    return VFS_OK;
}

static int fat_rmdir(vfs_node_t *dir, const char *name) {
    fat_fs_t *fs = (fat_fs_t *)dir->mount->priv;
    fat_node_priv_t *dp = (fat_node_priv_t *)dir->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    fat_found_entry_t fe;
    int rc = fat_scan_dir(fs, dp->is_root_fixed, dp->first_cluster, name, 0ULL, true, &fe);
    if (rc != VFS_OK) return rc;
    if ((fe.de.attr & FAT_ATTR_DIR) == 0U) return VFS_ERR_NOTDIR;

    uint32_t clus = (uint32_t)fe.de.fst_clus_lo |
                    ((fs->type == FAT_TYPE_32) ? ((uint32_t)fe.de.fst_clus_hi << 16) : 0U);
    fat_found_entry_t child;
    if (fat_scan_dir(fs, false, clus, NULL, 0ULL, false, &child) == 1) {
        return VFS_ERR_NOTEMPTY;
    }
    rc = fat_mark_deleted(fs, dp->is_root_fixed, dp->first_cluster, &fe);
    if (rc != VFS_OK) return rc;
    if (clus >= 2U) {
        (void)fat_free_chain(fs, clus);
        fat_update_fsinfo(fs);
    }
    return VFS_OK;
}

static int fat_rename(vfs_node_t *old_dir, const char *old_name,
                      vfs_node_t *new_dir, const char *new_name) {
    fat_fs_t *fs = (fat_fs_t *)old_dir->mount->priv;
    fat_node_priv_t *od = (fat_node_priv_t *)old_dir->priv;
    fat_node_priv_t *nd = (fat_node_priv_t *)new_dir->priv;
    if (fs->readonly) return VFS_ERR_ROFS;

    fat_found_entry_t src;
    int rc = fat_scan_dir(fs, od->is_root_fixed, od->first_cluster, old_name, 0ULL, true, &src);
    if (rc != VFS_OK) return rc;

    /* Remove destination if it already exists (unless it is the same entry). */
    fat_found_entry_t dst;
    if (fat_scan_dir(fs, nd->is_root_fixed, nd->first_cluster, new_name, 0ULL, true, &dst) == VFS_OK) {
        bool same_dir = (od->is_root_fixed == nd->is_root_fixed) &&
                        (od->is_root_fixed || od->first_cluster == nd->first_cluster);
        bool same_entry = same_dir && (dst.entry_off == src.entry_off);
        if (same_entry) {
            /* Exact same name is a no-op; case-only rename skips unlink so clusters survive. */
            const char *a = src.name;
            const char *b = new_name;
            while (*a && *b && *a == *b) { ++a; ++b; }
            if (*a == '\0' && *b == '\0') {
                return VFS_OK;
            }
        } else {
            if ((dst.de.attr & FAT_ATTR_DIR) != 0U) {
                return VFS_ERR_EXIST;
            }
            rc = fat_unlink(new_dir, new_name);
            if (rc != VFS_OK) return rc;
        }
    }

    uint32_t new_off = 0U;
    rc = fat_write_new_dirent(fs, nd->is_root_fixed, nd->first_cluster, new_name, &src.de, &new_off);
    if (rc != VFS_OK) return rc;
    return fat_mark_deleted(fs, od->is_root_fixed, od->first_cluster, &src);
}

static int64_t fat_read(vfs_node_t *node, uint64_t offset, void *buf, uint64_t len) {
    fat_fs_t *fs = (fat_fs_t *)node->mount->priv;
    fat_node_priv_t *np = (fat_node_priv_t *)node->priv;
    if (offset >= np->file_size || len == 0ULL) return 0;
    uint64_t avail = (uint64_t)np->file_size - offset;
    uint64_t rem = (len < avail) ? len : avail;
    uint64_t done = 0ULL;
    uint8_t *dst = (uint8_t *)buf;

    uint32_t clus_idx = (uint32_t)(offset / fs->bpc);
    uint32_t in_clus = (uint32_t)(offset % fs->bpc);
    uint32_t c = np->first_cluster;
    for (uint32_t i = 0; i < clus_idx; ++i) {
        if (c < 2U || is_eoc(fs, c)) return (int64_t)done;
        int rc = fat_table_read(fs, c, &c);
        if (rc != VFS_OK) return rc;
    }

    while (rem > 0ULL && c >= 2U && !is_eoc(fs, c)) {
        uint32_t chunk = fs->bpc - in_clus;
        if ((uint64_t)chunk > rem) chunk = (uint32_t)rem;
        if (bcache_read_bytes(fs->dev, cluster_to_byte(fs, c) + in_clus, chunk, dst) != 0) {
            return (done > 0ULL) ? (int64_t)done : VFS_ERR_IO;
        }
        dst += chunk;
        done += chunk;
        rem -= chunk;
        in_clus = 0U;
        if (rem > 0ULL) {
            int rc = fat_table_read(fs, c, &c);
            if (rc != VFS_OK) break;
        }
    }
    return (int64_t)done;
}

static int64_t fat_write(vfs_node_t *node, uint64_t offset, const void *buf, uint64_t len) {
    fat_fs_t *fs = (fat_fs_t *)node->mount->priv;
    fat_node_priv_t *np = (fat_node_priv_t *)node->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    if (len == 0ULL) return 0;
    if (offset + len > 0xFFFFFFFFULL) return VFS_ERR_NOSPC;

    if (np->first_cluster < 2U) {
        uint32_t nc = 0U;
        int rc = fat_alloc_cluster(fs, &nc);
        if (rc != VFS_OK) return rc;
        np->first_cluster = nc;
    }

    uint32_t clus_idx = (uint32_t)(offset / fs->bpc);
    uint32_t in_clus = (uint32_t)(offset % fs->bpc);
    uint32_t c = np->first_cluster;
    for (uint32_t i = 0; i < clus_idx; ++i) {
        uint32_t next = 0U;
        int rc = fat_table_read(fs, c, &next);
        if (rc != VFS_OK) return rc;
        if (is_eoc(fs, next)) {
            uint32_t nc = 0U;
            rc = fat_alloc_cluster(fs, &nc);
            if (rc != VFS_OK) return rc;
            rc = fat_table_write(fs, c, nc);
            if (rc != VFS_OK) return rc;
            next = nc;
        }
        c = next;
    }

    const uint8_t *src = (const uint8_t *)buf;
    uint64_t rem = len;
    uint64_t done = 0ULL;
    while (rem > 0ULL) {
        uint32_t chunk = fs->bpc - in_clus;
        if ((uint64_t)chunk > rem) chunk = (uint32_t)rem;
        if (bcache_write_bytes(fs->dev, cluster_to_byte(fs, c) + in_clus, chunk, src, false) != 0) {
            break;
        }
        src += chunk;
        done += chunk;
        rem -= chunk;
        in_clus = 0U;
        if (rem > 0ULL) {
            uint32_t next = 0U;
            int rc = fat_table_read(fs, c, &next);
            if (rc != VFS_OK) break;
            if (is_eoc(fs, next)) {
                uint32_t nc = 0U;
                rc = fat_alloc_cluster(fs, &nc);
                if (rc != VFS_OK) break;
                rc = fat_table_write(fs, c, nc);
                if (rc != VFS_OK) break;
                next = nc;
            }
            c = next;
        }
    }

    uint32_t new_end = (uint32_t)(offset + done);
    if (new_end > np->file_size) {
        np->file_size = new_end;
        node->size = new_end;
    }
    uint64_t now = vfs_now_epoch();
    node->mtime = now;
    (void)fat_update_dirent(fs, np, np->first_cluster, np->file_size, now);
    fat_update_fsinfo(fs);
    return (int64_t)done;
}

static int fat_truncate(vfs_node_t *node, uint64_t new_size) {
    fat_fs_t *fs = (fat_fs_t *)node->mount->priv;
    fat_node_priv_t *np = (fat_node_priv_t *)node->priv;
    if (fs->readonly) return VFS_ERR_ROFS;
    if (new_size == 0ULL) {
        if (np->first_cluster >= 2U) {
            (void)fat_free_chain(fs, np->first_cluster);
            np->first_cluster = 0U;
        }
        np->file_size = 0U;
        node->size = 0ULL;
    } else if (new_size < np->file_size) {
        uint32_t keep = (uint32_t)((new_size + fs->bpc - 1ULL) / fs->bpc);
        uint32_t c = np->first_cluster;
        for (uint32_t i = 1U; i < keep && c >= 2U && !is_eoc(fs, c); ++i) {
            (void)fat_table_read(fs, c, &c);
        }
        if (c >= 2U && !is_eoc(fs, c)) {
            uint32_t next = 0U;
            if (fat_table_read(fs, c, &next) == VFS_OK && next >= 2U && !is_eoc(fs, next)) {
                (void)fat_table_write(fs, c, eoc_val(fs));
                (void)fat_free_chain(fs, next);
            }
        }
        np->file_size = (uint32_t)new_size;
        node->size = new_size;
    }
    uint64_t now = vfs_now_epoch();
    node->mtime = now;
    fat_update_fsinfo(fs);
    return fat_update_dirent(fs, np, np->first_cluster, np->file_size, now);
}

static int fat_readdir(vfs_node_t *dir, uint64_t index, vfs_dirent_t *out) {
    fat_fs_t *fs = (fat_fs_t *)dir->mount->priv;
    fat_node_priv_t *dp = (fat_node_priv_t *)dir->priv;
    fat_found_entry_t fe;
    int rc = fat_scan_dir(fs, dp->is_root_fixed, dp->first_cluster, NULL, index, false, &fe);
    if (rc != 1) return rc;
    vfs_str_copy(out->name, sizeof(out->name), fe.name);
    out->ino = ((uint64_t)dp->first_cluster << 32) | (uint64_t)(fe.entry_off + 2U);
    out->type = ((fe.de.attr & FAT_ATTR_DIR) != 0U) ? VFS_NODE_DIR : VFS_NODE_FILE;
    out->attrs = fe.de.attr;
    out->size = (out->type == VFS_NODE_DIR) ? 0ULL : (uint64_t)fe.de.file_size;
    out->mtime = fat_dt_to_epoch(fe.de.wrt_date, fe.de.wrt_time);
    return 1;
}

static int fat_stat(vfs_node_t *node, vfs_stat_t *out) {
    fat_fs_t *fs = (fat_fs_t *)node->mount->priv;
    memset(out, 0, sizeof(*out));
    out->ino = node->ino;
    out->type = node->type;
    out->mode = node->mode;
    out->attrs = node->attrs;
    out->size = node->size;
    out->blocks = (node->size + fs->bpc - 1ULL) / fs->bpc;
    out->ctime = node->ctime;
    out->mtime = node->mtime;
    out->atime = node->atime;
    return VFS_OK;
}

static void fat_release(vfs_node_t *node) {
    if (node->priv) {
        kfree(node->priv);
        node->priv = NULL;
    }
}

static const vfs_node_ops_t g_fat_ops = {
    .lookup   = fat_lookup,
    .create   = fat_create,
    .unlink   = fat_unlink,
    .rmdir    = fat_rmdir,
    .rename   = fat_rename,
    .read     = fat_read,
    .write    = fat_write,
    .truncate = fat_truncate,
    .readdir  = fat_readdir,
    .stat     = fat_stat,
    .sync     = NULL,
    .release  = fat_release,
};

static bool fat_probe(blkdev_t *dev) {
    if (!dev || dev->sector_size < 512U) {
        return false;
    }
    fat_fs_t tmp;
    return parse_bpb(dev, &tmp);
}

static int fat_mount(vfs_mount_t *mnt, blkdev_t *dev, uint32_t flags, const char *opts) {
    (void)opts;
    if (!dev) return VFS_ERR_INVAL;
    fat_fs_t *fs = (fat_fs_t *)kcalloc(1, sizeof(fat_fs_t));
    if (!fs) return VFS_ERR_NOMEM;
    if (!parse_bpb(dev, fs)) {
        kfree(fs);
        return VFS_ERR_CORRUPT;
    }
    if ((flags & VFS_MNT_READONLY) != 0U) {
        fs->readonly = true;
    }
    if (fs->readonly) {
        mnt->flags |= VFS_MNT_READONLY;
    }

    if (fs->type == FAT_TYPE_12) {
        vfs_str_copy(mnt->fs_name, sizeof(mnt->fs_name), "fat12");
    } else if (fs->type == FAT_TYPE_16) {
        vfs_str_copy(mnt->fs_name, sizeof(mnt->fs_name), "fat16");
    } else {
        vfs_str_copy(mnt->fs_name, sizeof(mnt->fs_name), "fat32");
    }

    /* Count free clusters lazily (skip for huge FAT32 if FSInfo is valid). */
    if (fs->type == FAT_TYPE_32 && fs->fsinfo_sec != 0U) {
        uint8_t sec[512];
        if (bcache_read_bytes(dev, (uint64_t)fs->fsinfo_sec * fs->bps, 512U, sec) == 0 &&
            rd32(sec) == 0x41615252U && rd32(sec + 484) == 0x61417272U) {
            fs->free_clusters = rd32(sec + 488);
            uint32_t hint = rd32(sec + 492);
            if (hint >= 2U && hint < fs->cluster_count + 2U) {
                fs->next_free_hint = hint;
            }
        }
    }

    /* Read volume label from boot sector if present. */
    uint8_t bpb[512];
    if (bcache_read_bytes(dev, 0ULL, 512U, bpb) == 0) {
        const uint8_t *lbl = (fs->type == FAT_TYPE_32) ? (bpb + 71) : (bpb + 43);
        int end = 10;
        while (end >= 0 && lbl[end] == ' ') --end;
        if (end >= 0) {
            size_t len = (size_t)(end + 1);
            if (len >= sizeof(mnt->label)) len = sizeof(mnt->label) - 1;
            memcpy(mnt->label, lbl, len);
            mnt->label[len] = '\0';
        }
    }

    vfs_node_t *root = vfs_node_alloc(mnt, VFS_NODE_DIR, &g_fat_ops);
    fat_node_priv_t *rp = (fat_node_priv_t *)kcalloc(1, sizeof(fat_node_priv_t));
    if (!root || !rp) {
        if (root) vfs_node_unref(root);
        kfree(rp);
        kfree(fs);
        return VFS_ERR_NOMEM;
    }
    rp->is_root_fixed = (fs->type != FAT_TYPE_32);
    rp->first_cluster = (fs->type == FAT_TYPE_32) ? fs->root_cluster : 0U;
    rp->is_dir = true;
    root->ino = 1ULL;
    root->mode = 0755U;
    root->attrs = VFS_ATTR_DIRECTORY;
    root->priv = rp;

    mnt->priv = fs;
    mnt->root = root;
    return VFS_OK;
}

static int fat_unmount(vfs_mount_t *mnt) {
    fat_fs_t *fs = (fat_fs_t *)mnt->priv;
    if (fs) {
        if (!fs->readonly) {
            fat_update_fsinfo(fs);
            (void)bcache_sync_dev(fs->dev);
        }
        kfree(fs);
        mnt->priv = NULL;
    }
    return VFS_OK;
}

static int fat_statvfs(vfs_mount_t *mnt, vfs_statvfs_t *out) {
    fat_fs_t *fs = (fat_fs_t *)mnt->priv;
    if (fs->free_clusters == 0xFFFFFFFFU) {
        uint32_t free_c = 0U;
        for (uint32_t c = 2U; c < fs->cluster_count + 2U; ++c) {
            uint32_t v = 0U;
            if (fat_table_read(fs, c, &v) == VFS_OK && v == 0U) {
                ++free_c;
            }
        }
        fs->free_clusters = free_c;
    }
    out->total_bytes = (uint64_t)fs->cluster_count * (uint64_t)fs->bpc;
    out->free_bytes  = (uint64_t)fs->free_clusters * (uint64_t)fs->bpc;
    out->used_bytes  = (out->total_bytes > out->free_bytes)
                           ? (out->total_bytes - out->free_bytes) : 0ULL;
    out->block_size  = fs->bpc;
    return VFS_OK;
}

static int fat_sync(vfs_mount_t *mnt) {
    fat_fs_t *fs = (fat_fs_t *)mnt->priv;
    if (fs && !fs->readonly) {
        fat_update_fsinfo(fs);
    }
    return VFS_OK;
}

static const vfs_fs_driver_t g_fat_driver = {
    .name    = "fat",
    .probe   = fat_probe,
    .mount   = fat_mount,
    .unmount = fat_unmount,
    .statvfs = fat_statvfs,
    .sync    = fat_sync,
};

const vfs_fs_driver_t *fat_get_driver(void) {
    return &g_fat_driver;
}
