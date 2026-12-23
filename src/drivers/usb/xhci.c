#include "arch/irq.h"
#include "drivers/usb/usb.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);

/* Capability register offsets */
#define XHCI_CAP_CAPLENGTH   0x00U
#define XHCI_CAP_HCSPARAMS1  0x04U
#define XHCI_CAP_HCSPARAMS2  0x08U
#define XHCI_CAP_HCCPARAMS1  0x10U
#define XHCI_CAP_DBOFF       0x14U
#define XHCI_CAP_RTSOFF      0x18U

/* Operational register offsets (from op_base) */
#define XHCI_OP_USBCMD       0x00U
#define XHCI_OP_USBSTS       0x04U
#define XHCI_OP_PAGESIZE     0x08U
#define XHCI_OP_CRCR         0x18U
#define XHCI_OP_DCBAAP       0x30U
#define XHCI_OP_CONFIG       0x38U
#define XHCI_OP_PORTSC_BASE  0x400U

/* USBCMD bits */
#define XHCI_CMD_RS          (1U << 0)
#define XHCI_CMD_HCRST       (1U << 1)

/* USBSTS bits */
#define XHCI_STS_HCH         (1U << 0)
#define XHCI_STS_CNR         (1U << 11)

/* PORTSC bits */
#define XHCI_PORTSC_CCS      (1U << 0)
#define XHCI_PORTSC_PED      (1U << 1)
#define XHCI_PORTSC_PR       (1U << 4)
#define XHCI_PORTSC_PP       (1U << 9)
#define XHCI_PORTSC_SPEED(v) (((v) >> 10) & 0x0FU)
#define XHCI_PORTSC_CSC      (1U << 17)
#define XHCI_PORTSC_PEC      (1U << 18)
#define XHCI_PORTSC_WRC      (1U << 19)
#define XHCI_PORTSC_OCC      (1U << 20)
#define XHCI_PORTSC_PRC      (1U << 21)
#define XHCI_PORTSC_PLC      (1U << 22)
#define XHCI_PORTSC_CEC      (1U << 23)
#define XHCI_PORTSC_WPR      (1U << 31)
#define XHCI_PORTSC_RW1C     (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | XHCI_PORTSC_WRC | \
                              XHCI_PORTSC_OCC | XHCI_PORTSC_PRC | XHCI_PORTSC_PLC | \
                              XHCI_PORTSC_CEC)

/* TRB types */
#define TRB_NORMAL           1U
#define TRB_SETUP            2U
#define TRB_DATA             3U
#define TRB_STATUS           4U
#define TRB_LINK             6U
#define TRB_CMD_ENABLE_SLOT  9U
#define TRB_CMD_DISABLE_SLOT 10U
#define TRB_CMD_ADDRESS_DEV  11U
#define TRB_CMD_CONFIG_EP    12U
#define TRB_CMD_EVAL_CTX     13U
#define TRB_CMD_RESET_EP     14U
#define TRB_CMD_SET_TR_DEQ   16U
#define TRB_EVT_TRANSFER     32U
#define TRB_EVT_CMD_COMP     33U

/* TRB control flags */
#define TRB_CYCLE            (1U << 0)
#define TRB_TC               (1U << 1)
#define TRB_ISP              (1U << 2)
#define TRB_IOC              (1U << 5)
#define TRB_IDT              (1U << 6)
#define TRB_DIR_IN           (1U << 16)
#define TRB_TYPE(t)          ((uint32_t)(t) << 10)
#define TRB_GET_TYPE(c)      (((c) >> 10) & 0x3FU)

/* Completion codes */
#define TRB_CC_SUCCESS       1U
#define TRB_CC_STALL         6U
#define TRB_CC_SHORT_PKT     13U

/* xHCI speeds */
#define XHCI_SPEED_FULL      1U
#define XHCI_SPEED_LOW       2U
#define XHCI_SPEED_HIGH      3U
#define XHCI_SPEED_SUPER     4U

#define XHCI_MAX_SLOTS       32U
#define XHCI_MAX_SCRATCH     64U
#define XHCI_RING_TRBS       64U  /* 63 usable + 1 link TRB */
#define XHCI_EVT_TRBS        256U /* Full 4 KiB page */
#define XHCI_MAX_EPS         32U

typedef struct __attribute__((packed)) {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} xhci_trb_t;

typedef struct __attribute__((packed)) {
    uint64_t ring_base;
    uint32_t ring_size;
    uint32_t reserved;
} xhci_erst_entry_t;

typedef struct {
    uint64_t    ring_phys;
    xhci_trb_t *ring;
    uint32_t    enq;
    uint8_t     ccs;
    uint8_t     dci;
    uint16_t    req_len;
    volatile uint8_t  done;
    volatile uint8_t  cc;
    volatile uint32_t residual;
} xhci_ep_t;

typedef struct {
    uint8_t   slot_id;
    uint8_t   max_dci;
    uint64_t  dev_ctx_phys;
    uint64_t  in_ctx_phys;
    xhci_ep_t eps[XHCI_MAX_EPS];
} xhci_slot_t;

typedef struct {
    volatile uint8_t *cap;
    volatile uint8_t *op;
    volatile uint8_t *rt;
    volatile uint8_t *db;
    uint32_t          max_slots;
    uint32_t          ctx_size;
    int               ac64;

    uint64_t          dcbaa_phys;
    uint64_t         *dcbaa;

    uint64_t          scratch_arr_phys;
    uint64_t          scratch_pages[XHCI_MAX_SCRATCH];
    uint32_t          scratch_count;

    uint64_t          cmd_phys;
    xhci_trb_t       *cmd_ring;
    uint32_t          cmd_enq;
    uint8_t           cmd_ccs;

    uint64_t          evt_phys;
    xhci_trb_t       *evt_ring;
    uint64_t          erst_phys;
    uint32_t          evt_deq;
    uint8_t           evt_ccs;

    uint64_t          bounce_phys;
    uint8_t          *bounce;
    uint64_t          bulk_bounce_phys;
    uint8_t          *bulk_bounce;

    volatile uint8_t  cmd_done;
    volatile uint8_t  cmd_cc;
    volatile uint8_t  cmd_slot;

    xhci_slot_t       slots[XHCI_MAX_SLOTS + 1U];
} xhci_ctrl_t;

static inline uint32_t mmio_r32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void mmio_w32(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(base + off) = v;
}

static inline void mmio_w64(volatile uint8_t *base, uint32_t off, uint64_t v) {
    /* Split 64-bit MMIO writes into two 32-bit writes for maximum HW compat */
    mmio_w32(base, off, (uint32_t)(v & 0xFFFFFFFFULL));
    mmio_w32(base, off + 4U, (uint32_t)(v >> 32));
}

static uint32_t port_off(uint8_t port) {
    return XHCI_OP_PORTSC_BASE + (uint32_t)(port - 1U) * 0x10U;
}

static void xhci_ring_db(xhci_ctrl_t *xc, uint8_t slot_id, uint32_t target) {
    __asm__ volatile("" ::: "memory");
    mmio_w32(xc->db, (uint32_t)slot_id * 4U, target);
}

static uint8_t xhci_speed_to_usb(uint32_t ps_speed) {
    switch (ps_speed) {
    case XHCI_SPEED_LOW:   return USB_SPEED_LOW;
    case XHCI_SPEED_FULL:  return USB_SPEED_FULL;
    case XHCI_SPEED_HIGH:  return USB_SPEED_HIGH;
    case XHCI_SPEED_SUPER: return USB_SPEED_SUPER;
    default:               return USB_SPEED_HIGH;
    }
}

static uint32_t usb_speed_to_xhci(uint8_t speed) {
    switch (speed) {
    case USB_SPEED_LOW:   return XHCI_SPEED_LOW;
    case USB_SPEED_FULL:  return XHCI_SPEED_FULL;
    case USB_SPEED_HIGH:  return XHCI_SPEED_HIGH;
    case USB_SPEED_SUPER: return XHCI_SPEED_SUPER;
    default:              return XHCI_SPEED_HIGH;
    }
}

static void xhci_bios_handoff(xhci_ctrl_t *xc) {
    uint32_t hccp1 = mmio_r32(xc->cap, XHCI_CAP_HCCPARAMS1);
    uint32_t xecp  = (hccp1 >> 16) & 0xFFFFU;
    if (xecp == 0U) {
        return;
    }

    uint32_t off = xecp * 4U;
    for (uint32_t iter = 0; iter < 64U; ++iter) {
        uint32_t cap = mmio_r32(xc->cap, off);
        uint8_t id = (uint8_t)(cap & 0xFFU);
        if (id == 1U) {
            /* USBLEGSUP: claim OS ownership */
            if (cap & (1U << 16)) {
                mmio_w32(xc->cap, off, cap | (1U << 24));
                for (uint32_t t = 0; t < 50U; ++t) {
                    if ((mmio_r32(xc->cap, off) & (1U << 16)) == 0U) {
                        break;
                    }
                    usb_delay_ms(10U);
                }
            }
            /* Disable all legacy SMIs in USBLEGCTLSTS */
            uint32_t ctl = mmio_r32(xc->cap, off + 4U);
            ctl &= 0x000E1FEEU;
            ctl |= 0xE0000000U; /* W1C status bits */
            mmio_w32(xc->cap, off + 4U, ctl);
            return;
        }
        uint8_t next = (uint8_t)((cap >> 8) & 0xFFU);
        if (next == 0U) {
            break;
        }
        off += (uint32_t)next * 4U;
    }
}

static void xhci_poll_events(usb_hc_t *hc) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    if (!xc || !xc->evt_ring) {
        return;
    }

    uint32_t processed = 0U;
    while (processed < XHCI_EVT_TRBS) {
        xhci_trb_t *trb = &xc->evt_ring[xc->evt_deq];
        uint32_t ctl = trb->control;
        if ((ctl & TRB_CYCLE) != xc->evt_ccs) {
            break;
        }

        uint32_t type = TRB_GET_TYPE(ctl);
        uint8_t  cc   = (uint8_t)((trb->status >> 24) & 0xFFU);
        uint8_t  slot = (uint8_t)((ctl >> 24) & 0xFFU);

        if (type == TRB_EVT_CMD_COMP) {
            xc->cmd_cc = cc;
            xc->cmd_slot = slot;
            xc->cmd_done = 1U;
        } else if (type == TRB_EVT_TRANSFER) {
            uint8_t dci = (uint8_t)((ctl >> 16) & 0x1FU);
            if (slot > 0U && slot <= XHCI_MAX_SLOTS && dci < XHCI_MAX_EPS) {
                xhci_ep_t *ep = &xc->slots[slot].eps[dci];
                ep->cc = cc;
                ep->residual = trb->status & 0x00FFFFFFU;
                ep->done = 1U;
            }
        }

        xc->evt_deq++;
        if (xc->evt_deq >= XHCI_EVT_TRBS) {
            xc->evt_deq = 0U;
            xc->evt_ccs ^= 1U;
        }
        processed++;
    }

    if (processed > 0U) {
        uint64_t erdp = xc->evt_phys + (uint64_t)xc->evt_deq * sizeof(xhci_trb_t);
        mmio_w64(xc->rt, 0x38U, erdp | (1ULL << 3)); /* EHB = 1 */
    }
}

static void xhci_ring_enqueue(xhci_trb_t *ring, uint64_t ring_phys,
                              uint32_t *enq, uint8_t *ccs,
                              uint64_t param, uint32_t status, uint32_t control) {
    uint32_t idx = *enq;
    if (idx >= XHCI_RING_TRBS - 1U) {
        xhci_trb_t *link = &ring[XHCI_RING_TRBS - 1U];
        link->param = ring_phys;
        link->status = 0U;
        link->control = TRB_TYPE(TRB_LINK) | TRB_TC | *ccs;
        *enq = 0U;
        *ccs ^= 1U;
        idx = 0U;
    }
    ring[idx].param = param;
    ring[idx].status = status;
    __asm__ volatile("" ::: "memory");
    ring[idx].control = (control & ~TRB_CYCLE) | *ccs;
    *enq = idx + 1U;
}

static int xhci_send_cmd(usb_hc_t *hc, uint64_t param, uint32_t status,
                         uint32_t control, uint8_t *slot_out) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xc->cmd_done = 0U;
    xc->cmd_cc = 0U;
    xc->cmd_slot = 0U;

    xhci_ring_enqueue(xc->cmd_ring, xc->cmd_phys, &xc->cmd_enq, &xc->cmd_ccs,
                      param, status, control);
    xhci_ring_db(xc, 0U, 0U);

    for (uint32_t t = 0; t < 2000U; ++t) {
        xhci_poll_events(hc);
        if (xc->cmd_done) {
            if (slot_out) {
                *slot_out = xc->cmd_slot;
            }
            return xc->cmd_cc == TRB_CC_SUCCESS;
        }
        if ((t & 0x3FU) == 0x3FU) {
            usb_delay_ms(1U);
        } else {
            __asm__ volatile("pause");
        }
    }
    return 0;
}

static void *ctx_ptr(uint64_t base, uint32_t ctx_size, uint32_t index) {
    return (void *)(uintptr_t)(base + (uint64_t)index * ctx_size);
}

static int xhci_port_connected(usb_hc_t *hc, uint8_t port) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    return (mmio_r32(xc->op, port_off(port)) & XHCI_PORTSC_CCS) != 0U;
}

static int xhci_port_changed(usb_hc_t *hc, uint8_t port) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    return (mmio_r32(xc->op, port_off(port)) & XHCI_PORTSC_RW1C) != 0U;
}

static void xhci_port_clear_change(usb_hc_t *hc, uint8_t port) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    uint32_t p = port_off(port);
    uint32_t v = mmio_r32(xc->op, p);
    mmio_w32(xc->op, p, v); /* RW1C bits stay set to clear themselves */
}

static int xhci_reset_port(usb_hc_t *hc, uint8_t port, uint8_t *speed_out) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    uint32_t p = port_off(port);
    uint32_t v = mmio_r32(xc->op, p);

    if ((v & XHCI_PORTSC_PP) == 0U) {
        mmio_w32(xc->op, p, (v & ~XHCI_PORTSC_RW1C) | XHCI_PORTSC_PP);
        usb_delay_ms(20U);
        v = mmio_r32(xc->op, p);
    }

    if ((v & XHCI_PORTSC_CCS) == 0U) {
        return 0;
    }

    /* USB 3.0 ports auto-reset on link training; issue WPR only if needed */
    uint32_t spd = XHCI_PORTSC_SPEED(v);
    if (spd >= XHCI_SPEED_SUPER && (v & XHCI_PORTSC_PED)) {
        *speed_out = USB_SPEED_SUPER;
        return 1;
    }

    mmio_w32(xc->op, p, (v & ~XHCI_PORTSC_RW1C) | XHCI_PORTSC_PR);
    int ok = 0;
    for (uint32_t t = 0; t < 200U; ++t) {
        usb_delay_ms(2U);
        v = mmio_r32(xc->op, p);
        if ((v & XHCI_PORTSC_PR) == 0U && (v & XHCI_PORTSC_PED) != 0U) {
            ok = 1;
            break;
        }
        if ((v & XHCI_PORTSC_PRC) != 0U) {
            ok = (v & XHCI_PORTSC_PED) != 0U;
            break;
        }
    }

    /* Clear PRC without disturbing other state */
    mmio_w32(xc->op, p, (mmio_r32(xc->op, p) & ~XHCI_PORTSC_RW1C) | XHCI_PORTSC_PRC);
    if (!ok) {
        return 0;
    }

    v = mmio_r32(xc->op, p);
    *speed_out = xhci_speed_to_usb(XHCI_PORTSC_SPEED(v));
    return 1;
}

static int xhci_alloc_device(usb_hc_t *hc, usb_device_t *dev) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    uint8_t slot_id = 0U;
    if (!xhci_send_cmd(hc, 0ULL, 0U, TRB_TYPE(TRB_CMD_ENABLE_SLOT), &slot_id)) {
        return 0;
    }
    if (slot_id == 0U || slot_id > xc->max_slots) {
        return 0;
    }

    xhci_slot_t *sl = &xc->slots[slot_id];
    memset(sl, 0, sizeof(*sl));
    sl->slot_id = slot_id;
    sl->max_dci = 1U;

    int req32 = !xc->ac64;
    sl->dev_ctx_phys = usb_dma_alloc_page(req32);
    sl->in_ctx_phys  = usb_dma_alloc_page(req32);
    sl->eps[1].ring_phys = usb_dma_alloc_page(req32);
    if (!sl->dev_ctx_phys || !sl->in_ctx_phys || !sl->eps[1].ring_phys) {
        usb_dma_free_page(sl->dev_ctx_phys);
        usb_dma_free_page(sl->in_ctx_phys);
        usb_dma_free_page(sl->eps[1].ring_phys);
        memset(sl, 0, sizeof(*sl));
        return 0;
    }
    sl->eps[1].ring = (xhci_trb_t *)(uintptr_t)sl->eps[1].ring_phys;
    sl->eps[1].ccs = 1U;
    sl->eps[1].dci = 1U;

    xc->dcbaa[slot_id] = sl->dev_ctx_phys;
    dev->hc_priv = sl;
    return 1;
}

static void xhci_free_device(usb_hc_t *hc, usb_device_t *dev) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    if (!sl || sl->slot_id == 0U) {
        return;
    }

    (void)xhci_send_cmd(hc, 0ULL, 0U,
                        TRB_TYPE(TRB_CMD_DISABLE_SLOT) | ((uint32_t)sl->slot_id << 24),
                        NULL);
    xc->dcbaa[sl->slot_id] = 0ULL;

    for (uint32_t i = 0; i < XHCI_MAX_EPS; ++i) {
        if (sl->eps[i].ring_phys) {
            usb_dma_free_page(sl->eps[i].ring_phys);
        }
    }
    usb_dma_free_page(sl->dev_ctx_phys);
    usb_dma_free_page(sl->in_ctx_phys);
    memset(sl, 0, sizeof(*sl));
    dev->hc_priv = NULL;
}

static int xhci_set_address(usb_hc_t *hc, usb_device_t *dev, uint8_t addr) {
    (void)addr;
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    if (!sl) {
        return 0;
    }

    memset((void *)(uintptr_t)sl->in_ctx_phys, 0, SWANOS_PAGE_SIZE);
    uint32_t *icc  = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 0U);
    uint32_t *slot = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 1U);
    uint32_t *ep0  = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 2U);

    icc[1] = (1U << 0) | (1U << 1); /* Add Slot + EP0 */

    slot[0] = (dev->route_string & 0x000FFFFFU) |
              (usb_speed_to_xhci(dev->speed) << 20) |
              (1U << 27); /* Context Entries = 1 */
    slot[1] = ((uint32_t)dev->root_port << 16);

    /* Low/Full-speed device behind a High-Speed hub needs TT fields */
    if (dev->parent_hub && (dev->speed == USB_SPEED_LOW || dev->speed == USB_SPEED_FULL) &&
        dev->parent_hc_priv) {
        xhci_slot_t *parent_sl = (xhci_slot_t *)dev->parent_hc_priv;
        if (dev->parent_hub->dev && dev->parent_hub->dev->speed == USB_SPEED_HIGH) {
            slot[2] = (uint32_t)parent_sl->slot_id | ((uint32_t)dev->parent_port << 8);
        }
    }

    ep0[1] = (3U << 1) | (4U << 3) | ((uint32_t)dev->ep0_mps << 16); /* CErr=3, Control=4 */
    uint64_t trdp = sl->eps[1].ring_phys | 1ULL;
    ep0[2] = (uint32_t)(trdp & 0xFFFFFFFFULL);
    ep0[3] = (uint32_t)(trdp >> 32);
    ep0[4] = 8U; /* Average TRB length */

    if (!xhci_send_cmd(hc, sl->in_ctx_phys, 0U,
                       TRB_TYPE(TRB_CMD_ADDRESS_DEV) | ((uint32_t)sl->slot_id << 24),
                       NULL)) {
        return 0;
    }
    return 1;
}

static int xhci_update_ep0_mps(usb_hc_t *hc, usb_device_t *dev, uint16_t mps) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    if (!sl) {
        return 0;
    }

    memset((void *)(uintptr_t)sl->in_ctx_phys, 0, SWANOS_PAGE_SIZE);
    uint32_t *icc = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 0U);
    uint32_t *ep0 = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 2U);

    icc[1] = (1U << 1); /* Modify EP0 */
    ep0[1] = (uint32_t)mps << 16;

    return xhci_send_cmd(hc, sl->in_ctx_phys, 0U,
                         TRB_TYPE(TRB_CMD_EVAL_CTX) | ((uint32_t)sl->slot_id << 24),
                         NULL);
}

static uint8_t xhci_interval_to_enc(uint8_t speed, uint8_t bInterval) {
    if (bInterval == 0U) bInterval = 1U;
    if (speed == USB_SPEED_HIGH || speed == USB_SPEED_SUPER) {
        return (bInterval > 16U) ? 15U : (uint8_t)(bInterval - 1U);
    }
    /* Convert ms (1..255) to 125 us exponent: floor(log2(ms * 8)) */
    uint32_t val = (uint32_t)bInterval * 8U;
    uint8_t exp = 0U;
    while (val > 1U && exp < 15U) {
        val >>= 1;
        exp++;
    }
    return exp;
}

static int xhci_configure_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    if (!sl || !ep) {
        return 0;
    }

    uint8_t ep_num = (uint8_t)(ep->addr & 0x0FU);
    uint8_t dir_in = (uint8_t)((ep->addr & 0x80U) != 0U);
    uint8_t dci    = (uint8_t)(ep_num * 2U + (dir_in ? 1U : 0U));
    if (dci < 2U || dci >= XHCI_MAX_EPS) {
        return 0;
    }

    xhci_ep_t *xep = &sl->eps[dci];
    if (!xep->ring_phys) {
        xep->ring_phys = usb_dma_alloc_page(!xc->ac64);
        if (!xep->ring_phys) {
            return 0;
        }
        xep->ring = (xhci_trb_t *)(uintptr_t)xep->ring_phys;
        xep->enq = 0U;
        xep->ccs = 1U;
        xep->dci = dci;
    }

    if (dci > sl->max_dci) {
        sl->max_dci = dci;
    }

    memset((void *)(uintptr_t)sl->in_ctx_phys, 0, SWANOS_PAGE_SIZE);
    uint32_t *icc  = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 0U);
    uint32_t *slot = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 1U);
    uint32_t *dev_slot = (uint32_t *)ctx_ptr(sl->dev_ctx_phys, xc->ctx_size, 0U);
    uint32_t *epc  = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, (uint32_t)(dci + 1U));

    icc[1] = (1U << 0) | (1U << dci);
    memcpy(slot, dev_slot, xc->ctx_size);
    slot[0] = (slot[0] & ~(0x1FU << 27)) | ((uint32_t)sl->max_dci << 27);

    uint32_t ep_type;
    if (ep->type == USB_EP_TYPE_BULK) {
        ep_type = dir_in ? 6U : 2U; /* Bulk IN = 6, Bulk OUT = 2 */
        epc[0] = 0U;
        epc[1] = (3U << 1) | (ep_type << 3) | ((uint32_t)ep->max_packet << 16);
        uint64_t trdp = xep->ring_phys | xep->ccs;
        epc[2] = (uint32_t)(trdp & 0xFFFFFFFFULL);
        epc[3] = (uint32_t)(trdp >> 32);
        epc[4] = (uint32_t)ep->max_packet;
    } else {
        ep_type = dir_in ? 7U : 3U; /* Interrupt IN = 7, OUT = 3 */
        uint8_t iv = xhci_interval_to_enc(dev->speed, ep->interval);
        epc[0] = (uint32_t)iv << 16;
        epc[1] = (3U << 1) | (ep_type << 3) | ((uint32_t)ep->max_packet << 16);
        uint64_t trdp = xep->ring_phys | xep->ccs;
        epc[2] = (uint32_t)(trdp & 0xFFFFFFFFULL);
        epc[3] = (uint32_t)(trdp >> 32);
        epc[4] = (uint32_t)ep->max_packet | ((uint32_t)ep->max_packet << 16);
    }

    if (!xhci_send_cmd(hc, sl->in_ctx_phys, 0U,
                       TRB_TYPE(TRB_CMD_CONFIG_EP) | ((uint32_t)sl->slot_id << 24),
                       NULL)) {
        return 0;
    }

    ep->hc_priv = xep;
    return 1;
}

static int xhci_reset_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    xhci_ep_t   *xep = (xhci_ep_t *)ep->hc_priv;
    if (!sl || !xep) {
        return 0;
    }
    uint32_t ep_field = (uint32_t)xep->dci << 16;
    uint32_t slot_field = (uint32_t)sl->slot_id << 24;
    if (!xhci_send_cmd(hc, 0ULL, 0U,
                       TRB_TYPE(TRB_CMD_RESET_EP) | ep_field | slot_field,
                       NULL)) {
        return 0;
    }
    uint64_t deq = (xep->ring_phys + (uint64_t)xep->enq * sizeof(xhci_trb_t)) | xep->ccs;
    return xhci_send_cmd(hc, deq, 0U,
                         TRB_TYPE(TRB_CMD_SET_TR_DEQ) | ep_field | slot_field,
                         NULL);
}

static int xhci_bulk_xfer(usb_hc_t *hc, usb_device_t *dev,
                          usb_endpoint_t *ep, void *data, uint32_t len,
                          uint32_t *actual_len, uint32_t timeout_ms) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    xhci_ep_t   *xep = (xhci_ep_t *)ep->hc_priv;
    if (actual_len) {
        *actual_len = 0U;
    }
    if (!xc || !sl || !xep || !xc->bulk_bounce || (len > 0U && !data)) {
        return USB_BULK_ERR;
    }

    int is_in = (ep->addr & 0x80U) != 0U;
    uint8_t *ptr = (uint8_t *)data;
    uint32_t rem = len;
    uint32_t total = 0U;
    uint32_t per_wait = (timeout_ms > 0U) ? timeout_ms : 5000U;

    do {
        uint32_t chunk = (rem > SWANOS_PAGE_SIZE) ? SWANOS_PAGE_SIZE : rem;
        if (!is_in && chunk > 0U) {
            memcpy(xc->bulk_bounce, ptr, chunk);
        }

        xep->done = 0U;
        xep->cc = 0U;
        xep->residual = 0U;
        xep->req_len = (uint16_t)chunk;

        uint32_t flags = TRB_TYPE(TRB_NORMAL) | TRB_IOC | (is_in ? TRB_ISP : 0U);
        xhci_ring_enqueue(xep->ring, xep->ring_phys, &xep->enq, &xep->ccs,
                          (chunk > 0U) ? xc->bulk_bounce_phys : 0ULL, chunk, flags);
        xhci_ring_db(xc, sl->slot_id, xep->dci);

        int completed = 0;
        int use_pit = (pit_get_hz() != 0U);
        uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)per_wait) : 0ULL;
        for (uint32_t t = 0; t < 20000000U; ++t) {
            xhci_poll_events(hc);
            if (xep->done) {
                completed = 1;
                break;
            }
            if (use_pit && (t & 0xFFU) == 0xFFU && pit_get_uptime_ms() >= deadline) {
                break;
            }
            __asm__ volatile("pause");
        }
        if (!completed) {
            if (actual_len) *actual_len = total;
            return USB_BULK_ERR;
        }

        if (xep->cc == TRB_CC_STALL) {
            if (actual_len) *actual_len = total;
            return USB_BULK_STALL;
        }
        if (xep->cc != TRB_CC_SUCCESS && xep->cc != TRB_CC_SHORT_PKT) {
            if (actual_len) *actual_len = total;
            return USB_BULK_ERR;
        }

        uint32_t got = (xep->residual <= chunk) ? (chunk - xep->residual) : 0U;
        if (is_in && got > 0U) {
            memcpy(ptr, xc->bulk_bounce, got);
        }
        total += got;
        if (chunk > 0U) {
            ptr += got;
            rem -= chunk;
        }
        if (got < chunk) {
            break; /* Short packet terminates bulk transfer */
        }
    } while (rem > 0U);

    if (actual_len) {
        *actual_len = total;
    }
    return USB_BULK_OK;
}

static int xhci_control_xfer(usb_hc_t *hc, usb_device_t *dev,
                             const usb_setup_t *setup, void *data, uint16_t len) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    if (!sl || !setup || len > SWANOS_PAGE_SIZE) {
        return 0;
    }

    xhci_ep_t *ep0 = &sl->eps[1];
    ep0->done = 0U;
    ep0->cc = 0U;

    int is_in = (setup->bmRequestType & USB_RT_DIR_IN) != 0U;
    if (len > 0U && data && !is_in) {
        memcpy(xc->bounce, data, len);
    }

    uint64_t setup_param = 0ULL;
    memcpy(&setup_param, setup, sizeof(*setup));
    uint32_t trt = (len == 0U) ? 0U : (is_in ? 3U : 2U);

    xhci_ring_enqueue(ep0->ring, ep0->ring_phys, &ep0->enq, &ep0->ccs,
                      setup_param, 8U,
                      TRB_TYPE(TRB_SETUP) | TRB_IDT | (trt << 16));

    if (len > 0U && data) {
        xhci_ring_enqueue(ep0->ring, ep0->ring_phys, &ep0->enq, &ep0->ccs,
                          xc->bounce_phys, len,
                          TRB_TYPE(TRB_DATA) | (is_in ? TRB_DIR_IN : 0U));
    }

    uint32_t st_dir = (len > 0U && is_in) ? 0U : TRB_DIR_IN;
    xhci_ring_enqueue(ep0->ring, ep0->ring_phys, &ep0->enq, &ep0->ccs,
                      0ULL, 0U,
                      TRB_TYPE(TRB_STATUS) | st_dir | TRB_IOC);

    xhci_ring_db(xc, sl->slot_id, 1U);

    for (uint32_t t = 0; t < 2000U; ++t) {
        xhci_poll_events(hc);
        if (ep0->done) {
            if (ep0->cc == TRB_CC_SUCCESS || ep0->cc == TRB_CC_SHORT_PKT) {
                if (len > 0U && data && is_in) {
                    memcpy(data, xc->bounce, len);
                }
                return 1;
            }
            return 0;
        }
        if ((t & 0x3FU) == 0x3FU) {
            usb_delay_ms(1U);
        } else {
            __asm__ volatile("pause");
        }
    }
    return 0;
}

static int xhci_start_intr_in(usb_hc_t *hc, usb_device_t *dev,
                              usb_endpoint_t *ep, void *buf, uint16_t len) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    xhci_ep_t   *xep = (xhci_ep_t *)ep->hc_priv;
    if (!sl || !xep || !buf || len == 0U) {
        return 0;
    }

    xep->done = 0U;
    xep->cc = 0U;
    xep->residual = 0U;
    xep->req_len = len;

    xhci_ring_enqueue(xep->ring, xep->ring_phys, &xep->enq, &xep->ccs,
                      (uint64_t)(uintptr_t)buf, len,
                      TRB_TYPE(TRB_NORMAL) | TRB_ISP | TRB_IOC);
    xhci_ring_db(xc, sl->slot_id, xep->dci);
    return 1;
}

static int xhci_poll_intr_in(usb_hc_t *hc, usb_device_t *dev,
                             usb_endpoint_t *ep, uint16_t *actual_len) {
    (void)hc;
    (void)dev;
    xhci_ep_t *xep = (xhci_ep_t *)ep->hc_priv;
    if (!xep || !xep->done) {
        return 0;
    }
    xep->done = 0U;
    if (xep->cc == TRB_CC_SUCCESS || xep->cc == TRB_CC_SHORT_PKT) {
        uint32_t got = (xep->residual <= xep->req_len)
            ? (uint32_t)(xep->req_len - xep->residual) : 0U;
        if (actual_len) *actual_len = (uint16_t)got;
        return 1;
    }
    return -1;
}

static int xhci_configure_hub(usb_hc_t *hc, usb_device_t *dev,
                              uint8_t num_ports, int is_mtt) {
    xhci_ctrl_t *xc = (xhci_ctrl_t *)hc->priv;
    xhci_slot_t *sl = (xhci_slot_t *)dev->hc_priv;
    if (!sl) {
        return 0;
    }

    memset((void *)(uintptr_t)sl->in_ctx_phys, 0, SWANOS_PAGE_SIZE);
    uint32_t *icc      = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 0U);
    uint32_t *slot     = (uint32_t *)ctx_ptr(sl->in_ctx_phys, xc->ctx_size, 1U);
    uint32_t *dev_slot = (uint32_t *)ctx_ptr(sl->dev_ctx_phys, xc->ctx_size, 0U);

    icc[1] = (1U << 0); /* Update Slot Context */
    memcpy(slot, dev_slot, xc->ctx_size);
    slot[0] |= (1U << 26); /* Hub = 1 */
    if (is_mtt && dev->speed == USB_SPEED_HIGH) {
        slot[0] |= (1U << 25); /* MTT = 1 */
    }
    slot[1] = (slot[1] & 0x00FFFFFFU) | ((uint32_t)num_ports << 24);
    if (sl->max_dci == 0U) {
        sl->max_dci = 1U;
    }
    slot[0] = (slot[0] & ~(0x1FU << 27)) | ((uint32_t)sl->max_dci << 27);

    return xhci_send_cmd(hc, sl->in_ctx_phys, 0U,
                         TRB_TYPE(TRB_CMD_EVAL_CTX) | ((uint32_t)sl->slot_id << 24),
                         NULL);
}

static const usb_hc_ops_t g_xhci_ops = {
    .reset_port        = xhci_reset_port,
    .port_connected    = xhci_port_connected,
    .port_changed      = xhci_port_changed,
    .port_clear_change = xhci_port_clear_change,
    .alloc_device      = xhci_alloc_device,
    .free_device       = xhci_free_device,
    .set_address       = xhci_set_address,
    .update_ep0_mps    = xhci_update_ep0_mps,
    .configure_ep      = xhci_configure_ep,
    .free_ep           = NULL,
    .reset_ep          = xhci_reset_ep,
    .configure_hub     = xhci_configure_hub,
    .control_xfer      = xhci_control_xfer,
    .bulk_xfer         = xhci_bulk_xfer,
    .start_intr_in     = xhci_start_intr_in,
    .poll_intr_in      = xhci_poll_intr_in,
    .poll_events       = xhci_poll_events,
};

static int xhci_init_one(const pci_device_t *pci) {
    uint64_t bar_base = 0, bar_size = 0;
    int is_io = 0;
    if (!pci_read_bar(pci, 0U, &bar_base, &bar_size, &is_io) || is_io) {
        return 0;
    }
    if (bar_size == 0ULL || bar_size < 0x1000ULL) {
        bar_size = 0x10000ULL;
    }

    volatile uint8_t *cap = (volatile uint8_t *)usb_mmio_map(bar_base, bar_size);
    if (!cap) {
        return 0;
    }

    pci_ensure_d0(pci);
    pci_enable_bus_master_mmio(pci);

    xhci_ctrl_t *xc = (xhci_ctrl_t *)kmalloc(sizeof(xhci_ctrl_t));
    if (!xc) {
        return 0;
    }
    memset(xc, 0, sizeof(*xc));

    xc->cap = cap;
    uint8_t cap_len = *(volatile uint8_t *)(cap + XHCI_CAP_CAPLENGTH);
    xc->op = cap + cap_len;
    xc->rt = cap + (mmio_r32(cap, XHCI_CAP_RTSOFF) & ~0x1FU);
    xc->db = cap + (mmio_r32(cap, XHCI_CAP_DBOFF) & ~0x03U);

    xhci_bios_handoff(xc);

    /* Halt controller */
    uint32_t cmd = mmio_r32(xc->op, XHCI_OP_USBCMD);
    mmio_w32(xc->op, XHCI_OP_USBCMD, cmd & ~XHCI_CMD_RS);
    for (uint32_t t = 0; t < 100U; ++t) {
        if (mmio_r32(xc->op, XHCI_OP_USBSTS) & XHCI_STS_HCH) break;
        usb_delay_ms(1U);
    }

    /* Reset controller */
    mmio_w32(xc->op, XHCI_OP_USBCMD, XHCI_CMD_HCRST);
    for (uint32_t t = 0; t < 500U; ++t) {
        uint32_t c = mmio_r32(xc->op, XHCI_OP_USBCMD);
        uint32_t s = mmio_r32(xc->op, XHCI_OP_USBSTS);
        if ((c & XHCI_CMD_HCRST) == 0U && (s & XHCI_STS_CNR) == 0U) break;
        usb_delay_ms(1U);
    }
    if ((mmio_r32(xc->op, XHCI_OP_USBSTS) & XHCI_STS_CNR) != 0U) {
        kfree(xc);
        return 0;
    }

    uint32_t hcsp1 = mmio_r32(cap, XHCI_CAP_HCSPARAMS1);
    uint32_t hcsp2 = mmio_r32(cap, XHCI_CAP_HCSPARAMS2);
    uint32_t hccp1 = mmio_r32(cap, XHCI_CAP_HCCPARAMS1);

    xc->max_slots = hcsp1 & 0xFFU;
    if (xc->max_slots > XHCI_MAX_SLOTS) xc->max_slots = XHCI_MAX_SLOTS;
    uint32_t num_ports = (hcsp1 >> 24) & 0xFFU;
    if (num_ports > USB_MAX_ROOT_PORTS) num_ports = USB_MAX_ROOT_PORTS;
    xc->ac64     = (hccp1 & 1U) != 0U;
    xc->ctx_size = (hccp1 & (1U << 2)) ? 64U : 32U;

    int req32 = !xc->ac64;
    xc->dcbaa_phys  = usb_dma_alloc_page(req32);
    xc->cmd_phys    = usb_dma_alloc_page(req32);
    xc->evt_phys    = usb_dma_alloc_page(req32);
    xc->erst_phys   = usb_dma_alloc_page(req32);
    xc->bounce_phys      = usb_dma_alloc_page(req32);
    xc->bulk_bounce_phys = usb_dma_alloc_page(1);
    if (!xc->dcbaa_phys || !xc->cmd_phys || !xc->evt_phys ||
        !xc->erst_phys || !xc->bounce_phys || !xc->bulk_bounce_phys) {
        goto fail;
    }

    xc->dcbaa       = (uint64_t *)(uintptr_t)xc->dcbaa_phys;
    xc->cmd_ring    = (xhci_trb_t *)(uintptr_t)xc->cmd_phys;
    xc->evt_ring    = (xhci_trb_t *)(uintptr_t)xc->evt_phys;
    xc->bounce      = (uint8_t *)(uintptr_t)xc->bounce_phys;
    xc->bulk_bounce = (uint8_t *)(uintptr_t)xc->bulk_bounce_phys;
    xc->cmd_enq  = 0U;
    xc->cmd_ccs  = 1U;
    xc->evt_deq  = 0U;
    xc->evt_ccs  = 1U;

    /* Scratchpad buffers required by many real xHCI controllers */
    uint32_t max_sp = ((hcsp2 >> 21) & 0x1FU) | (((hcsp2 >> 27) & 0x1FU) << 5);
    if (max_sp > XHCI_MAX_SCRATCH) max_sp = XHCI_MAX_SCRATCH;
    if (max_sp > 0U) {
        xc->scratch_arr_phys = usb_dma_alloc_page(req32);
        if (!xc->scratch_arr_phys) goto fail;
        uint64_t *arr = (uint64_t *)(uintptr_t)xc->scratch_arr_phys;
        for (uint32_t i = 0; i < max_sp; ++i) {
            xc->scratch_pages[i] = usb_dma_alloc_page(req32);
            if (!xc->scratch_pages[i]) goto fail;
            arr[i] = xc->scratch_pages[i];
            xc->scratch_count++;
        }
        xc->dcbaa[0] = xc->scratch_arr_phys;
    }

    /* Program operational registers */
    mmio_w32(xc->op, XHCI_OP_CONFIG, xc->max_slots);
    mmio_w64(xc->op, XHCI_OP_DCBAAP, xc->dcbaa_phys);
    mmio_w64(xc->op, XHCI_OP_CRCR, xc->cmd_phys | 1ULL);

    /* Interrupter 0 Event Ring (polling mode, IMAN = 0) */
    xhci_erst_entry_t *erst = (xhci_erst_entry_t *)(uintptr_t)xc->erst_phys;
    erst[0].ring_base = xc->evt_phys;
    erst[0].ring_size = XHCI_EVT_TRBS;
    erst[0].reserved  = 0U;

    mmio_w32(xc->rt, 0x20U, 0U); /* IMAN */
    mmio_w32(xc->rt, 0x28U, 1U); /* ERSTSZ */
    mmio_w64(xc->rt, 0x38U, xc->evt_phys); /* ERDP */
    mmio_w64(xc->rt, 0x30U, xc->erst_phys); /* ERSTBA */

    /* Start controller */
    mmio_w32(xc->op, XHCI_OP_USBCMD, XHCI_CMD_RS);
    for (uint32_t t = 0; t < 100U; ++t) {
        if ((mmio_r32(xc->op, XHCI_OP_USBSTS) & XHCI_STS_HCH) == 0U) break;
        usb_delay_ms(1U);
    }

    /* Power on root ports */
    for (uint32_t p = 1U; p <= num_ports; ++p) {
        uint32_t po = port_off((uint8_t)p);
        uint32_t pv = mmio_r32(xc->op, po);
        if ((pv & XHCI_PORTSC_PP) == 0U) {
            mmio_w32(xc->op, po, (pv & ~XHCI_PORTSC_RW1C) | XHCI_PORTSC_PP);
        }
    }

    usb_hc_t hc;
    memset(&hc, 0, sizeof(hc));
    hc.type = USB_HC_XHCI;
    hc.num_ports = (uint8_t)num_ports;
    hc.pci = *pci;
    hc.mmio = cap;
    hc.ops = &g_xhci_ops;
    hc.priv = xc;

    return usb_register_hc(&hc) >= 0;

fail:
    for (uint32_t i = 0; i < xc->scratch_count; ++i) {
        usb_dma_free_page(xc->scratch_pages[i]);
    }
    usb_dma_free_page(xc->scratch_arr_phys);
    usb_dma_free_page(xc->bulk_bounce_phys);
    usb_dma_free_page(xc->bounce_phys);
    usb_dma_free_page(xc->erst_phys);
    usb_dma_free_page(xc->evt_phys);
    usb_dma_free_page(xc->cmd_phys);
    usb_dma_free_page(xc->dcbaa_phys);
    kfree(xc);
    return 0;
}

int xhci_probe_all(void) {
    pci_device_t devs[USB_MAX_CONTROLLERS];
    int n = pci_find_class_progif(PCI_CLASS_SERIAL, PCI_SUBCLASS_USB,
                                  PCI_PROGIF_XHCI, devs, USB_MAX_CONTROLLERS);
    int ok = 0;
    for (int i = 0; i < n; ++i) {
        if (xhci_init_one(&devs[i])) {
            ++ok;
        }
    }
    return ok;
}
