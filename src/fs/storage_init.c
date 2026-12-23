#include "fs/storage_init.h"
#include "drivers/storage/ahci.h"
#include "drivers/storage/ata_pio.h"
#include "drivers/storage/bcache.h"
#include "drivers/storage/block.h"
#include "drivers/storage/crc32.h"
#include "drivers/storage/nvme.h"
#include "drivers/storage/partition.h"
#include "drivers/storage/ramdisk.h"
#include "drivers/usb/usb_msc.h"
#include "fs/devfs.h"
#include "fs/fat.h"
#include "fs/ramfs.h"
#include "fs/swanfs.h"
#include "fs/vfs.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);
extern int   memcmp(const void *lhs, const void *rhs, size_t count);

static void log_u32(uint32_t v) {
    char buf[16];
    int d = 0;
    if (v == 0U) {
        buf[d++] = '0';
    } else {
        while (v > 0U && d < 12) {
            buf[d++] = (char)('0' + (v % 10U));
            v /= 10U;
        }
    }
    char out[16];
    int n = 0;
    while (d > 0) {
        out[n++] = buf[--d];
    }
    out[n] = '\0';
    serial_write_str(out);
}

static bool has_efi_boot(char drive) {
    char p[32];
    p[0] = drive;
    vfs_str_copy(p + 1, sizeof(p) - 1, ":\\EFI\\BOOT\\BOOTX64.EFI");
    vfs_stat_t st;
    return vfs_stat(p, &st) == VFS_OK && st.type == VFS_NODE_FILE && st.size > 0ULL;
}

static bool run_swanfs_wal_crash_test(void) {
    /* Allocate a 1 MiB backing buffer (256 x 4 KiB blocks). */
    const uint64_t size_bytes = 1024ULL * 1024ULL;
    uint8_t *backing = (uint8_t *)kmalloc((size_t)size_bytes);
    if (!backing) return false;
    memset(backing, 0, (size_t)size_bytes);

    blkdev_t *rd = ramdisk_create_from_buf("tst0", backing, size_bytes, false);
    if (!rd) { kfree(backing); return false; }

    bool ok = false;
    if (swanfs_format(rd, "TEST") != VFS_OK) goto done;
    if (vfs_mount('T', "swanfs", rd, 0U, NULL) != VFS_OK) goto done;

    /* 1. Basic create/write/read/mkdir/rename/unlink test. */
    if (vfs_mkdir("T:\\DIR") != VFS_OK) goto done_umnt;
    const char *msg = "SwanOS WAL persistence check!";
    if (vfs_write_all("T:\\DIR\\HELLO.TXT", msg, 29ULL) != VFS_OK) goto done_umnt;
    void *rb = NULL; uint64_t rs = 0ULL;
    if (vfs_read_all("T:\\DIR\\HELLO.TXT", &rb, &rs, 4096ULL) != VFS_OK) goto done_umnt;
    bool match = (rs == 29ULL && memcmp(rb, msg, 29) == 0);
    kfree(rb);
    if (!match) goto done_umnt;
    if (vfs_rename("T:\\DIR\\HELLO.TXT", "T:\\DIR\\RENAMED.TXT") != VFS_OK) goto done_umnt;
    if (vfs_unlink("T:\\DIR\\RENAMED.TXT") != VFS_OK) goto done_umnt;
    if (vfs_rmdir("T:\\DIR") != VFS_OK) goto done_umnt;
    if (vfs_unmount('T') != VFS_OK) goto done;

    /* 2. Simulated WAL crash with committed TX: inject a valid committed TX into
     * journal slot 0 modifying block `data_start` with a canary pattern, while leaving
     * the home block zeroed. Mounting MUST replay it! */
    uint8_t *sb_raw = backing;
    swanfs_sb_t sb;
    memcpy(&sb, sb_raw, sizeof(sb));
    uint64_t target_blk = sb.data_start;
    uint64_t jbase_off = sb.journal_start * SWANFS_BLOCK_SIZE;
    uint64_t tx_id = sb.last_tx_id + 1ULL;

    /* Zero home block first. */
    memset(backing + target_blk * SWANFS_BLOCK_SIZE, 0, SWANFS_BLOCK_SIZE);

    /* Craft post-image with magic canary. */
    uint8_t post[SWANFS_BLOCK_SIZE];
    memset(post, 0, sizeof(post));
    memcpy(post, "WAL_REPLAY_CANARY_OK", 20);

    /* BEGIN record at slot 0. */
    uint8_t jblk[SWANFS_BLOCK_SIZE];
    memset(jblk, 0, sizeof(jblk));
    swanfs_wal_hdr_t bh;
    memset(&bh, 0, sizeof(bh));
    bh.magic = SWANFS_WAL_MAGIC;
    bh.rec_type = SWANFS_WAL_BEGIN;
    bh.tx_id = tx_id;
    bh.data_len = 1U;
    memcpy(jblk, &bh, sizeof(bh));
    uint32_t c = crc32c(jblk, SWANFS_BLOCK_SIZE);
    memcpy(jblk + offsetof(swanfs_wal_hdr_t, crc32c), &c, 4);
    memcpy(backing + jbase_off, jblk, SWANFS_BLOCK_SIZE);

    /* DATA header at slot 1 + post-image at slot 2. */
    memset(jblk, 0, sizeof(jblk));
    swanfs_wal_hdr_t dh;
    memset(&dh, 0, sizeof(dh));
    dh.magic = SWANFS_WAL_MAGIC;
    dh.rec_type = SWANFS_WAL_DATA;
    dh.tx_id = tx_id;
    dh.target_blk = target_blk;
    dh.data_len = SWANFS_BLOCK_SIZE;
    dh.crc32c = 0U;
    uint32_t dc = crc32c_update(0xFFFFFFFFU, &dh, sizeof(dh));
    dc = crc32c_update(dc, post, SWANFS_BLOCK_SIZE) ^ 0xFFFFFFFFU;
    dh.crc32c = dc;
    memcpy(jblk, &dh, sizeof(dh));
    memcpy(backing + jbase_off + SWANFS_BLOCK_SIZE, jblk, SWANFS_BLOCK_SIZE);
    memcpy(backing + jbase_off + 2ULL * SWANFS_BLOCK_SIZE, post, SWANFS_BLOCK_SIZE);

    /* COMMIT record at slot 3. */
    memset(jblk, 0, sizeof(jblk));
    swanfs_wal_hdr_t ch;
    memset(&ch, 0, sizeof(ch));
    ch.magic = SWANFS_WAL_MAGIC;
    ch.rec_type = SWANFS_WAL_COMMIT;
    ch.tx_id = tx_id;
    ch.data_len = 1U;
    memcpy(jblk, &ch, sizeof(ch));
    c = crc32c(jblk, SWANFS_BLOCK_SIZE);
    memcpy(jblk + offsetof(swanfs_wal_hdr_t, crc32c), &c, 4);
    memcpy(backing + jbase_off + 3ULL * SWANFS_BLOCK_SIZE, jblk, SWANFS_BLOCK_SIZE);

    /* Mark superblock dirty and update its CRC32C. */
    sb.flags = SWANFS_FLAG_DIRTY;
    memset(jblk, 0, sizeof(jblk));
    memcpy(jblk, &sb, sizeof(sb));
    memset(jblk + offsetof(swanfs_sb_t, crc32c), 0, 4);
    c = crc32c(jblk, SWANFS_BLOCK_SIZE);
    memcpy(jblk + offsetof(swanfs_sb_t, crc32c), &c, 4);
    memcpy(backing, jblk, SWANFS_BLOCK_SIZE);

    bcache_invalidate_dev(rd);
    if (vfs_mount('T', "swanfs", rd, 0U, NULL) != VFS_OK) goto done;
    bool replayed_ok = (swanfs_last_replayed_tx_count() == 1U) &&
                       (memcmp(backing + target_blk * SWANFS_BLOCK_SIZE, "WAL_REPLAY_CANARY_OK", 20) == 0);
    (void)vfs_unmount('T');
    if (!replayed_ok) goto done;

    /* 3. Simulated torn/uncommitted WAL crash (no COMMIT record): home block MUST stay untouched! */
    memset(backing + target_blk * SWANFS_BLOCK_SIZE, 0xAA, SWANFS_BLOCK_SIZE);
    memset(jblk, 0, sizeof(jblk));
    bh.tx_id = tx_id + 1ULL;
    bh.crc32c = 0U;
    memcpy(jblk, &bh, sizeof(bh));
    c = crc32c(jblk, SWANFS_BLOCK_SIZE);
    memcpy(jblk + offsetof(swanfs_wal_hdr_t, crc32c), &c, 4);
    memcpy(backing + jbase_off, jblk, SWANFS_BLOCK_SIZE);
    memset(backing + jbase_off + 3ULL * SWANFS_BLOCK_SIZE, 0, SWANFS_BLOCK_SIZE); /* Wipe COMMIT */

    bcache_invalidate_dev(rd);
    if (vfs_mount('T', "swanfs", rd, 0U, NULL) != VFS_OK) goto done;
    bool discarded_ok = (swanfs_last_replayed_tx_count() == 0U) &&
                        (backing[target_blk * SWANFS_BLOCK_SIZE] == 0xAAU);
    (void)vfs_unmount('T');
    ok = discarded_ok;
    goto done;

done_umnt:
    (void)vfs_unmount('T');
done:
    ramdisk_destroy(rd);
    kfree(backing);
    return ok;
}

static bool run_storage_self_tests(void) {
    /* Verify CRC32 IEEE & CRC32C against standard check value "123456789". */
    const char *vec = "123456789";
    if (crc32_ieee(vec, 9) != 0xCBF43926U) return false;
    if (crc32c(vec, 9) != 0xE3069283U) return false;

    /* Verify VFS on R:\ (RamFS). */
    const char *rtest = "R:\\_SELFTEST.TXT";
    const char *data = "ramfs-ok";
    if (vfs_write_all(rtest, data, 8ULL) != VFS_OK) return false;
    void *buf = NULL; uint64_t sz = 0ULL;
    if (vfs_read_all(rtest, &buf, &sz, 1024ULL) != VFS_OK) return false;
    bool ram_ok = (sz == 8ULL && memcmp(buf, data, 8) == 0);
    kfree(buf);
    (void)vfs_unlink(rtest);
    if (!ram_ok) return false;

    /* Verify DevFS V:\zero returns zero bytes. */
    int zfd = vfs_open("V:\\zero", VFS_O_RDONLY);
    if (zfd < 0) return false;
    uint8_t zbuf[16];
    memset(zbuf, 0xFF, sizeof(zbuf));
    int64_t zn = vfs_read(zfd, zbuf, sizeof(zbuf));
    vfs_close(zfd);
    if (zn != 16) return false;
    for (int i = 0; i < 16; ++i) {
        if (zbuf[i] != 0U) return false;
    }

    /* Verify SwanFS + full WAL commit + crash replay + torn-TX discard. */
    return run_swanfs_wal_crash_test();
}

static blkdev_t *g_pending_attach[BLK_MAX_DEVICES];
static uint32_t  g_pending_count = 0U;
static bool      g_hotplug_enabled = false;

static bool is_dev_mounted(blkdev_t *dev) {
    if (!dev) {
        return false;
    }
    for (char d = 'A'; d <= 'Z'; ++d) {
        vfs_mount_t *m = vfs_get_mount(d);
        if (m && m->dev == dev) {
            return true;
        }
    }
    return false;
}

static bool has_child_partitions(blkdev_t *disk) {
    if (!disk) {
        return false;
    }
    uint32_t n = blk_count();
    for (uint32_t i = 0U; i < n; ++i) {
        blkdev_t *d = blk_get_at(i);
        if (d && d->parent == disk) {
            return true;
        }
    }
    return false;
}

static char find_free_drive_letter(void) {
    for (char d = 'D'; d <= 'Z'; ++d) {
        if (d == 'R' || d == 'V') {
            continue;
        }
        if (vfs_get_mount(d) == NULL) {
            return d;
        }
    }
    return '\0';
}

static void log_hotplug_mount(const char *action, const char *dev_name, char drive) {
    serial_write_str("storage: hotplug ");
    serial_write_str(action);
    serial_write_str(" ");
    serial_write_str(dev_name ? dev_name : "?");
    if (drive != '\0') {
        char ds[5] = { drive, ':', '\\', '\0' };
        serial_write_str(" -> ");
        serial_write_str(ds);
    }
    serial_write_str("\n");
}

static bool try_automount_dev(blkdev_t *dev, bool log_it) {
    if (!dev || dev->bus_type == BLK_BUS_RAMDISK ||
        (dev->flags & BLK_FLAG_INTERNAL) != 0U || is_dev_mounted(dev)) {
        return false;
    }
    char letter = find_free_drive_letter();
    if (letter == '\0') {
        return false;
    }
    if (vfs_mount_auto(letter, dev, 0U) == VFS_OK) {
        if (log_it) {
            log_hotplug_mount("attach", dev->name, letter);
        }
        return true;
    }
    return false;
}

static void storage_hotplug_cb(blkdev_t *dev, bool added) {
    if (!dev || dev->bus_type == BLK_BUS_RAMDISK) {
        return;
    }
    if (added) {
        if (!g_hotplug_enabled || (dev->flags & BLK_FLAG_PARTITION) != 0U) {
            return;
        }
        for (uint32_t i = 0U; i < g_pending_count; ++i) {
            if (g_pending_attach[i] == dev) {
                return;
            }
        }
        if (g_pending_count < BLK_MAX_DEVICES) {
            g_pending_attach[g_pending_count++] = dev;
        }
        return;
    }

    /* Detach: remove from pending queue if not yet scanned. */
    for (uint32_t i = 0U; i < g_pending_count; ++i) {
        if (g_pending_attach[i] == dev) {
            for (uint32_t j = i; j + 1U < g_pending_count; ++j) {
                g_pending_attach[j] = g_pending_attach[j + 1U];
            }
            --g_pending_count;
            break;
        }
    }

    /* Invalidate cache before unmounting so we don't try to flush a gone device. */
    bcache_invalidate_dev(dev);
    char mounted_drive = '\0';
    for (char d = 'A'; d <= 'Z'; ++d) {
        vfs_mount_t *m = vfs_get_mount(d);
        if (m && m->dev == dev) {
            mounted_drive = d;
            break;
        }
    }
    (void)vfs_unmount_dev(dev);
    if (g_hotplug_enabled) {
        log_hotplug_mount("detach", dev->name, mounted_drive);
    }
}

void storage_poll(void) {
    if (!g_hotplug_enabled || g_pending_count == 0U) {
        return;
    }

    /* Take local copy in case callbacks mutate the queue. */
    blkdev_t *todo[BLK_MAX_DEVICES];
    uint32_t n = g_pending_count;
    for (uint32_t i = 0U; i < n; ++i) {
        todo[i] = g_pending_attach[i];
    }
    g_pending_count = 0U;

    for (uint32_t i = 0U; i < n; ++i) {
        blkdev_t *disk = todo[i];
        if (!disk || blk_find_by_name(disk->name) != disk) {
            continue;
        }
        int parts = part_scan_disk(disk);
        bool mounted_any = false;
        if (parts > 0) {
            uint32_t total = blk_count();
            blkdev_t *children[BLK_MAX_DEVICES];
            uint32_t nc = 0U;
            for (uint32_t k = 0U; k < total && nc < BLK_MAX_DEVICES; ++k) {
                blkdev_t *c = blk_get_at(k);
                if (c && c->parent == disk) {
                    children[nc++] = c;
                }
            }
            for (uint32_t k = 0U; k < nc; ++k) {
                if (try_automount_dev(children[k], true)) {
                    mounted_any = true;
                }
            }
        } else {
            mounted_any = try_automount_dev(disk, true);
        }
        if (!mounted_any) {
            log_hotplug_mount("attach", disk->name, '\0');
        }
    }
}

bool storage_init(void) {
    g_pending_count = 0U;
    g_hotplug_enabled = false;

    blk_init();
    if (!bcache_init()) {
        serial_write_str("storage: bcache init failed\n");
        return false;
    }
    blk_set_hotplug_cb(storage_hotplug_cb);

    uint32_t ahci_drives = ahci_init();
    uint32_t nvme_drives = nvme_init();
    uint32_t ide_drives  = ata_pio_init();
    uint32_t usb_drives  = usb_msc_register_pending();

    /* Snapshot raw disks before scanning so newly registered partitions don't confuse iteration. */
    uint32_t raw_count = blk_count();
    blkdev_t *raw_disks[BLK_MAX_DEVICES];
    uint32_t nraw = 0U;
    for (uint32_t i = 0U; i < raw_count && nraw < BLK_MAX_DEVICES; ++i) {
        blkdev_t *d = blk_get_at(i);
        if (d && (d->flags & BLK_FLAG_PARTITION) == 0U && d->bus_type != BLK_BUS_RAMDISK) {
            raw_disks[nraw++] = d;
        }
    }
    for (uint32_t i = 0U; i < nraw; ++i) {
        (void)part_scan_disk(raw_disks[i]);
    }

    vfs_init();
    (void)vfs_register_fs(swanfs_get_driver());
    (void)vfs_register_fs(fat_get_driver());
    (void)vfs_register_fs(ramfs_get_driver());
    (void)vfs_register_fs(devfs_get_driver());

    /* Always mount R:\ (RamFS) and V:\ (DevFS). */
    (void)vfs_mount('R', "ramfs", NULL, 0U, NULL);
    (void)vfs_mount('V', "devfs", NULL, 0U, NULL);

    /* Probe all non-RAMDisk block devices for C:\ (SwanFS) and B:\ (ESP FAT with BOOTX64.EFI). */
    uint32_t total_blk = blk_count();
    bool c_mounted = false;
    bool b_mounted = false;

    for (uint32_t i = 0U; i < total_blk; ++i) {
        blkdev_t *d = blk_get_at(i);
        if (!d || d->bus_type == BLK_BUS_RAMDISK || (d->flags & BLK_FLAG_INTERNAL) != 0U) {
            continue;
        }
        /* Prefer partitions over whole disks when mounting SwanFS. */
        if (!c_mounted && swanfs_get_driver()->probe(d)) {
            if (vfs_mount('C', "swanfs", d, 0U, NULL) == VFS_OK) {
                c_mounted = true;
                continue;
            }
        }
    }

    if (!c_mounted) {
        /* Fallback to RamFS so C:\ is always usable (e.g. ISO-only boot). */
        (void)vfs_mount('C', "ramfs", NULL, 0U, NULL);
        c_mounted = true;
    }

    for (uint32_t i = 0U; i < total_blk && !b_mounted; ++i) {
        blkdev_t *d = blk_get_at(i);
        if (!d || d->bus_type == BLK_BUS_RAMDISK || (d->flags & BLK_FLAG_INTERNAL) != 0U) {
            continue;
        }
        if (fat_get_driver()->probe(d)) {
            if (vfs_mount('B', "fat", d, VFS_MNT_READONLY, NULL) == VFS_OK) {
                if (has_efi_boot('B')) {
                    b_mounted = true;
                } else {
                    (void)vfs_unmount('B');
                }
            }
        }
    }

    /* Auto-mount any remaining USB MSC volumes (or partitions) on D:\..Z:\. */
    for (uint32_t i = 0U; i < total_blk; ++i) {
        blkdev_t *d = blk_get_at(i);
        if (!d || d->bus_type == BLK_BUS_RAMDISK || (d->flags & BLK_FLAG_INTERNAL) != 0U) {
            continue;
        }
        bool is_usb = (d->bus_type == BLK_BUS_USB) ||
                      (d->parent && d->parent->bus_type == BLK_BUS_USB);
        if (!is_usb || has_child_partitions(d)) {
            continue;
        }
        (void)try_automount_dev(d, false);
    }

    /* Seed C:\ fallback note if running on volatile RamFS. */
    vfs_mount_t *cm = vfs_get_mount('C');
    if (cm && vfs_str_eq_ci(cm->fs_name, "ramfs")) {
        const char *seed = "SwanOS (RAM fallback)\nNo SwanFS disk attached.\n";
        size_t slen = 0;
        while (seed[slen]) ++slen;
        (void)vfs_write_all("C:\\NOTES.TXT", seed, (uint64_t)slen);
    }

    (void)vfs_set_drive('C');
    g_hotplug_enabled = true;

    /* Log COM1 summary markers strictly between i2c: and gui: desktop ready. */
    serial_write_str("storage: blk=");
    log_u32(total_blk);
    serial_write_str(" ahci=");
    log_u32(ahci_drives);
    serial_write_str(" nvme=");
    log_u32(nvme_drives);
    serial_write_str(" ide=");
    log_u32(ide_drives);
    serial_write_str(" usb=");
    log_u32(usb_drives);
    serial_write_str("\n");

    vfs_mount_t *bm = vfs_get_mount('B');
    serial_write_str("vfs: C=");
    serial_write_str(cm ? cm->fs_name : "none");
    serial_write_str(" B=");
    serial_write_str(bm ? bm->fs_name : "none");
    serial_write_str(" R=ramfs V=devfs\n");

    if (run_storage_self_tests()) {
        serial_write_str("fs: self-test OK\n");
    } else {
        serial_write_str("fs: self-test FAILED\n");
    }
    return true;
}
