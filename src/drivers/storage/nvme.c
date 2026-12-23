#include "drivers/storage/nvme.h"
#include "drivers/storage/block.h"
#include "arch/irq.h"
#include "drivers/pci.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stdbool.h>
#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);

#define NVME_MAX_CTRLS        4
#define NVME_MAX_NS_PER_CTRL  16

/* PCI class/subclass/prog-if */
#define PCI_CLASS_STORAGE     0x01U
#define PCI_SUBCLASS_NVME     0x08U
#define PCI_PROGIF_NVME       0x02U

/* Controller MMIO registers (offsets from BAR0) */
#define NVME_REG_CAP          0x00U /* 64-bit */
#define NVME_REG_VS           0x08U /* 32-bit */
#define NVME_REG_INTMS        0x0CU /* 32-bit */
#define NVME_REG_INTMC        0x10U /* 32-bit */
#define NVME_REG_CC           0x14U /* 32-bit */
#define NVME_REG_CSTS         0x1CU /* 32-bit */
#define NVME_REG_AQA          0x24U /* 32-bit */
#define NVME_REG_ASQ          0x28U /* 64-bit */
#define NVME_REG_ACQ          0x30U /* 64-bit */
#define NVME_REG_DBS          0x1000U

/* CC bits */
#define NVME_CC_EN            (1U << 0)
#define NVME_CC_CSS_NVM       (0U << 4)
#define NVME_CC_MPS_4K        (0U << 7)
#define NVME_CC_AMS_RR        (0U << 11)
#define NVME_CC_IOSQES_64     (6U << 16)
#define NVME_CC_IOCQES_16     (4U << 20)

/* CSTS bits */
#define NVME_CSTS_RDY         (1U << 0)
#define NVME_CSTS_CFS         (1U << 1)

/* Admin opcodes */
#define NVME_ADMIN_CREATE_SQ  0x01U
#define NVME_ADMIN_CREATE_CQ  0x05U
#define NVME_ADMIN_IDENTIFY   0x06U

/* NVM I/O opcodes */
#define NVME_NVM_FLUSH        0x00U
#define NVME_NVM_WRITE        0x01U
#define NVME_NVM_READ         0x02U

#define NVME_QUEUE_DEPTH      64U /* 64*64=4096 SQ, 64*16=1024 CQ */
#define NVME_BOUNCE_PAGES     8U  /* 8 * 4 KiB = 32 KiB per I/O command */

typedef struct __attribute__((packed)) {
    uint8_t  opc;
    uint8_t  flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t rsv0;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} nvme_sqe_t;

typedef struct __attribute__((packed)) {
    uint32_t dw0;
    uint32_t dw1;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status; /* bit 0 = phase tag, bits 1..15 = status code */
} nvme_cqe_t;

typedef struct {
    volatile uint8_t *mmio;
    uint32_t          qid;
    uint32_t          depth;
    uint32_t          db_stride_bytes;
    uint64_t          sq_phys;
    uint64_t          cq_phys;
    nvme_sqe_t       *sq;
    nvme_cqe_t       *cq;
    uint16_t          sq_tail;
    uint16_t          cq_head;
    uint16_t          cq_phase;
    uint16_t          next_cid;
} nvme_queue_t;

typedef struct {
    volatile uint8_t *mmio;
    uint32_t          db_stride_bytes;
    nvme_queue_t      admin_q;
    nvme_queue_t      io_q;
    uint64_t          id_phys;
    uint64_t          prp_list_phys;
    uint64_t          bounce_phys[NVME_BOUNCE_PAGES];
    bool              io_ready;
} nvme_ctrl_t;

typedef struct {
    nvme_ctrl_t *ctrl;
    uint32_t     nsid;
    uint32_t     sector_size;
    uint64_t     sector_count;
} nvme_ns_t;

static uint32_t g_ctrl_count = 0U;
static uint32_t g_drive_count = 0U;

static inline uint32_t mmio_r32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void mmio_w32(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(base + off) = v;
}

static inline uint64_t mmio_r64(volatile uint8_t *base, uint32_t off) {
    uint32_t lo = mmio_r32(base, off);
    uint32_t hi = mmio_r32(base, off + 4U);
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static inline void mmio_w64(volatile uint8_t *base, uint32_t off, uint64_t v) {
    mmio_w32(base, off, (uint32_t)(v & 0xFFFFFFFFULL));
    mmio_w32(base, off + 4U, (uint32_t)(v >> 32));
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

static void nvme_ring_sq_db(nvme_queue_t *q) {
    uint32_t off = NVME_REG_DBS + (2U * q->qid) * q->db_stride_bytes;
    __asm__ volatile("mfence" ::: "memory");
    mmio_w32(q->mmio, off, q->sq_tail);
}

static void nvme_ring_cq_db(nvme_queue_t *q) {
    uint32_t off = NVME_REG_DBS + (2U * q->qid + 1U) * q->db_stride_bytes;
    mmio_w32(q->mmio, off, q->cq_head);
}

static bool nvme_wait_ready(volatile uint8_t *mmio, bool want_ready, uint32_t timeout_ms) {
    bool use_pit = (pit_get_hz() != 0U);
    uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)timeout_ms) : 0ULL;
    for (uint32_t spin = 0; spin < 20000000U; ++spin) {
        uint32_t csts = mmio_r32(mmio, NVME_REG_CSTS);
        if ((csts & NVME_CSTS_CFS) != 0U) {
            return false;
        }
        bool ready = (csts & NVME_CSTS_RDY) != 0U;
        if (ready == want_ready) {
            return true;
        }
        if (use_pit && (spin & 0xFFU) == 0U && pit_get_uptime_ms() >= deadline) {
            return false;
        }
        __asm__ volatile("pause");
    }
    return false;
}

static int nvme_submit_sync(nvme_queue_t *q, const nvme_sqe_t *cmd_in,
                            uint32_t *dw0_out, uint32_t timeout_ms) {
    nvme_sqe_t cmd = *cmd_in;
    uint16_t cid = ++q->next_cid;
    if (cid == 0U) {
        cid = ++q->next_cid;
    }
    cmd.cid = cid;

    uint16_t slot = q->sq_tail;
    q->sq[slot] = cmd;
    q->sq_tail = (uint16_t)((slot + 1U) % q->depth);
    nvme_ring_sq_db(q);

    bool use_pit = (pit_get_hz() != 0U);
    uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)timeout_ms) : 0ULL;
    for (uint32_t spin = 0; spin < 20000000U; ++spin) {
        volatile nvme_cqe_t *cqe = &q->cq[q->cq_head];
        uint16_t st = cqe->status;
        if ((st & 1U) == q->cq_phase) {
            uint16_t sc = (uint16_t)(st >> 1);
            uint16_t c_cid = cqe->cid;
            if (dw0_out) {
                *dw0_out = cqe->dw0;
            }
            q->cq_head = (uint16_t)(q->cq_head + 1U);
            if (q->cq_head >= q->depth) {
                q->cq_head = 0U;
                q->cq_phase ^= 1U;
            }
            nvme_ring_cq_db(q);
            if (c_cid == cid) {
                return (sc == 0U) ? 0 : -1;
            }
            continue;
        }
        if (use_pit && (spin & 0xFFU) == 0U && pit_get_uptime_ms() >= deadline) {
            return -1;
        }
        __asm__ volatile("pause");
    }
    return -1;
}

static bool nvme_init_queue(nvme_queue_t *q, volatile uint8_t *mmio,
                            uint32_t qid, uint32_t depth, uint32_t db_stride) {
    memset(q, 0, sizeof(*q));
    q->sq_phys = pmm_alloc_page_below(0x100000000ULL);
    q->cq_phys = pmm_alloc_page_below(0x100000000ULL);
    if (!q->sq_phys || !q->cq_phys) {
        if (q->sq_phys) pmm_free_page(q->sq_phys);
        if (q->cq_phys) pmm_free_page(q->cq_phys);
        q->sq_phys = 0ULL;
        q->cq_phys = 0ULL;
        return false;
    }
    memset((void *)(uintptr_t)q->sq_phys, 0, 4096);
    memset((void *)(uintptr_t)q->cq_phys, 0, 4096);
    q->mmio = mmio;
    q->qid = qid;
    q->depth = depth;
    q->db_stride_bytes = db_stride;
    q->sq = (nvme_sqe_t *)(uintptr_t)q->sq_phys;
    q->cq = (nvme_cqe_t *)(uintptr_t)q->cq_phys;
    q->sq_tail = 0U;
    q->cq_head = 0U;
    q->cq_phase = 1U;
    q->next_cid = 0U;
    return true;
}

static void nvme_free_queue(nvme_queue_t *q) {
    if (q->sq_phys) {
        pmm_free_page(q->sq_phys);
        q->sq_phys = 0ULL;
    }
    if (q->cq_phys) {
        pmm_free_page(q->cq_phys);
        q->cq_phys = 0ULL;
    }
}

static int nvme_identify(nvme_ctrl_t *ctrl, uint32_t nsid, uint32_t cns) {
    nvme_sqe_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    memset((void *)(uintptr_t)ctrl->id_phys, 0, 4096);
    cmd.opc = NVME_ADMIN_IDENTIFY;
    cmd.nsid = nsid;
    cmd.prp1 = ctrl->id_phys;
    cmd.cdw10 = cns;
    return nvme_submit_sync(&ctrl->admin_q, &cmd, NULL, 5000U);
}

static bool nvme_create_io_queues(nvme_ctrl_t *ctrl, uint32_t qdepth) {
    if (!nvme_init_queue(&ctrl->io_q, ctrl->mmio, 1U, qdepth,
                         ctrl->db_stride_bytes)) {
        return false;
    }

    /* Create I/O Completion Queue (QID=1, polling mode IEN=0, PC=1). */
    nvme_sqe_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.opc = NVME_ADMIN_CREATE_CQ;
    cmd.prp1 = ctrl->io_q.cq_phys;
    cmd.cdw10 = ((qdepth - 1U) << 16) | 1U;
    cmd.cdw11 = 1U; /* Physically contiguous, interrupts disabled */
    if (nvme_submit_sync(&ctrl->admin_q, &cmd, NULL, 5000U) != 0) {
        nvme_free_queue(&ctrl->io_q);
        return false;
    }

    /* Create I/O Submission Queue (QID=1, CQID=1, PC=1). */
    memset(&cmd, 0, sizeof(cmd));
    cmd.opc = NVME_ADMIN_CREATE_SQ;
    cmd.prp1 = ctrl->io_q.sq_phys;
    cmd.cdw10 = ((qdepth - 1U) << 16) | 1U;
    cmd.cdw11 = (1U << 16) | 1U; /* CQID = 1, PC = 1 */
    if (nvme_submit_sync(&ctrl->admin_q, &cmd, NULL, 5000U) != 0) {
        nvme_free_queue(&ctrl->io_q);
        return false;
    }

    ctrl->io_ready = true;
    return true;
}

static int nvme_rw(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf, bool is_write) {
    nvme_ns_t *ns = (nvme_ns_t *)dev->priv;
    if (!ns || !ns->ctrl || !ns->ctrl->io_ready || ns->sector_size == 0U) {
        return -1;
    }
    nvme_ctrl_t *ctrl = ns->ctrl;
    uint32_t max_bytes = NVME_BOUNCE_PAGES * 4096U;
    uint32_t max_secs = max_bytes / ns->sector_size;
    if (max_secs == 0U) {
        return -1;
    }

    uint8_t *ptr = (uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur_lba = lba;

    while (rem > 0U) {
        uint32_t chunk = (rem > max_secs) ? max_secs : rem;
        uint32_t total_bytes = chunk * ns->sector_size;
        uint32_t num_pages = (total_bytes + 4095U) / 4096U;

        if (is_write) {
            uint32_t left = total_bytes;
            for (uint32_t p = 0; p < num_pages; ++p) {
                uint32_t take = (left > 4096U) ? 4096U : left;
                memcpy((void *)(uintptr_t)ctrl->bounce_phys[p], ptr, take);
                ptr += take;
                left -= take;
            }
        }

        uint64_t prp1 = ctrl->bounce_phys[0];
        uint64_t prp2 = 0ULL;
        if (num_pages == 2U) {
            prp2 = ctrl->bounce_phys[1];
        } else if (num_pages > 2U) {
            uint64_t *prp_list = (uint64_t *)(uintptr_t)ctrl->prp_list_phys;
            for (uint32_t p = 1U; p < num_pages; ++p) {
                prp_list[p - 1U] = ctrl->bounce_phys[p];
            }
            prp2 = ctrl->prp_list_phys;
        }

        nvme_sqe_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.opc = is_write ? NVME_NVM_WRITE : NVME_NVM_READ;
        cmd.nsid = ns->nsid;
        cmd.prp1 = prp1;
        cmd.prp2 = prp2;
        cmd.cdw10 = (uint32_t)(cur_lba & 0xFFFFFFFFULL);
        cmd.cdw11 = (uint32_t)(cur_lba >> 32);
        cmd.cdw12 = chunk - 1U; /* 0-based NLB */

        if (nvme_submit_sync(&ctrl->io_q, &cmd, NULL, 5000U) != 0) {
            return -1;
        }

        if (!is_write) {
            uint32_t left = total_bytes;
            for (uint32_t p = 0; p < num_pages; ++p) {
                uint32_t take = (left > 4096U) ? 4096U : left;
                memcpy(ptr, (const void *)(uintptr_t)ctrl->bounce_phys[p], take);
                ptr += take;
                left -= take;
            }
        }

        cur_lba += chunk;
        rem -= chunk;
    }
    return 0;
}

static int nvme_read_op(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf) {
    return nvme_rw(dev, lba, count, buf, false);
}

static int nvme_write_op(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    return nvme_rw(dev, lba, count, (void *)buf, true);
}

static int nvme_flush_op(blkdev_t *dev) {
    nvme_ns_t *ns = (nvme_ns_t *)dev->priv;
    if (!ns || !ns->ctrl || !ns->ctrl->io_ready) {
        return -1;
    }
    nvme_sqe_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.opc = NVME_NVM_FLUSH;
    cmd.nsid = ns->nsid;
    return nvme_submit_sync(&ns->ctrl->io_q, &cmd, NULL, 5000U);
}

static const blkdev_ops_t g_nvme_ops = {
    .read    = nvme_read_op,
    .write   = nvme_write_op,
    .flush   = nvme_flush_op,
    .destroy = NULL,
};

static bool nvme_register_namespace(nvme_ctrl_t *ctrl, uint32_t nsid) {
    if (nsid == 0U) {
        return false;
    }
    if (nvme_identify(ctrl, nsid, 0U) != 0) {
        return false;
    }
    const uint8_t *id = (const uint8_t *)(uintptr_t)ctrl->id_phys;
    uint64_t nsze = 0ULL;
    memcpy(&nsze, id + 0, sizeof(nsze));
    if (nsze == 0ULL) {
        return false;
    }

    uint8_t flbas = id[26];
    uint8_t lbaf_idx = (uint8_t)(flbas & 0x0FU);
    uint32_t lbaf = 0U;
    memcpy(&lbaf, id + 128U + (uint32_t)lbaf_idx * 4U, sizeof(lbaf));
    uint8_t lbads = (uint8_t)((lbaf >> 16) & 0xFFU);
    if (lbads < 9U || lbads > 12U) {
        return false;
    }
    uint32_t sector_size = 1U << lbads;
    if (sector_size != 512U && sector_size != 4096U) {
        /* Reject uncommon sector sizes outside 512/4096 for safety. */
        return false;
    }

    nvme_ns_t *ns = (nvme_ns_t *)kcalloc(1, sizeof(nvme_ns_t));
    if (!ns) {
        return false;
    }
    ns->ctrl = ctrl;
    ns->nsid = nsid;
    ns->sector_size = sector_size;
    ns->sector_count = nsze;

    blkdev_t *dev = (blkdev_t *)kcalloc(1, sizeof(blkdev_t));
    if (!dev) {
        kfree(ns);
        return false;
    }
    blk_next_disk_name(dev->name, sizeof(dev->name));
    dev->bus_type = BLK_BUS_NVME;
    dev->sector_size = sector_size;
    dev->sector_count = nsze;
    dev->flags = 0U;
    dev->ops = &g_nvme_ops;
    dev->priv = ns;

    if (blk_register(dev) != 0) {
        kfree(dev);
        kfree(ns);
        return false;
    }
    ++g_drive_count;
    return true;
}

static bool nvme_init_one(const pci_device_t *pci) {
    pci_ensure_d0(pci);
    pci_enable_bus_master_mmio(pci);

    uint64_t bar_phys = 0ULL;
    uint64_t bar_size = 0ULL;
    int is_io = 0;
    if (!pci_read_bar(pci, 0U, &bar_phys, &bar_size, &is_io) ||
        is_io || bar_phys == 0ULL) {
        return false;
    }
    if (bar_size < 0x4000ULL) {
        bar_size = 0x4000ULL;
    }
    if (!map_mmio_region(bar_phys, bar_size)) {
        return false;
    }

    volatile uint8_t *mmio = (volatile uint8_t *)(uintptr_t)bar_phys;
    uint64_t cap = mmio_r64(mmio, NVME_REG_CAP);
    uint32_t dstrd = (uint32_t)((cap >> 32) & 0x0FU);
    uint32_t db_stride = 4U << dstrd;
    uint32_t mqes = (uint32_t)(cap & 0xFFFFU) + 1U;
    if (mqes < 2U) {
        return false;
    }
    uint32_t qdepth = (mqes < NVME_QUEUE_DEPTH) ? mqes : NVME_QUEUE_DEPTH;

    /* Ensure controller covers QID=1 doorbells. */
    uint32_t needed_map = NVME_REG_DBS + 4U * db_stride;
    if (needed_map > bar_size && !map_mmio_region(bar_phys, needed_map)) {
        return false;
    }

    /* Mask all interrupts (polling mode). */
    mmio_w32(mmio, NVME_REG_INTMS, 0xFFFFFFFFU);

    /* Reset / disable controller before reprogramming Admin queues. */
    uint32_t cc = mmio_r32(mmio, NVME_REG_CC);
    if ((cc & NVME_CC_EN) != 0U) {
        mmio_w32(mmio, NVME_REG_CC, cc & ~NVME_CC_EN);
    }
    if (!nvme_wait_ready(mmio, false, 5000U)) {
        return false;
    }

    nvme_ctrl_t *ctrl = (nvme_ctrl_t *)kcalloc(1, sizeof(nvme_ctrl_t));
    if (!ctrl) {
        return false;
    }
    ctrl->mmio = mmio;
    ctrl->db_stride_bytes = db_stride;
    ctrl->id_phys = pmm_alloc_page_below(0x100000000ULL);
    ctrl->prp_list_phys = pmm_alloc_page_below(0x100000000ULL);
    if (!ctrl->id_phys || !ctrl->prp_list_phys) {
        goto fail;
    }
    for (uint32_t i = 0; i < NVME_BOUNCE_PAGES; ++i) {
        ctrl->bounce_phys[i] = pmm_alloc_page_below(0x100000000ULL);
        if (!ctrl->bounce_phys[i]) {
            goto fail;
        }
        memset((void *)(uintptr_t)ctrl->bounce_phys[i], 0, 4096);
    }
    if (!nvme_init_queue(&ctrl->admin_q, mmio, 0U, qdepth, db_stride)) {
        goto fail;
    }

    uint32_t aqa = ((qdepth - 1U) << 16) | (qdepth - 1U);
    mmio_w32(mmio, NVME_REG_AQA, aqa);
    mmio_w64(mmio, NVME_REG_ASQ, ctrl->admin_q.sq_phys);
    mmio_w64(mmio, NVME_REG_ACQ, ctrl->admin_q.cq_phys);

    uint32_t new_cc = NVME_CC_EN | NVME_CC_CSS_NVM | NVME_CC_MPS_4K |
                      NVME_CC_AMS_RR | NVME_CC_IOSQES_64 | NVME_CC_IOCQES_16;
    mmio_w32(mmio, NVME_REG_CC, new_cc);
    if (!nvme_wait_ready(mmio, true, 5000U)) {
        goto fail;
    }

    /* Identify Controller (CNS=1). */
    if (nvme_identify(ctrl, 0U, 1U) != 0) {
        goto fail;
    }
    uint32_t nn = 0U;
    memcpy(&nn, (const uint8_t *)(uintptr_t)ctrl->id_phys + 516U, sizeof(nn));
    if (nn == 0U) {
        nn = 1U;
    }

    /* Create I/O CQ/SQ pair (QID=1). */
    if (!nvme_create_io_queues(ctrl, qdepth)) {
        goto fail;
    }

    /* Enumerate active namespaces via CNS=2, with fallback to NSID 1..nn. */
    uint32_t nsids[NVME_MAX_NS_PER_CTRL];
    uint32_t ns_count = 0U;
    if (nvme_identify(ctrl, 0U, 2U) == 0) {
        const uint32_t *list = (const uint32_t *)(uintptr_t)ctrl->id_phys;
        for (uint32_t i = 0; i < 1024U && ns_count < NVME_MAX_NS_PER_CTRL; ++i) {
            if (list[i] == 0U) {
                break;
            }
            nsids[ns_count++] = list[i];
        }
    }
    if (ns_count == 0U) {
        uint32_t limit = (nn < NVME_MAX_NS_PER_CTRL) ? nn : NVME_MAX_NS_PER_CTRL;
        for (uint32_t i = 1U; i <= limit; ++i) {
            nsids[ns_count++] = i;
        }
    }

    ++g_ctrl_count;
    for (uint32_t i = 0; i < ns_count; ++i) {
        (void)nvme_register_namespace(ctrl, nsids[i]);
    }
    return true;

fail:
    nvme_free_queue(&ctrl->io_q);
    nvme_free_queue(&ctrl->admin_q);
    for (uint32_t i = 0; i < NVME_BOUNCE_PAGES; ++i) {
        if (ctrl->bounce_phys[i]) pmm_free_page(ctrl->bounce_phys[i]);
    }
    if (ctrl->prp_list_phys) pmm_free_page(ctrl->prp_list_phys);
    if (ctrl->id_phys) pmm_free_page(ctrl->id_phys);
    kfree(ctrl);
    return false;
}

uint32_t nvme_init(void) {
    g_ctrl_count = 0U;
    g_drive_count = 0U;

    pci_device_t devs[NVME_MAX_CTRLS];
    int found = pci_find_class_progif(PCI_CLASS_STORAGE, PCI_SUBCLASS_NVME,
                                      PCI_PROGIF_NVME, devs, NVME_MAX_CTRLS);
    if (found <= 0) {
        return 0U;
    }

    for (int i = 0; i < found; ++i) {
        (void)nvme_init_one(&devs[i]);
    }
    return g_drive_count;
}

uint32_t nvme_get_controller_count(void) {
    return g_ctrl_count;
}

uint32_t nvme_get_drive_count(void) {
    return g_drive_count;
}
