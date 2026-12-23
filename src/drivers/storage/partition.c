#include "drivers/storage/partition.h"
#include "drivers/storage/crc32.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);
extern int   memcmp(const void *lhs, const void *rhs, size_t count);

/* 5357414E-4653-4F53-0001-5357414E4F53 */
const uint8_t PART_GUID_SWANFS[16] = {
    0x4E, 0x41, 0x57, 0x53, 0x53, 0x46, 0x53, 0x4F,
    0x00, 0x01, 0x53, 0x57, 0x41, 0x4E, 0x4F, 0x53
};

/* C12A7328-F81F-11D2-BA4B-00A0C93EC93B */
const uint8_t PART_GUID_ESP[16] = {
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
};

/* EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 */
const uint8_t PART_GUID_MSFT[16] = {
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
    0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
};

typedef struct __attribute__((packed)) {
    uint8_t  status;
    uint8_t  chs_first[3];
    uint8_t  type;
    uint8_t  chs_last[3];
    uint32_t lba_start;
    uint32_t sector_count;
} mbr_part_entry_t;

typedef struct __attribute__((packed)) {
    uint8_t          boot[446];
    mbr_part_entry_t parts[4];
    uint16_t         sig; /* 0xAA55 */
} mbr_sector_t;

typedef struct __attribute__((packed)) {
    uint8_t  signature[8]; /* "EFI PART" */
    uint32_t revision;
    uint32_t header_size;
    uint32_t header_crc32;
    uint32_t reserved;
    uint64_t current_lba;
    uint64_t backup_lba;
    uint64_t first_usable_lba;
    uint64_t last_usable_lba;
    uint8_t  disk_guid[16];
    uint64_t part_entry_lba;
    uint32_t num_part_entries;
    uint32_t part_entry_size;
    uint32_t part_array_crc32;
} gpt_header_t;

typedef struct __attribute__((packed)) {
    uint8_t  type_guid[16];
    uint8_t  unique_guid[16];
    uint64_t first_lba;
    uint64_t last_lba;
    uint64_t attrs;
    uint16_t name_utf16[36];
} gpt_entry_t;

typedef struct {
    blkdev_t *parent;
    uint64_t  start_lba;
    uint64_t  sector_count;
} part_priv_t;

bool part_guid_eq(const uint8_t a[16], const uint8_t b[16]) {
    return memcmp(a, b, 16) == 0;
}

bool part_guid_is_zero(const uint8_t g[16]) {
    for (int i = 0; i < 16; ++i) {
        if (g[i] != 0U) {
            return false;
        }
    }
    return true;
}

static int part_read(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf) {
    part_priv_t *p = (part_priv_t *)dev->priv;
    if (!p || !p->parent) {
        return -1;
    }
    if (lba > p->sector_count || (uint64_t)count > (p->sector_count - lba)) {
        return -1;
    }
    return blk_read(p->parent, p->start_lba + lba, count, buf);
}

static int part_write(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    part_priv_t *p = (part_priv_t *)dev->priv;
    if (!p || !p->parent) {
        return -1;
    }
    if (lba > p->sector_count || (uint64_t)count > (p->sector_count - lba)) {
        return -1;
    }
    return blk_write(p->parent, p->start_lba + lba, count, buf);
}

static int part_flush(blkdev_t *dev) {
    part_priv_t *p = (part_priv_t *)dev->priv;
    if (!p || !p->parent) {
        return -1;
    }
    return blk_flush(p->parent);
}

static void part_destroy(blkdev_t *dev) {
    if (dev->priv) {
        kfree(dev->priv);
        dev->priv = NULL;
    }
    kfree(dev);
}

static const blkdev_ops_t g_part_ops = {
    .read    = part_read,
    .write   = part_write,
    .flush   = part_flush,
    .destroy = part_destroy,
};

static void make_part_name(const char *parent_name, uint32_t num, char *out, size_t cap) {
    size_t pos = 0;
    while (parent_name[pos] && pos + 1 < cap) {
        out[pos] = parent_name[pos];
        ++pos;
    }
    if (pos + 1 < cap) {
        out[pos++] = 'p';
    }
    char digits[12];
    int d = 0;
    if (num == 0U) {
        digits[d++] = '0';
    } else {
        while (num > 0U && d < 12) {
            digits[d++] = (char)('0' + (num % 10U));
            num /= 10U;
        }
    }
    while (d > 0 && pos + 1 < cap) {
        out[pos++] = digits[--d];
    }
    out[pos] = '\0';
}

static bool register_partition(blkdev_t *parent, uint32_t part_num,
                               uint64_t start_lba, uint64_t count,
                               const uint8_t *type_guid, uint8_t mbr_type) {
    if (count == 0ULL || start_lba >= parent->sector_count ||
        count > (parent->sector_count - start_lba)) {
        return false;
    }
    blkdev_t *child = (blkdev_t *)kcalloc(1, sizeof(blkdev_t));
    part_priv_t *priv = (part_priv_t *)kcalloc(1, sizeof(part_priv_t));
    if (!child || !priv) {
        kfree(child);
        kfree(priv);
        return false;
    }
    priv->parent = parent;
    priv->start_lba = start_lba;
    priv->sector_count = count;

    make_part_name(parent->name, part_num, child->name, sizeof(child->name));
    child->bus_type = BLK_BUS_PART;
    child->sector_size = parent->sector_size;
    child->sector_count = count;
    child->flags = (parent->flags & (BLK_FLAG_READONLY | BLK_FLAG_REMOVABLE)) | BLK_FLAG_PARTITION;
    child->parent = parent;
    child->part_start_lba = start_lba;
    if (type_guid) {
        memcpy(child->part_type_guid, type_guid, 16);
    }
    child->part_mbr_type = mbr_type;
    child->ops = &g_part_ops;
    child->priv = priv;

    if (blk_register(child) != 0) {
        kfree(priv);
        kfree(child);
        return false;
    }
    return true;
}

static bool validate_gpt_header(const uint8_t *sec, uint32_t sec_size, uint64_t expected_lba,
                                gpt_header_t *out_hdr) {
    if (sec_size < sizeof(gpt_header_t)) {
        return false;
    }
    if (memcmp(sec, "EFI PART", 8) != 0) {
        return false;
    }
    gpt_header_t hdr;
    memcpy(&hdr, sec, sizeof(hdr));
    if (hdr.header_size < sizeof(gpt_header_t) || hdr.header_size > sec_size) {
        return false;
    }
    if (hdr.current_lba != expected_lba) {
        return false;
    }
    if (hdr.part_entry_size < sizeof(gpt_entry_t) || hdr.part_entry_size > 1024U) {
        return false;
    }
    if (hdr.num_part_entries == 0U || hdr.num_part_entries > 256U) {
        return false;
    }

    uint8_t copy[512];
    uint32_t check_len = hdr.header_size;
    if (check_len > sizeof(copy)) {
        return false;
    }
    memcpy(copy, sec, check_len);
    memset(copy + 16, 0, 4); /* Zero header_crc32 field */
    uint32_t calc = crc32_ieee(copy, check_len);
    if (calc != hdr.header_crc32) {
        return false;
    }
    *out_hdr = hdr;
    return true;
}

static int parse_gpt_from_header(blkdev_t *disk, const gpt_header_t *hdr) {
    uint32_t ss = disk->sector_size;
    uint32_t array_bytes = hdr->num_part_entries * hdr->part_entry_size;
    uint32_t array_secs = (array_bytes + ss - 1U) / ss;
    if (hdr->part_entry_lba >= disk->sector_count ||
        (uint64_t)array_secs > (disk->sector_count - hdr->part_entry_lba)) {
        return -1;
    }

    uint8_t *entries = (uint8_t *)kmalloc((size_t)array_secs * (size_t)ss);
    if (!entries) {
        return -1;
    }
    if (blk_read(disk, hdr->part_entry_lba, array_secs, entries) != 0) {
        kfree(entries);
        return -1;
    }
    uint32_t calc_crc = crc32_ieee(entries, array_bytes);
    if (calc_crc != hdr->part_array_crc32) {
        kfree(entries);
        return -1;
    }

    int registered = 0;
    for (uint32_t i = 0; i < hdr->num_part_entries; ++i) {
        gpt_entry_t e;
        memcpy(&e, entries + (size_t)i * hdr->part_entry_size, sizeof(e));
        if (part_guid_is_zero(e.type_guid)) {
            continue;
        }
        if (e.last_lba < e.first_lba || e.first_lba == 0ULL) {
            continue;
        }
        uint64_t count = (e.last_lba - e.first_lba) + 1ULL;
        if (register_partition(disk, i + 1U, e.first_lba, count, e.type_guid, 0U)) {
            ++registered;
        }
    }
    kfree(entries);
    return registered;
}

static bool looks_like_vbr_superfloppy(const uint8_t *sec0) {
    /* FAT boot sectors start with 0xEB xx 0x90 or 0xE9 xx xx and have valid BPB fields. */
    bool jmp_ok = (sec0[0] == 0xEBU && sec0[2] == 0x90U) || (sec0[0] == 0xE9U);
    if (!jmp_ok) {
        return false;
    }
    uint16_t bps = (uint16_t)sec0[11] | ((uint16_t)sec0[12] << 8);
    uint8_t  spc = sec0[13];
    uint16_t rsv = (uint16_t)sec0[14] | ((uint16_t)sec0[15] << 8);
    uint8_t  nfats = sec0[16];
    bool bps_ok = (bps == 512U || bps == 1024U || bps == 2048U || bps == 4096U);
    bool spc_ok = (spc != 0U && (spc & (spc - 1U)) == 0U);
    return bps_ok && spc_ok && rsv != 0U && (nfats == 1U || nfats == 2U);
}

static int parse_ebr_chain(blkdev_t *disk, uint64_t ext_base, uint32_t *next_num) {
    uint8_t *sec = (uint8_t *)kmalloc(disk->sector_size);
    if (!sec) {
        return 0;
    }
    int added = 0;
    uint64_t cur_ebr = ext_base;
    for (int hop = 0; hop < 32; ++hop) {
        if (cur_ebr >= disk->sector_count) {
            break;
        }
        if (blk_read(disk, cur_ebr, 1, sec) != 0) {
            break;
        }
        mbr_sector_t ebr;
        memcpy(&ebr, sec, sizeof(ebr));
        if (ebr.sig != 0xAA55U) {
            break;
        }
        if (ebr.parts[0].type != 0U && ebr.parts[0].sector_count != 0U) {
            uint64_t start = cur_ebr + (uint64_t)ebr.parts[0].lba_start;
            if (register_partition(disk, (*next_num)++, start,
                                   (uint64_t)ebr.parts[0].sector_count,
                                   NULL, ebr.parts[0].type)) {
                ++added;
            }
        }
        if (ebr.parts[1].type == 0U || ebr.parts[1].lba_start == 0U) {
            break;
        }
        uint64_t next_ebr = ext_base + (uint64_t)ebr.parts[1].lba_start;
        if (next_ebr == cur_ebr) {
            break;
        }
        cur_ebr = next_ebr;
    }
    kfree(sec);
    return added;
}

int part_scan_disk(blkdev_t *disk) {
    if (!disk || disk->sector_size < 512U || disk->sector_count < 2ULL) {
        return 0;
    }
    if ((disk->flags & BLK_FLAG_PARTITION) != 0U) {
        return 0;
    }

    uint8_t *sec = (uint8_t *)kmalloc(disk->sector_size);
    if (!sec) {
        return -1;
    }
    if (blk_read(disk, 0ULL, 1U, sec) != 0) {
        kfree(sec);
        return -1;
    }

    mbr_sector_t mbr;
    memcpy(&mbr, sec, sizeof(mbr));
    if (mbr.sig != 0xAA55U) {
        kfree(sec);
        return 0;
    }

    /* Superfloppy FAT images (like build/swanos.img) carry 0xAA55 in sector 0! */
    if (looks_like_vbr_superfloppy(sec)) {
        kfree(sec);
        return 0;
    }

    bool has_protective = false;
    for (int i = 0; i < 4; ++i) {
        if (mbr.parts[i].type == 0xEEU) {
            has_protective = true;
            break;
        }
    }

    if (has_protective) {
        gpt_header_t hdr;
        bool ok = false;
        /* Try primary GPT header at LBA 1. */
        if (blk_read(disk, 1ULL, 1U, sec) == 0 &&
            validate_gpt_header(sec, disk->sector_size, 1ULL, &hdr)) {
            int n = parse_gpt_from_header(disk, &hdr);
            if (n >= 0) {
                kfree(sec);
                return n;
            }
        }
        /* Fallback: backup GPT header at last LBA. */
        uint64_t backup_lba = disk->sector_count - 1ULL;
        if (backup_lba > 1ULL &&
            blk_read(disk, backup_lba, 1U, sec) == 0 &&
            validate_gpt_header(sec, disk->sector_size, backup_lba, &hdr)) {
            int n = parse_gpt_from_header(disk, &hdr);
            if (n >= 0) {
                ok = true;
                kfree(sec);
                return n;
            }
        }
        (void)ok;
        kfree(sec);
        return -1;
    }

    /* Standard MBR + optional EBR extended partition chain. */
    kfree(sec);
    int registered = 0;
    uint32_t next_ext = 5U;
    for (int i = 0; i < 4; ++i) {
        const mbr_part_entry_t *pe = &mbr.parts[i];
        if (pe->type == 0U || pe->sector_count == 0U) {
            continue;
        }
        if (pe->type == 0x05U || pe->type == 0x0FU || pe->type == 0x85U) {
            registered += parse_ebr_chain(disk, (uint64_t)pe->lba_start, &next_ext);
            continue;
        }
        if (register_partition(disk, (uint32_t)(i + 1), (uint64_t)pe->lba_start,
                               (uint64_t)pe->sector_count, NULL, pe->type)) {
            ++registered;
        }
    }
    return registered;
}
