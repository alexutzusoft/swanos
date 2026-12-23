#include "drivers/storage/ahci.h"
#include "drivers/storage/block.h"
#include "arch/irq.h"
#include "drivers/pci.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stdbool.h>
#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);
extern int   memcmp(const void *lhs, const void *rhs, size_t count);

#define AHCI_MAX_CTRLS  4
#define AHCI_MAX_PORTS  32
#define AHCI_BAR_ABAR   5

#define AHCI_SIG_ATA    0x00000101U
#define AHCI_SIG_ATAPI  0xEB140101U

/* HBA generic registers (offsets from ABAR) */
#define AHCI_REG_CAP    0x00U
#define AHCI_REG_GHC    0x04U
#define AHCI_REG_IS     0x08U
#define AHCI_REG_PI     0x0CU
#define AHCI_REG_VS     0x10U

#define AHCI_GHC_HR     (1U << 0)
#define AHCI_GHC_IE     (1U << 1)
#define AHCI_GHC_AE     (1U << 31)

/* Port register base = 0x100 + port * 0x80 */
#define AHCI_PORT_CLB   0x00U
#define AHCI_PORT_CLBU  0x04U
#define AHCI_PORT_FB    0x08U
#define AHCI_PORT_FBU   0x0CU
#define AHCI_PORT_IS    0x10U
#define AHCI_PORT_IE    0x14U
#define AHCI_PORT_CMD   0x18U
#define AHCI_PORT_TFD   0x20U
#define AHCI_PORT_SIG   0x24U
#define AHCI_PORT_SSTS  0x28U
#define AHCI_PORT_SCTL  0x2CU
#define AHCI_PORT_SERR  0x30U
#define AHCI_PORT_SACT  0x34U
#define AHCI_PORT_CI    0x38U

#define AHCI_CMD_ST     (1U << 0)
#define AHCI_CMD_FRE    (1U << 4)
#define AHCI_CMD_FR     (1U << 14)
#define AHCI_CMD_CR     (1U << 15)

#define AHCI_IS_TFES    (1U << 30)
#define AHCI_TFD_ERR    (1U << 0)
#define AHCI_TFD_DRQ    (1U << 3)
#define AHCI_TFD_BSY    (1U << 7)

/* ATA commands */
#define ATA_CMD_READ_DMA_EXT  0x25U
#define ATA_CMD_WRITE_DMA_EXT 0x35U
#define ATA_CMD_FLUSH_EXT     0xEAU
#define ATA_CMD_IDENTIFY      0xECU

#define FIS_TYPE_REG_H2D 0x27U

#define AHCI_BOUNCE_PAGES 8U /* 8 * 4 KiB = 32 KiB per DMA transfer */

typedef struct __attribute__((packed)) {
    uint8_t  fis_type;
    uint8_t  pmport_c; /* bit 7 = C (command) */
    uint8_t  command;
    uint8_t  featurel;
    uint8_t  lba0;
    uint8_t  lba1;
    uint8_t  lba2;
    uint8_t  device;
    uint8_t  lba3;
    uint8_t  lba4;
    uint8_t  lba5;
    uint8_t  featureh;
    uint8_t  countl;
    uint8_t  counth;
    uint8_t  icc;
    uint8_t  control;
    uint8_t  rsv[4];
} fis_reg_h2d_t;

typedef struct __attribute__((packed)) {
    uint16_t flags; /* bits 0..4 CFL in DWORDs, bit 6 Write */
    uint16_t prdtl;
    uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv[4];
} ahci_cmd_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t dba;
    uint32_t dbau;
    uint32_t rsv;
    uint32_t dbc; /* bits 0..21 = byte_count - 1, bit 31 = I */
} ahci_prdt_entry_t;

typedef struct __attribute__((packed)) {
    uint8_t           cfis[64];
    uint8_t           acmd[16];
    uint8_t           rsv[48];
    ahci_prdt_entry_t prdt[AHCI_BOUNCE_PAGES];
} ahci_cmd_table_t;

typedef struct {
    volatile uint8_t *abar;
    uint32_t          port_idx;
    uint64_t          clb_phys;
    uint64_t          fb_phys;
    uint64_t          ct_phys;
    uint64_t          bounce_phys[AHCI_BOUNCE_PAGES];
    bool              lba48;
} ahci_drive_t;

typedef struct {
    uint64_t sectors;
    uint16_t serial[10];
    uint16_t model[20];
} ahci_id_rec_t;

static uint32_t      g_ctrl_count = 0U;
static uint32_t      g_drive_count = 0U;
static ahci_id_rec_t g_ahci_ids[AHCI_MAX_PORTS];
static uint32_t      g_ahci_id_count = 0U;

static inline uint32_t mmio_read32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void mmio_write32(volatile uint8_t *base, uint32_t off, uint32_t val) {
    *(volatile uint32_t *)(base + off) = val;
}

static inline volatile uint8_t *port_base(volatile uint8_t *abar, uint32_t port) {
    return abar + 0x100U + port * 0x80U;
}

static bool map_mmio_region(uint64_t phys, uint64_t size) {
    uint64_t start = phys & ~(SWANOS_PAGE_SIZE - 1ULL);
    uint64_t end = (phys + size + SWANOS_PAGE_SIZE - 1ULL) & ~(SWANOS_PAGE_SIZE - 1ULL);
    uint64_t flags = VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_PWT | VMM_PTE_PCD;
    for (uint64_t a = start; a < end; a += SWANOS_PAGE_SIZE) {
        if (!vmm_map_page(a, a, flags)) {
            return false;
        }
    }
    return true;
}

static void delay_ms(uint32_t ms) {
    if (pit_get_hz() != 0U) {
        uint64_t target = pit_get_uptime_ms() + (uint64_t)ms;
        for (uint32_t spin = 0; spin < 5000000U; ++spin) {
            if (pit_get_uptime_ms() >= target) {
                return;
            }
            __asm__ volatile("pause");
        }
    } else {
        for (volatile uint32_t i = 0; i < ms * 20000U; ++i) {
            __asm__ volatile("pause");
        }
    }
}

static void port_stop(volatile uint8_t *p) {
    uint32_t cmd = mmio_read32(p, AHCI_PORT_CMD);
    cmd &= ~AHCI_CMD_ST;
    mmio_write32(p, AHCI_PORT_CMD, cmd);
    for (uint32_t i = 0; i < 1000000U; ++i) {
        if ((mmio_read32(p, AHCI_PORT_CMD) & AHCI_CMD_CR) == 0U) {
            break;
        }
        __asm__ volatile("pause");
    }
    cmd = mmio_read32(p, AHCI_PORT_CMD);
    cmd &= ~AHCI_CMD_FRE;
    mmio_write32(p, AHCI_PORT_CMD, cmd);
    for (uint32_t i = 0; i < 1000000U; ++i) {
        if ((mmio_read32(p, AHCI_PORT_CMD) & AHCI_CMD_FR) == 0U) {
            break;
        }
        __asm__ volatile("pause");
    }
}

static void port_start(volatile uint8_t *p) {
    for (uint32_t i = 0; i < 1000000U; ++i) {
        if ((mmio_read32(p, AHCI_PORT_CMD) & AHCI_CMD_CR) == 0U) {
            break;
        }
        __asm__ volatile("pause");
    }
    uint32_t cmd = mmio_read32(p, AHCI_PORT_CMD);
    cmd |= AHCI_CMD_FRE;
    mmio_write32(p, AHCI_PORT_CMD, cmd);
    cmd |= AHCI_CMD_ST;
    mmio_write32(p, AHCI_PORT_CMD, cmd);
}

static bool port_wait_ready(volatile uint8_t *p) {
    for (uint32_t i = 0; i < 2000000U; ++i) {
        uint32_t tfd = mmio_read32(p, AHCI_PORT_TFD);
        if ((tfd & (AHCI_TFD_BSY | AHCI_TFD_DRQ)) == 0U) {
            return true;
        }
        __asm__ volatile("pause");
    }
    return false;
}

static int ahci_issue_cmd(ahci_drive_t *drv, uint8_t ata_cmd, uint64_t lba,
                          uint32_t sector_count, uint32_t prdt_count,
                          const uint32_t *prdt_bytes, bool is_write) {
    volatile uint8_t *p = port_base(drv->abar, drv->port_idx);

    if (!port_wait_ready(p)) {
        return -1;
    }

    /* Clear pending interrupt and error bits. */
    mmio_write32(p, AHCI_PORT_IS, 0xFFFFFFFFU);
    mmio_write32(p, AHCI_PORT_SERR, 0xFFFFFFFFU);

    ahci_cmd_hdr_t *cl = (ahci_cmd_hdr_t *)(uintptr_t)drv->clb_phys;
    ahci_cmd_table_t *ct = (ahci_cmd_table_t *)(uintptr_t)drv->ct_phys;
    memset(cl, 0, sizeof(ahci_cmd_hdr_t));
    memset(ct, 0, sizeof(ahci_cmd_table_t));

    cl->flags = (uint16_t)(sizeof(fis_reg_h2d_t) / 4U); /* CFL = 5 */
    if (is_write) {
        cl->flags |= (uint16_t)(1U << 6); /* W */
    }
    cl->prdtl = (uint16_t)prdt_count;
    cl->ctba = (uint32_t)(drv->ct_phys & 0xFFFFFFFFULL);
    cl->ctbau = (uint32_t)(drv->ct_phys >> 32);

    for (uint32_t i = 0; i < prdt_count; ++i) {
        uint64_t buf_phys = drv->bounce_phys[i];
        ct->prdt[i].dba = (uint32_t)(buf_phys & 0xFFFFFFFFULL);
        ct->prdt[i].dbau = (uint32_t)(buf_phys >> 32);
        ct->prdt[i].dbc = (prdt_bytes[i] - 1U) & 0x3FFFFFU;
    }

    fis_reg_h2d_t *fis = (fis_reg_h2d_t *)ct->cfis;
    fis->fis_type = FIS_TYPE_REG_H2D;
    fis->pmport_c = 0x80U; /* Command FIS */
    fis->command = ata_cmd;
    fis->device = (ata_cmd == ATA_CMD_IDENTIFY) ? 0U : (1U << 6); /* LBA mode */
    fis->lba0 = (uint8_t)(lba & 0xFFU);
    fis->lba1 = (uint8_t)((lba >> 8) & 0xFFU);
    fis->lba2 = (uint8_t)((lba >> 16) & 0xFFU);
    fis->lba3 = (uint8_t)((lba >> 24) & 0xFFU);
    fis->lba4 = (uint8_t)((lba >> 32) & 0xFFU);
    fis->lba5 = (uint8_t)((lba >> 40) & 0xFFU);
    fis->countl = (uint8_t)(sector_count & 0xFFU);
    fis->counth = (uint8_t)((sector_count >> 8) & 0xFFU);

    __asm__ volatile("mfence" ::: "memory");
    mmio_write32(p, AHCI_PORT_CI, 1U);

    bool use_pit = (pit_get_hz() != 0U);
    uint64_t deadline = use_pit ? (pit_get_uptime_ms() + 5000ULL) : 0ULL;
    for (uint32_t spin = 0; spin < 20000000U; ++spin) {
        uint32_t ci = mmio_read32(p, AHCI_PORT_CI);
        uint32_t is = mmio_read32(p, AHCI_PORT_IS);
        if ((is & AHCI_IS_TFES) != 0U) {
            mmio_write32(p, AHCI_PORT_IS, is);
            return -1;
        }
        if ((ci & 1U) == 0U) {
            uint32_t tfd = mmio_read32(p, AHCI_PORT_TFD);
            if ((tfd & AHCI_TFD_ERR) != 0U) {
                return -1;
            }
            return 0;
        }
        if (use_pit && (spin & 0xFFU) == 0U && pit_get_uptime_ms() >= deadline) {
            return -1;
        }
        __asm__ volatile("pause");
    }
    return -1;
}

static int ahci_rw(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf, bool is_write) {
    ahci_drive_t *drv = (ahci_drive_t *)dev->priv;
    if (!drv) {
        return -1;
    }
    uint8_t *ptr = (uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur_lba = lba;
    const uint32_t max_secs_per_cmd = AHCI_BOUNCE_PAGES * 8U; /* 32 KiB = 64 sectors */

    while (rem > 0U) {
        uint32_t chunk = (rem > max_secs_per_cmd) ? max_secs_per_cmd : rem;
        uint32_t bytes_left = chunk * 512U;
        uint32_t prdt_count = 0U;
        uint32_t prdt_bytes[AHCI_BOUNCE_PAGES];

        while (bytes_left > 0U) {
            uint32_t take = (bytes_left > 4096U) ? 4096U : bytes_left;
            if (is_write) {
                memcpy((void *)(uintptr_t)drv->bounce_phys[prdt_count], ptr, take);
                ptr += take;
            }
            prdt_bytes[prdt_count] = take;
            ++prdt_count;
            bytes_left -= take;
        }

        uint8_t cmd = is_write ? ATA_CMD_WRITE_DMA_EXT : ATA_CMD_READ_DMA_EXT;
        if (ahci_issue_cmd(drv, cmd, cur_lba, chunk, prdt_count, prdt_bytes, is_write) != 0) {
            return -1;
        }

        if (!is_write) {
            for (uint32_t i = 0; i < prdt_count; ++i) {
                memcpy(ptr, (const void *)(uintptr_t)drv->bounce_phys[i], prdt_bytes[i]);
                ptr += prdt_bytes[i];
            }
        }

        cur_lba += chunk;
        rem -= chunk;
    }
    return 0;
}

static int ahci_read_op(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf) {
    return ahci_rw(dev, lba, count, buf, false);
}

static int ahci_write_op(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    return ahci_rw(dev, lba, count, (void *)buf, true);
}

static int ahci_flush_op(blkdev_t *dev) {
    ahci_drive_t *drv = (ahci_drive_t *)dev->priv;
    if (!drv) {
        return -1;
    }
    return ahci_issue_cmd(drv, ATA_CMD_FLUSH_EXT, 0ULL, 0U, 0U, NULL, false);
}

static const blkdev_ops_t g_ahci_ops = {
    .read    = ahci_read_op,
    .write   = ahci_write_op,
    .flush   = ahci_flush_op,
    .destroy = NULL,
};

static bool ahci_init_port(volatile uint8_t *abar, uint32_t port_idx) {
    volatile uint8_t *p = port_base(abar, port_idx);
    uint32_t ssts = mmio_read32(p, AHCI_PORT_SSTS);
    uint8_t det = (uint8_t)(ssts & 0x0FU);
    uint8_t ipm = (uint8_t)((ssts >> 8) & 0x0FU);
    if (det != 3U || ipm != 1U) {
        return false;
    }
    uint32_t sig = mmio_read32(p, AHCI_PORT_SIG);
    if (sig != AHCI_SIG_ATA) {
        return false;
    }

    port_stop(p);

    ahci_drive_t *drv = (ahci_drive_t *)kcalloc(1, sizeof(ahci_drive_t));
    if (!drv) {
        return false;
    }
    drv->abar = abar;
    drv->port_idx = port_idx;
    drv->clb_phys = pmm_alloc_page_below(0x100000000ULL);
    drv->fb_phys = pmm_alloc_page_below(0x100000000ULL);
    drv->ct_phys = pmm_alloc_page_below(0x100000000ULL);
    if (!drv->clb_phys || !drv->fb_phys || !drv->ct_phys) {
        goto fail;
    }
    for (uint32_t i = 0; i < AHCI_BOUNCE_PAGES; ++i) {
        drv->bounce_phys[i] = pmm_alloc_page_below(0x100000000ULL);
        if (!drv->bounce_phys[i]) {
            goto fail;
        }
        memset((void *)(uintptr_t)drv->bounce_phys[i], 0, 4096);
    }

    memset((void *)(uintptr_t)drv->clb_phys, 0, 4096);
    memset((void *)(uintptr_t)drv->fb_phys, 0, 4096);
    memset((void *)(uintptr_t)drv->ct_phys, 0, 4096);

    mmio_write32(p, AHCI_PORT_CLB, (uint32_t)(drv->clb_phys & 0xFFFFFFFFULL));
    mmio_write32(p, AHCI_PORT_CLBU, (uint32_t)(drv->clb_phys >> 32));
    mmio_write32(p, AHCI_PORT_FB, (uint32_t)(drv->fb_phys & 0xFFFFFFFFULL));
    mmio_write32(p, AHCI_PORT_FBU, (uint32_t)(drv->fb_phys >> 32));
    mmio_write32(p, AHCI_PORT_SERR, 0xFFFFFFFFU);
    mmio_write32(p, AHCI_PORT_IS, 0xFFFFFFFFU);
    mmio_write32(p, AHCI_PORT_IE, 0U); /* Polling mode */

    port_start(p);

    uint32_t id_bytes = 512U;
    if (ahci_issue_cmd(drv, ATA_CMD_IDENTIFY, 0ULL, 0U, 1U, &id_bytes, false) != 0) {
        port_stop(p);
        goto fail;
    }

    const uint16_t *id = (const uint16_t *)(uintptr_t)drv->bounce_phys[0];
    uint64_t sectors = 0ULL;
    if ((id[83] & (1U << 10)) != 0U) {
        drv->lba48 = true;
        sectors = (uint64_t)id[100] |
                  ((uint64_t)id[101] << 16) |
                  ((uint64_t)id[102] << 32) |
                  ((uint64_t)id[103] << 48);
    } else {
        drv->lba48 = false;
        sectors = (uint64_t)id[60] | ((uint64_t)id[61] << 16);
    }
    if (sectors == 0ULL) {
        port_stop(p);
        goto fail;
    }

    blkdev_t *dev = (blkdev_t *)kcalloc(1, sizeof(blkdev_t));
    if (!dev) {
        port_stop(p);
        goto fail;
    }
    blk_next_disk_name(dev->name, sizeof(dev->name));
    dev->bus_type = BLK_BUS_AHCI;
    dev->sector_size = 512U;
    dev->sector_count = sectors;
    dev->flags = 0U;
    dev->ops = &g_ahci_ops;
    dev->priv = drv;

    if (blk_register(dev) != 0) {
        kfree(dev);
        port_stop(p);
        goto fail;
    }
    if (g_ahci_id_count < AHCI_MAX_PORTS) {
        ahci_id_rec_t *rec = &g_ahci_ids[g_ahci_id_count++];
        rec->sectors = sectors;
        memcpy(rec->serial, &id[10], sizeof(rec->serial));
        memcpy(rec->model, &id[27], sizeof(rec->model));
    }
    ++g_drive_count;
    return true;

fail:
    if (drv->clb_phys) pmm_free_page(drv->clb_phys);
    if (drv->fb_phys) pmm_free_page(drv->fb_phys);
    if (drv->ct_phys) pmm_free_page(drv->ct_phys);
    for (uint32_t i = 0; i < AHCI_BOUNCE_PAGES; ++i) {
        if (drv->bounce_phys[i]) pmm_free_page(drv->bounce_phys[i]);
    }
    kfree(drv);
    return false;
}

uint32_t ahci_init(void) {
    g_ctrl_count = 0U;
    g_drive_count = 0U;
    g_ahci_id_count = 0U;

    pci_device_t devs[AHCI_MAX_CTRLS];
    int found = pci_find_class_progif(0x01U, 0x06U, 0x01U, devs, AHCI_MAX_CTRLS);
    if (found <= 0) {
        return 0U;
    }

    for (int i = 0; i < found; ++i) {
        pci_ensure_d0(&devs[i]);
        pci_enable_bus_master_mmio(&devs[i]);

        uint64_t abar_phys = 0ULL;
        uint64_t abar_size = 0ULL;
        int is_io = 0;
        if (!pci_read_bar(&devs[i], AHCI_BAR_ABAR, &abar_phys, &abar_size, &is_io) ||
            is_io || abar_phys == 0ULL) {
            continue;
        }
        if (abar_size < 0x1100ULL) {
            abar_size = 0x1100ULL;
        }
        if (!map_mmio_region(abar_phys, abar_size)) {
            continue;
        }

        volatile uint8_t *abar = (volatile uint8_t *)(uintptr_t)abar_phys;

        /* Switch HBA to AHCI mode before touching ports. */
        uint32_t ghc = mmio_read32(abar, AHCI_REG_GHC);
        if ((ghc & AHCI_GHC_AE) == 0U) {
            mmio_write32(abar, AHCI_REG_GHC, ghc | AHCI_GHC_AE);
            delay_ms(5);
        }
        /* Keep controller interrupts masked (polling driver). */
        ghc = mmio_read32(abar, AHCI_REG_GHC);
        mmio_write32(abar, AHCI_REG_GHC, (ghc | AHCI_GHC_AE) & ~AHCI_GHC_IE);

        ++g_ctrl_count;
        uint32_t pi = mmio_read32(abar, AHCI_REG_PI);
        for (uint32_t p = 0; p < AHCI_MAX_PORTS; ++p) {
            if ((pi & (1U << p)) != 0U) {
                (void)ahci_init_port(abar, p);
            }
        }
    }
    return g_drive_count;
}

uint32_t ahci_get_controller_count(void) {
    return g_ctrl_count;
}

uint32_t ahci_get_drive_count(void) {
    return g_drive_count;
}

bool ahci_matches_drive_id(uint64_t sectors, const uint16_t *id_words) {
    if (!id_words) {
        return false;
    }
    for (uint32_t i = 0; i < g_ahci_id_count; ++i) {
        if (g_ahci_ids[i].sectors == sectors &&
            memcmp(g_ahci_ids[i].serial, &id_words[10], sizeof(g_ahci_ids[i].serial)) == 0 &&
            memcmp(g_ahci_ids[i].model, &id_words[27], sizeof(g_ahci_ids[i].model)) == 0) {
            return true;
        }
    }
    return false;
}
