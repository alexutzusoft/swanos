#include "drivers/storage/ata_pio.h"
#include "drivers/storage/ahci.h"
#include "drivers/storage/block.h"
#include "arch/irq.h"
#include "drivers/pci.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stdbool.h>
#include <stddef.h>

extern void *memset(void *dst, int value, size_t count);

#define ATA_MAX_CHANNELS   8
#define ATA_PRI_CMD        0x1F0U
#define ATA_PRI_CTRL       0x3F6U
#define ATA_SEC_CMD        0x170U
#define ATA_SEC_CTRL       0x376U

/* Register offsets from cmd_base */
#define ATA_REG_DATA       0U
#define ATA_REG_ERROR      1U
#define ATA_REG_SECCOUNT   2U
#define ATA_REG_LBA0       3U
#define ATA_REG_LBA1       4U
#define ATA_REG_LBA2       5U
#define ATA_REG_HDDEVSEL   6U
#define ATA_REG_STATUS     7U
#define ATA_REG_COMMAND    7U

/* Status bits */
#define ATA_SR_ERR         0x01U
#define ATA_SR_DRQ         0x08U
#define ATA_SR_DF          0x20U
#define ATA_SR_DRDY        0x40U
#define ATA_SR_BSY         0x80U

/* Commands */
#define ATA_CMD_READ_PIO       0x20U
#define ATA_CMD_READ_PIO_EXT   0x24U
#define ATA_CMD_WRITE_PIO      0x30U
#define ATA_CMD_WRITE_PIO_EXT  0x34U
#define ATA_CMD_CACHE_FLUSH    0xE7U
#define ATA_CMD_CACHE_FLUSH_EX 0xEAU
#define ATA_CMD_IDENTIFY       0xECU

typedef struct {
    uint16_t cmd_base;
    uint16_t ctrl_base;
} ata_channel_t;

typedef struct {
    uint16_t cmd_base;
    uint16_t ctrl_base;
    uint8_t  slave; /* 0 = master, 1 = slave */
    bool     lba48;
} ata_drive_t;

static uint32_t g_drive_count = 0U;

static void ata_io_wait(uint16_t ctrl_base) {
    (void)io_inb(ctrl_base);
    (void)io_inb(ctrl_base);
    (void)io_inb(ctrl_base);
    (void)io_inb(ctrl_base);
}

static void ata_select_drive(uint16_t cmd_base, uint16_t ctrl_base, uint8_t slave,
                             uint8_t lba_hi4, bool lba_mode) {
    uint8_t val = (uint8_t)((lba_mode ? 0xE0U : 0xA0U) | (slave ? 0x10U : 0x00U) | (lba_hi4 & 0x0FU));
    io_outb((uint16_t)(cmd_base + ATA_REG_HDDEVSEL), val);
    ata_io_wait(ctrl_base);
}

static int ata_wait_not_bsy(uint16_t ctrl_base, uint32_t timeout_ms) {
    bool use_pit = (pit_get_hz() != 0U);
    uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)timeout_ms) : 0ULL;
    for (uint32_t spin = 0; spin < 2000000U; ++spin) {
        uint8_t st = io_inb(ctrl_base);
        if (st == 0xFFU) {
            return -1;
        }
        if ((st & ATA_SR_BSY) == 0U) {
            return 0;
        }
        if (use_pit && (spin & 0xFFU) == 0U && pit_get_uptime_ms() >= deadline) {
            return -1;
        }
        __asm__ volatile("pause");
    }
    return -1;
}

static int ata_wait_drq(uint16_t cmd_base, uint16_t ctrl_base, uint32_t timeout_ms) {
    bool use_pit = (pit_get_hz() != 0U);
    uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)timeout_ms) : 0ULL;
    for (uint32_t spin = 0; spin < 2000000U; ++spin) {
        uint8_t st = io_inb(ctrl_base);
        if (st == 0xFFU) {
            return -1;
        }
        if ((st & ATA_SR_BSY) == 0U) {
            if ((st & (ATA_SR_ERR | ATA_SR_DF)) != 0U) {
                (void)io_inb((uint16_t)(cmd_base + ATA_REG_STATUS));
                return -1;
            }
            if ((st & ATA_SR_DRQ) != 0U) {
                return 0;
            }
        }
        if (use_pit && (spin & 0xFFU) == 0U && pit_get_uptime_ms() >= deadline) {
            return -1;
        }
        __asm__ volatile("pause");
    }
    return -1;
}

static int ata_rw(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf, bool is_write) {
    ata_drive_t *drv = (ata_drive_t *)dev->priv;
    if (!drv) {
        return -1;
    }

    uint16_t cmd = drv->cmd_base;
    uint16_t ctrl = drv->ctrl_base;
    uint8_t *ptr = (uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur_lba = lba;

    while (rem > 0U) {
        uint32_t chunk = (rem > 255U) ? 255U : rem;
        bool use_lba48 = drv->lba48 && (cur_lba + chunk > 0x0FFFFFFFULL || chunk == 255U);

        if (ata_wait_not_bsy(ctrl, 3000U) != 0) {
            return -1;
        }

        if (use_lba48) {
            io_outb((uint16_t)(cmd + ATA_REG_HDDEVSEL),
                    (uint8_t)(0x40U | (drv->slave ? 0x10U : 0x00U)));
            ata_io_wait(ctrl);

            io_outb((uint16_t)(cmd + ATA_REG_SECCOUNT), (uint8_t)((chunk >> 8) & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA0), (uint8_t)((cur_lba >> 24) & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA1), (uint8_t)((cur_lba >> 32) & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA2), (uint8_t)((cur_lba >> 40) & 0xFFU));

            io_outb((uint16_t)(cmd + ATA_REG_SECCOUNT), (uint8_t)(chunk & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA0), (uint8_t)(cur_lba & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA1), (uint8_t)((cur_lba >> 8) & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA2), (uint8_t)((cur_lba >> 16) & 0xFFU));

            io_outb((uint16_t)(cmd + ATA_REG_COMMAND),
                    is_write ? ATA_CMD_WRITE_PIO_EXT : ATA_CMD_READ_PIO_EXT);
        } else {
            if (cur_lba > 0x0FFFFFFFULL) {
                return -1;
            }
            ata_select_drive(cmd, ctrl, drv->slave, (uint8_t)((cur_lba >> 24) & 0x0FU), true);
            io_outb((uint16_t)(cmd + ATA_REG_SECCOUNT), (uint8_t)(chunk & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA0), (uint8_t)(cur_lba & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA1), (uint8_t)((cur_lba >> 8) & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_LBA2), (uint8_t)((cur_lba >> 16) & 0xFFU));
            io_outb((uint16_t)(cmd + ATA_REG_COMMAND),
                    is_write ? ATA_CMD_WRITE_PIO : ATA_CMD_READ_PIO);
        }

        for (uint32_t s = 0; s < chunk; ++s) {
            if (ata_wait_drq(cmd, ctrl, 3000U) != 0) {
                return -1;
            }
            uint16_t data_port = (uint16_t)(cmd + ATA_REG_DATA);
            if (is_write) {
                for (int w = 0; w < 256; ++w) {
                    uint16_t word = (uint16_t)ptr[w * 2] | ((uint16_t)ptr[w * 2 + 1] << 8);
                    io_outw(data_port, word);
                }
            } else {
                for (int w = 0; w < 256; ++w) {
                    uint16_t word = io_inw(data_port);
                    ptr[w * 2] = (uint8_t)(word & 0xFFU);
                    ptr[w * 2 + 1] = (uint8_t)(word >> 8);
                }
            }
            ptr += 512U;
        }

        if (is_write) {
            if (ata_wait_not_bsy(ctrl, 3000U) != 0) {
                return -1;
            }
            uint8_t st = io_inb((uint16_t)(cmd + ATA_REG_STATUS));
            if ((st & (ATA_SR_ERR | ATA_SR_DF)) != 0U) {
                return -1;
            }
        } else {
            (void)io_inb((uint16_t)(cmd + ATA_REG_STATUS));
        }

        cur_lba += chunk;
        rem -= chunk;
    }
    return 0;
}

static int ata_read_op(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf) {
    return ata_rw(dev, lba, count, buf, false);
}

static int ata_write_op(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    return ata_rw(dev, lba, count, (void *)buf, true);
}

static int ata_flush_op(blkdev_t *dev) {
    ata_drive_t *drv = (ata_drive_t *)dev->priv;
    if (!drv) {
        return -1;
    }
    if (ata_wait_not_bsy(drv->ctrl_base, 3000U) != 0) {
        return -1;
    }
    ata_select_drive(drv->cmd_base, drv->ctrl_base, drv->slave, 0U, true);
    io_outb((uint16_t)(drv->cmd_base + ATA_REG_COMMAND),
            drv->lba48 ? ATA_CMD_CACHE_FLUSH_EX : ATA_CMD_CACHE_FLUSH);
    if (ata_wait_not_bsy(drv->ctrl_base, 5000U) != 0) {
        return -1;
    }
    uint8_t st = io_inb((uint16_t)(drv->cmd_base + ATA_REG_STATUS));
    return ((st & (ATA_SR_ERR | ATA_SR_DF)) != 0U) ? -1 : 0;
}

static const blkdev_ops_t g_ata_ops = {
    .read    = ata_read_op,
    .write   = ata_write_op,
    .flush   = ata_flush_op,
    .destroy = NULL,
};

static bool ata_probe_drive(uint16_t cmd_base, uint16_t ctrl_base, uint8_t slave) {
    /* Quick floating-bus check before touching channel registers. */
    uint8_t pre = io_inb((uint16_t)(cmd_base + ATA_REG_STATUS));
    if (pre == 0xFFU) {
        return false;
    }

    /* Disable IRQs (nIEN = 1) for polling mode. */
    io_outb(ctrl_base, 0x02U);

    ata_select_drive(cmd_base, ctrl_base, slave, 0U, false);
    uint8_t sel_st = io_inb(ctrl_base);
    if (sel_st == 0xFFU) {
        return false;
    }

    io_outb((uint16_t)(cmd_base + ATA_REG_SECCOUNT), 0U);
    io_outb((uint16_t)(cmd_base + ATA_REG_LBA0), 0U);
    io_outb((uint16_t)(cmd_base + ATA_REG_LBA1), 0U);
    io_outb((uint16_t)(cmd_base + ATA_REG_LBA2), 0U);
    io_outb((uint16_t)(cmd_base + ATA_REG_COMMAND), ATA_CMD_IDENTIFY);

    uint8_t st = io_inb((uint16_t)(cmd_base + ATA_REG_STATUS));
    if (st == 0U || st == 0xFFU) {
        return false;
    }

    if (ata_wait_not_bsy(ctrl_base, 1000U) != 0) {
        return false;
    }

    /* Reject ATAPI (0x14/0xEB), SATA (0x3C/0xC3), and any non-ATA device. */
    uint8_t lba1 = io_inb((uint16_t)(cmd_base + ATA_REG_LBA1));
    uint8_t lba2 = io_inb((uint16_t)(cmd_base + ATA_REG_LBA2));
    if (lba1 != 0U || lba2 != 0U) {
        return false;
    }

    if (ata_wait_drq(cmd_base, ctrl_base, 1000U) != 0) {
        return false;
    }

    uint16_t id[256];
    uint16_t data_port = (uint16_t)(cmd_base + ATA_REG_DATA);
    for (int i = 0; i < 256; ++i) {
        id[i] = io_inw(data_port);
    }

    bool lba48 = (id[83] & (1U << 10)) != 0U;
    uint64_t sectors = 0ULL;
    if (lba48) {
        sectors = (uint64_t)id[100] |
                  ((uint64_t)id[101] << 16) |
                  ((uint64_t)id[102] << 32) |
                  ((uint64_t)id[103] << 48);
    } else {
        sectors = (uint64_t)id[60] | ((uint64_t)id[61] << 16);
    }
    if (sectors == 0ULL) {
        return false;
    }

    /* Duplicate-drive guard: do not re-register a drive already owned by AHCI. */
    if (ahci_matches_drive_id(sectors, id)) {
        return false;
    }

    ata_drive_t *drv = (ata_drive_t *)kcalloc(1, sizeof(ata_drive_t));
    if (!drv) {
        return false;
    }
    drv->cmd_base = cmd_base;
    drv->ctrl_base = ctrl_base;
    drv->slave = slave;
    drv->lba48 = lba48;

    blkdev_t *dev = (blkdev_t *)kcalloc(1, sizeof(blkdev_t));
    if (!dev) {
        kfree(drv);
        return false;
    }
    blk_next_disk_name(dev->name, sizeof(dev->name));
    dev->bus_type = BLK_BUS_IDE;
    dev->sector_size = 512U;
    dev->sector_count = sectors;
    dev->flags = 0U;
    dev->ops = &g_ata_ops;
    dev->priv = drv;

    if (blk_register(dev) != 0) {
        kfree(dev);
        kfree(drv);
        return false;
    }
    ++g_drive_count;
    return true;
}

static void add_channel(ata_channel_t *list, uint32_t *count,
                        uint16_t cmd_base, uint16_t ctrl_base) {
    if (cmd_base == 0U || ctrl_base == 0U || *count >= ATA_MAX_CHANNELS) {
        return;
    }
    for (uint32_t i = 0; i < *count; ++i) {
        if (list[i].cmd_base == cmd_base && list[i].ctrl_base == ctrl_base) {
            return;
        }
    }
    list[*count].cmd_base = cmd_base;
    list[*count].ctrl_base = ctrl_base;
    ++(*count);
}

static int find_pci_ide_controllers(pci_device_t *out, int max_out) {
    int count = 0;
    for (uint32_t bus = 0; bus < 256U; ++bus) {
        for (uint32_t slot = 0; slot < 32U; ++slot) {
            uint16_t v0 = pci_read16((uint8_t)bus, (uint8_t)slot, 0, 0x00U);
            if (v0 == 0xFFFFU) {
                continue;
            }
            uint8_t hdr = pci_read8((uint8_t)bus, (uint8_t)slot, 0, 0x0EU);
            uint32_t max_funcs = (hdr & 0x80U) ? 8U : 1U;
            for (uint32_t func = 0; func < max_funcs; ++func) {
                uint16_t v = (func == 0)
                    ? v0
                    : pci_read16((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0x00U);
                if (v == 0xFFFFU) {
                    continue;
                }
                uint8_t cc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0x0BU);
                uint8_t sc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0x0AU);
                if (cc == 0x01U && sc == 0x01U && count < max_out) {
                    pci_device_t *d = &out[count++];
                    d->bus = (uint8_t)bus;
                    d->slot = (uint8_t)slot;
                    d->func = (uint8_t)func;
                    d->vendor_id = v;
                    d->device_id = pci_read16((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0x02U);
                    d->prog_if = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, 0x09U);
                    d->subclass = sc;
                    d->class_code = cc;
                    for (uint8_t b = 0; b < 6U; ++b) {
                        d->bar[b] = pci_read32((uint8_t)bus, (uint8_t)slot, (uint8_t)func,
                                               (uint8_t)(0x10U + b * 4U));
                    }
                }
            }
        }
    }
    return count;
}

uint32_t ata_pio_init(void) {
    g_drive_count = 0U;

    ata_channel_t channels[ATA_MAX_CHANNELS];
    uint32_t ch_count = 0U;
    memset(channels, 0, sizeof(channels));

    pci_device_t ide_devs[4];
    int n_ide = find_pci_ide_controllers(ide_devs, 4);
    for (int i = 0; i < n_ide; ++i) {
        pci_ensure_d0(&ide_devs[i]);
        pci_enable_bus_master_io(&ide_devs[i]);

        uint8_t pif = ide_devs[i].prog_if;
        uint16_t pri_cmd = ATA_PRI_CMD;
        uint16_t pri_ctrl = ATA_PRI_CTRL;
        if ((pif & 0x01U) != 0U) {
            uint32_t b0 = ide_devs[i].bar[0] & ~0x03U;
            uint32_t b1 = ide_devs[i].bar[1] & ~0x03U;
            if (b0 != 0U && b1 != 0U) {
                pri_cmd = (uint16_t)b0;
                pri_ctrl = (uint16_t)(b1 + 2U);
            }
        }
        uint16_t sec_cmd = ATA_SEC_CMD;
        uint16_t sec_ctrl = ATA_SEC_CTRL;
        if ((pif & 0x04U) != 0U) {
            uint32_t b2 = ide_devs[i].bar[2] & ~0x03U;
            uint32_t b3 = ide_devs[i].bar[3] & ~0x03U;
            if (b2 != 0U && b3 != 0U) {
                sec_cmd = (uint16_t)b2;
                sec_ctrl = (uint16_t)(b3 + 2U);
            }
        }
        add_channel(channels, &ch_count, pri_cmd, pri_ctrl);
        add_channel(channels, &ch_count, sec_cmd, sec_ctrl);
    }

    /* Always include standard legacy channels as fallback when not already listed
     * (floating-bus + AHCI identity guard prevent bogus or duplicate registrations). */
    add_channel(channels, &ch_count, ATA_PRI_CMD, ATA_PRI_CTRL);
    add_channel(channels, &ch_count, ATA_SEC_CMD, ATA_SEC_CTRL);

    for (uint32_t i = 0; i < ch_count; ++i) {
        if (io_inb((uint16_t)(channels[i].cmd_base + ATA_REG_STATUS)) == 0xFFU) {
            continue;
        }
        (void)ata_probe_drive(channels[i].cmd_base, channels[i].ctrl_base, 0U);
        (void)ata_probe_drive(channels[i].cmd_base, channels[i].ctrl_base, 1U);
    }
    return g_drive_count;
}

uint32_t ata_pio_get_drive_count(void) {
    return g_drive_count;
}
