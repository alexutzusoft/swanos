#include "arch/irq.h"
#include "arch/irq.h"
#include "drivers/usb/usb.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);

/* UHCI I/O register offsets */
#define UHCI_CMD       0x00U
#define UHCI_STS       0x02U
#define UHCI_INTR      0x04U
#define UHCI_FRNUM     0x06U
#define UHCI_FRBASEADD 0x08U
#define UHCI_SOFMOD    0x0CU
#define UHCI_PORTSC1   0x10U
#define UHCI_PORTSC2   0x12U

/* USBCMD bits */
#define UHCI_CMD_RS      (1U << 0)
#define UHCI_CMD_HCRESET (1U << 1)
#define UHCI_CMD_GRESET  (1U << 2)
#define UHCI_CMD_CF      (1U << 6)
#define UHCI_CMD_MAXP    (1U << 7)

/* PORTSC bits */
#define UHCI_PS_CCS      (1U << 0)
#define UHCI_PS_CSC      (1U << 1)
#define UHCI_PS_PE       (1U << 2)
#define UHCI_PS_PEC      (1U << 3)
#define UHCI_PS_LSDA     (1U << 8)
#define UHCI_PS_PR       (1U << 9)

/* Link pointers */
#define UHCI_LP_TERM     (1U << 0)
#define UHCI_LP_QH       (1U << 1)
#define UHCI_LP_DEPTH    (1U << 2)

/* TD status bits */
#define UHCI_TD_ACTIVE   (1U << 23)
#define UHCI_TD_STALLED  (1U << 22)
#define UHCI_TD_ERR_MASK (0x7E0000U)
#define UHCI_TD_LS       (1U << 26)
#define UHCI_TD_CERR(n)  ((uint32_t)(n) << 27)
#define UHCI_TD_SPD      (1U << 29)

/* PIDs */
#define UHCI_PID_SETUP   0x2DU
#define UHCI_PID_IN      0x69U
#define UHCI_PID_OUT     0xE1U

/* PCI legacy support register */
#define UHCI_PCI_LEGSUP  0xC0U

#define UHCI_MAX_INTR_EPS 16U

typedef struct __attribute__((packed, aligned(16))) {
    uint32_t head_link;
    uint32_t elem_link;
    uint32_t pad[2];
} uhci_qh_t;

typedef struct __attribute__((packed, aligned(16))) {
    uint32_t link;
    uint32_t status;
    uint32_t token;
    uint32_t buf;
} uhci_td_t;

typedef struct {
    int        used;
    uhci_qh_t *qh;
    uint32_t   qh_phys;
    uhci_td_t *td;
    uint32_t   td_phys;
    uint32_t   buf_phys;
    uint16_t   req_len;
} uhci_intr_ep_t;

typedef struct {
    uint16_t       io;
    uint64_t       fl_phys;
    uint32_t      *fl;
    uint64_t       qh_pool_phys;
    uhci_qh_t     *qh_pool;
    uint64_t       td_pool_phys;
    uhci_td_t     *td_pool;
    uint64_t       bounce_phys;
    uint8_t       *bounce;
    uhci_qh_t     *intr_head;
    uint32_t       intr_head_phys;
    uhci_qh_t     *ctrl_qh;
    uint32_t       ctrl_qh_phys;
    uhci_intr_ep_t intr_eps[UHCI_MAX_INTR_EPS];
} uhci_ctrl_t;

static uint16_t uhci_port_reg(uint16_t io, uint8_t port) {
    return (uint16_t)(io + UHCI_PORTSC1 + (uint16_t)(port - 1U) * 2U);
}

static uint32_t uhci_make_token(uint8_t pid, uint8_t addr, uint8_t ep,
                                uint8_t toggle, uint16_t len) {
    uint32_t max_len = (len == 0U) ? 0x7FFU : (uint32_t)(len - 1U);
    return (uint32_t)pid |
           ((uint32_t)(addr & 0x7FU) << 8) |
           ((uint32_t)(ep & 0x0FU) << 15) |
           ((uint32_t)(toggle & 1U) << 19) |
           (max_len << 21);
}

static int uhci_port_connected(usb_hc_t *hc, uint8_t port) {
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    return (io_inw(uhci_port_reg(uc->io, port)) & UHCI_PS_CCS) != 0U;
}

static int uhci_port_changed(usb_hc_t *hc, uint8_t port) {
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    return (io_inw(uhci_port_reg(uc->io, port)) & (UHCI_PS_CSC | UHCI_PS_PEC)) != 0U;
}

static void uhci_port_clear_change(usb_hc_t *hc, uint8_t port) {
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    uint16_t r = uhci_port_reg(uc->io, port);
    uint16_t v = io_inw(r);
    io_outw(r, (uint16_t)(v | UHCI_PS_CSC | UHCI_PS_PEC));
}

static int uhci_reset_port(usb_hc_t *hc, uint8_t port, uint8_t *speed_out) {
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    uint16_t r = uhci_port_reg(uc->io, port);
    if ((io_inw(r) & UHCI_PS_CCS) == 0U) {
        return 0;
    }

    /* Reset pulse */
    io_outw(r, UHCI_PS_PR);
    usb_delay_ms(50U);
    io_outw(r, 0U);
    usb_delay_ms(10U);

    /* Enable port and clear change bits */
    for (uint32_t t = 0; t < 20U; ++t) {
        uint16_t v = io_inw(r);
        if ((v & UHCI_PS_CCS) == 0U) {
            return 0;
        }
        if (v & UHCI_PS_PE) {
            *speed_out = (v & UHCI_PS_LSDA) ? USB_SPEED_LOW : USB_SPEED_FULL;
            return 1;
        }
        io_outw(r, (uint16_t)(v | UHCI_PS_PE | UHCI_PS_CSC | UHCI_PS_PEC));
        usb_delay_ms(5U);
    }
    return 0;
}

static int uhci_set_address(usb_hc_t *hc, usb_device_t *dev, uint8_t addr) {
    (void)hc;
    return usb_control_xfer(dev, USB_RT_DIR_OUT | USB_RT_TYPE_STD | USB_RT_RECIP_DEV,
                            USB_REQ_SET_ADDRESS, addr, 0U, NULL, 0U);
}

static int uhci_control_xfer(usb_hc_t *hc, usb_device_t *dev,
                             const usb_setup_t *setup, void *data, uint16_t len) {
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    if (!setup || len > SWANOS_PAGE_SIZE) {
        return 0;
    }

    int is_in = (setup->bmRequestType & USB_RT_DIR_IN) != 0U;
    uint32_t ls_bit = (dev->speed == USB_SPEED_LOW) ? UHCI_TD_LS : 0U;
    uint32_t base_st = UHCI_TD_ACTIVE | UHCI_TD_CERR(3) | ls_bit;

    uint32_t setup_phys = (uint32_t)uc->bounce_phys;
    uint32_t data_phys  = (uint32_t)(uc->bounce_phys + 64U);
    memcpy(uc->bounce, setup, sizeof(*setup));
    if (len > 0U && data && !is_in) {
        memcpy(uc->bounce + 64U, data, len);
    }

    uint32_t td_count = 0U;
    uint32_t td_base = (uint32_t)uc->td_pool_phys;

    /* Setup TD */
    uhci_td_t *t = &uc->td_pool[td_count++];
    t->status = base_st;
    t->token  = uhci_make_token(UHCI_PID_SETUP, dev->address, 0U, 0U, 8U);
    t->buf    = setup_phys;

    /* Data TDs (split by ep0_mps) */
    uint8_t toggle = 1U;
    uint16_t off = 0U;
    uint16_t mps = (dev->ep0_mps >= 8U) ? dev->ep0_mps : 8U;
    while (off < len && td_count < 60U) {
        uint16_t chunk = (uint16_t)(len - off);
        if (chunk > mps) chunk = mps;
        t = &uc->td_pool[td_count++];
        t->status = base_st | (is_in ? UHCI_TD_SPD : 0U);
        t->token  = uhci_make_token(is_in ? UHCI_PID_IN : UHCI_PID_OUT,
                                    dev->address, 0U, toggle, chunk);
        t->buf    = data_phys + off;
        off = (uint16_t)(off + chunk);
        toggle ^= 1U;
    }

    /* Status TD */
    uint32_t status_idx = td_count;
    t = &uc->td_pool[td_count++];
    t->status = base_st;
    t->token  = uhci_make_token((len > 0U && is_in) ? UHCI_PID_OUT : UHCI_PID_IN,
                                dev->address, 0U, 1U, 0U);
    t->buf    = 0U;

    /* Link TDs depth-first */
    for (uint32_t i = 0; i < td_count; ++i) {
        if (i + 1U < td_count) {
            uc->td_pool[i].link = (td_base + (i + 1U) * sizeof(uhci_td_t)) | UHCI_LP_DEPTH;
        } else {
            uc->td_pool[i].link = UHCI_LP_TERM;
        }
    }

    __asm__ volatile("" ::: "memory");
    uc->ctrl_qh->elem_link = td_base;

    int ok = 0;
    for (uint32_t iter = 0; iter < 2000U; ++iter) {
        uint32_t st = uc->td_pool[status_idx].status;
        if ((st & UHCI_TD_ACTIVE) == 0U) {
            ok = (st & UHCI_TD_ERR_MASK) == 0U;
            break;
        }
        int err = 0;
        for (uint32_t i = 0; i < td_count; ++i) {
            if ((uc->td_pool[i].status & UHCI_TD_ACTIVE) == 0U &&
                (uc->td_pool[i].status & UHCI_TD_ERR_MASK) != 0U) {
                err = 1;
                break;
            }
        }
        if (err) {
            ok = 0;
            break;
        }
        if ((iter & 0x3FU) == 0x3FU) {
            usb_delay_ms(1U);
        } else {
            __asm__ volatile("pause");
        }
    }

    uc->ctrl_qh->elem_link = UHCI_LP_TERM;
    if (ok && len > 0U && data && is_in) {
        memcpy(data, uc->bounce + 64U, len);
    }
    return ok;
}

static int uhci_configure_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    (void)dev;
    if (ep->type == USB_EP_TYPE_BULK) {
        ep->toggle = 0U;
        ep->hc_priv = NULL;
        return 1;
    }
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    uhci_intr_ep_t *ie = NULL;
    uint32_t idx = 0U;
    for (uint32_t i = 0; i < UHCI_MAX_INTR_EPS; ++i) {
        if (!uc->intr_eps[i].used) {
            ie = &uc->intr_eps[i];
            idx = i;
            break;
        }
    }
    if (!ie) {
        return 0;
    }

    memset(ie, 0, sizeof(*ie));
    ie->used = 1;
    ie->qh = &uc->qh_pool[2U + idx];
    ie->qh_phys = (uint32_t)(uc->qh_pool_phys + (uint64_t)(2U + idx) * sizeof(uhci_qh_t));
    ie->td = &uc->td_pool[64U + idx];
    ie->td_phys = (uint32_t)(uc->td_pool_phys + (uint64_t)(64U + idx) * sizeof(uhci_td_t));

    ie->qh->elem_link = UHCI_LP_TERM;
    ie->qh->head_link = uc->intr_head->head_link;
    __asm__ volatile("" ::: "memory");
    uc->intr_head->head_link = ie->qh_phys | UHCI_LP_QH;

    ep->toggle = 0U;
    ep->hc_priv = ie;
    return 1;
}

static void uhci_free_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    (void)dev;
    if (ep->type == USB_EP_TYPE_BULK) {
        ep->hc_priv = NULL;
        return;
    }
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    uhci_intr_ep_t *ie = (uhci_intr_ep_t *)ep->hc_priv;
    if (!uc || !ie || !ie->used) {
        return;
    }
    uhci_qh_t *prev = uc->intr_head;
    for (uint32_t k = 0; k < UHCI_MAX_INTR_EPS + 2U && prev; ++k) {
        uint32_t hl = prev->head_link;
        if (hl & UHCI_LP_TERM) break;
        uint32_t next_p = hl & ~0xFU;
        if (next_p == ie->qh_phys) {
            prev->head_link = ie->qh->head_link;
            break;
        }
        prev = (uhci_qh_t *)(uintptr_t)next_p;
    }
    ie->qh->elem_link = UHCI_LP_TERM;
    ie->used = 0;
    ep->hc_priv = NULL;
}

static int uhci_start_intr_in(usb_hc_t *hc, usb_device_t *dev,
                              usb_endpoint_t *ep, void *buf, uint16_t len) {
    (void)hc;
    uhci_intr_ep_t *ie = (uhci_intr_ep_t *)ep->hc_priv;
    if (!ie || !buf || len == 0U) {
        return 0;
    }

    uint32_t ls_bit = (dev->speed == USB_SPEED_LOW) ? UHCI_TD_LS : 0U;
    ie->req_len = len;
    ie->buf_phys = (uint32_t)(uintptr_t)buf;
    ie->td->link   = UHCI_LP_TERM;
    ie->td->status = UHCI_TD_ACTIVE | UHCI_TD_SPD | UHCI_TD_CERR(3) | ls_bit;
    ie->td->token  = uhci_make_token(UHCI_PID_IN, dev->address,
                                     (uint8_t)(ep->addr & 0x0FU), ep->toggle, len);
    ie->td->buf    = ie->buf_phys;
    __asm__ volatile("" ::: "memory");
    ie->qh->elem_link = ie->td_phys;
    return 1;
}

static int uhci_poll_intr_in(usb_hc_t *hc, usb_device_t *dev,
                             usb_endpoint_t *ep, uint16_t *actual_len) {
    (void)hc;
    (void)dev;
    uhci_intr_ep_t *ie = (uhci_intr_ep_t *)ep->hc_priv;
    if (!ie) {
        return 0;
    }
    uint32_t st = ie->td->status;
    if (st & UHCI_TD_ACTIVE) {
        return 0;
    }
    if (st & UHCI_TD_ERR_MASK) {
        return -1;
    }
    uint32_t act = st & 0x7FFU;
    uint32_t got = (act == 0x7FFU) ? 0U : (act + 1U);
    if (got > ie->req_len) got = ie->req_len;
    ep->toggle ^= 1U;
    if (actual_len) *actual_len = (uint16_t)got;
    return 1;
}

static int uhci_bulk_xfer(usb_hc_t *hc, usb_device_t *dev,
                          usb_endpoint_t *ep, void *data, uint32_t len,
                          uint32_t *actual_len, uint32_t timeout_ms) {
    uhci_ctrl_t *uc = (uhci_ctrl_t *)hc->priv;
    if (actual_len) {
        *actual_len = 0U;
    }
    if (!uc || !ep || (len > 0U && !data)) {
        return USB_BULK_ERR;
    }

    int is_in = (ep->addr & 0x80U) != 0U;
    uint8_t ep_num = (uint8_t)(ep->addr & 0x0FU);
    uint8_t pid = is_in ? UHCI_PID_IN : UHCI_PID_OUT;
    uint16_t mps = (ep->max_packet >= 8U) ? ep->max_packet : 64U;
    uint32_t ls_bit = (dev->speed == USB_SPEED_LOW) ? UHCI_TD_LS : 0U;
    uint32_t base_st = UHCI_TD_ACTIVE | UHCI_TD_CERR(3) | ls_bit | (is_in ? UHCI_TD_SPD : 0U);
    uint32_t per_wait = (timeout_ms > 0U) ? timeout_ms : 5000U;

    uhci_qh_t *bqh = &uc->qh_pool[30];
    uint32_t bqh_phys = (uint32_t)(uc->qh_pool_phys + 30ULL * sizeof(uhci_qh_t));
    uhci_td_t *btds = &uc->td_pool[80]; /* Slots 80..143 reserved for bulk */
    uint32_t btds_phys = (uint32_t)(uc->td_pool_phys + 80ULL * sizeof(uhci_td_t));
    uint32_t buf_phys = (uint32_t)uc->bounce_phys;

    uint8_t *ptr = (uint8_t *)data;
    uint32_t rem = len;
    uint32_t total = 0U;

    do {
        uint32_t batch_cap = (SWANOS_PAGE_SIZE / mps) * mps;
        if (batch_cap == 0U || batch_cap > SWANOS_PAGE_SIZE) batch_cap = SWANOS_PAGE_SIZE;
        uint32_t max_tds = 64U;
        if (batch_cap > max_tds * mps) batch_cap = max_tds * mps;
        uint32_t chunk = (rem > batch_cap) ? batch_cap : rem;

        if (!is_in && chunk > 0U) {
            memcpy(uc->bounce, ptr, chunk);
        }

        uint32_t td_count = 0U;
        uint32_t td_exp[64];
        uint32_t off = 0U;
        uint8_t tog = ep->toggle;
        if (chunk == 0U) {
            btds[0].link   = UHCI_LP_TERM;
            btds[0].status = base_st;
            btds[0].token  = uhci_make_token(pid, dev->address, ep_num, tog, 0U);
            btds[0].buf    = 0U;
            td_exp[0] = 0U;
            td_count = 1U;
            tog ^= 1U;
        } else {
            while (off < chunk && td_count < max_tds) {
                uint16_t pkt = (uint16_t)((chunk - off > mps) ? mps : (chunk - off));
                btds[td_count].status = base_st;
                btds[td_count].token  = uhci_make_token(pid, dev->address, ep_num, tog, pkt);
                btds[td_count].buf    = buf_phys + off;
                td_exp[td_count] = pkt;
                off += pkt;
                tog ^= 1U;
                ++td_count;
            }
            for (uint32_t i = 0; i < td_count; ++i) {
                btds[i].link = (i + 1U < td_count)
                    ? ((btds_phys + (i + 1U) * sizeof(uhci_td_t)) | UHCI_LP_DEPTH)
                    : UHCI_LP_TERM;
            }
        }

        bqh->head_link = UHCI_LP_TERM;
        bqh->elem_link = btds_phys;
        __asm__ volatile("" ::: "memory");
        uc->ctrl_qh->head_link = bqh_phys | UHCI_LP_QH;

        int done = 0;
        int use_pit = (pit_get_hz() != 0U);
        uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)per_wait) : 0ULL;
        for (uint32_t t = 0; t < 20000000U; ++t) {
            uint32_t last_st = *(volatile uint32_t *)&btds[td_count - 1U].status;
            if ((last_st & UHCI_TD_ACTIVE) == 0U) {
                done = 1;
                break;
            }
            for (uint32_t i = 0; i < td_count; ++i) {
                uint32_t st = *(volatile uint32_t *)&btds[i].status;
                if ((st & UHCI_TD_ACTIVE) == 0U) {
                    if ((st & UHCI_TD_ERR_MASK) != 0U) {
                        done = 1;
                        break;
                    }
                    uint32_t act = st & 0x7FFU;
                    uint32_t got_p = (act == 0x7FFU) ? 0U : (act + 1U);
                    if (is_in && got_p < td_exp[i]) {
                        done = 1; /* Short packet stopped QH */
                        break;
                    }
                }
            }
            if (done) {
                break;
            }
            if (use_pit && (t & 0xFFU) == 0xFFU && pit_get_uptime_ms() >= deadline) {
                break;
            }
            __asm__ volatile("pause");
        }

        uc->ctrl_qh->head_link = UHCI_LP_TERM;
        bqh->elem_link = UHCI_LP_TERM;

        if (!done) {
            if (actual_len) *actual_len = total;
            return USB_BULK_ERR;
        }

        uint32_t batch_got = 0U;
        int short_pkt = 0;
        for (uint32_t i = 0; i < td_count; ++i) {
            uint32_t st = btds[i].status;
            if ((st & UHCI_TD_ACTIVE) != 0U) {
                break;
            }
            if ((st & UHCI_TD_STALLED) != 0U) {
                if (actual_len) *actual_len = total + batch_got;
                return USB_BULK_STALL;
            }
            if ((st & UHCI_TD_ERR_MASK) != 0U) {
                if (actual_len) *actual_len = total + batch_got;
                return USB_BULK_ERR;
            }
            uint32_t act = st & 0x7FFU;
            uint32_t got_p = (act == 0x7FFU) ? 0U : (act + 1U);
            if (got_p > td_exp[i]) got_p = td_exp[i];
            batch_got += got_p;
            ep->toggle ^= 1U;
            if (got_p < td_exp[i]) {
                short_pkt = 1;
                break;
            }
        }

        if (is_in && batch_got > 0U) {
            memcpy(ptr, uc->bounce, batch_got);
        }
        total += batch_got;
        if (chunk > 0U) {
            ptr += batch_got;
            rem -= chunk;
        }
        if (short_pkt) {
            break;
        }
    } while (rem > 0U);

    if (actual_len) {
        *actual_len = total;
    }
    return USB_BULK_OK;
}

static const usb_hc_ops_t g_uhci_ops = {
    .reset_port        = uhci_reset_port,
    .port_connected    = uhci_port_connected,
    .port_changed      = uhci_port_changed,
    .port_clear_change = uhci_port_clear_change,
    .alloc_device      = NULL,
    .free_device       = NULL,
    .set_address       = uhci_set_address,
    .update_ep0_mps    = NULL,
    .configure_ep      = uhci_configure_ep,
    .free_ep           = uhci_free_ep,
    .reset_ep          = NULL,
    .configure_hub     = NULL,
    .control_xfer      = uhci_control_xfer,
    .bulk_xfer         = uhci_bulk_xfer,
    .start_intr_in     = uhci_start_intr_in,
    .poll_intr_in      = uhci_poll_intr_in,
    .poll_events       = NULL,
};

static int uhci_init_one(const pci_device_t *pci) {
    uint64_t bar_base = 0;
    int is_io = 0;
    if (!pci_read_bar(pci, 4U, &bar_base, NULL, &is_io) || !is_io || bar_base == 0ULL) {
        return 0;
    }

    uint16_t io = (uint16_t)bar_base;
    pci_ensure_d0(pci);
    pci_enable_bus_master_io(pci);

    /* Disable legacy BIOS keyboard/mouse SMI emulation */
    pci_write16(pci->bus, pci->slot, pci->func, UHCI_PCI_LEGSUP, 0x8F00U);

    /* Global reset + HC reset */
    io_outw((uint16_t)(io + UHCI_CMD), UHCI_CMD_GRESET);
    usb_delay_ms(50U);
    io_outw((uint16_t)(io + UHCI_CMD), 0U);
    io_outw((uint16_t)(io + UHCI_CMD), UHCI_CMD_HCRESET);
    for (uint32_t t = 0; t < 100U; ++t) {
        if ((io_inw((uint16_t)(io + UHCI_CMD)) & UHCI_CMD_HCRESET) == 0U) break;
        usb_delay_ms(1U);
    }

    uhci_ctrl_t *uc = (uhci_ctrl_t *)kmalloc(sizeof(uhci_ctrl_t));
    if (!uc) {
        return 0;
    }
    memset(uc, 0, sizeof(*uc));
    uc->io = io;

    uc->fl_phys      = usb_dma_alloc_page(1);
    uc->qh_pool_phys = usb_dma_alloc_page(1);
    uc->td_pool_phys = usb_dma_alloc_page(1);
    uc->bounce_phys  = usb_dma_alloc_page(1);
    if (!uc->fl_phys || !uc->qh_pool_phys || !uc->td_pool_phys || !uc->bounce_phys) {
        goto fail;
    }

    uc->fl      = (uint32_t *)(uintptr_t)uc->fl_phys;
    uc->qh_pool = (uhci_qh_t *)(uintptr_t)uc->qh_pool_phys;
    uc->td_pool = (uhci_td_t *)(uintptr_t)uc->td_pool_phys;
    uc->bounce  = (uint8_t *)(uintptr_t)uc->bounce_phys;

    uc->intr_head      = &uc->qh_pool[0];
    uc->intr_head_phys = (uint32_t)uc->qh_pool_phys;
    uc->ctrl_qh        = &uc->qh_pool[1];
    uc->ctrl_qh_phys   = uc->intr_head_phys + sizeof(uhci_qh_t);

    uc->ctrl_qh->head_link = UHCI_LP_TERM;
    uc->ctrl_qh->elem_link = UHCI_LP_TERM;
    uc->intr_head->head_link = uc->ctrl_qh_phys | UHCI_LP_QH;
    uc->intr_head->elem_link = UHCI_LP_TERM;

    for (uint32_t i = 0; i < 1024U; ++i) {
        uc->fl[i] = uc->intr_head_phys | UHCI_LP_QH;
    }

    io_outw((uint16_t)(io + UHCI_INTR), 0U);
    io_outw((uint16_t)(io + UHCI_STS), 0xFFFFU);
    io_outw((uint16_t)(io + UHCI_FRNUM), 0U);
    io_outl((uint16_t)(io + UHCI_FRBASEADD), (uint32_t)uc->fl_phys);
    io_outb((uint16_t)(io + UHCI_SOFMOD), 64U);
    io_outw((uint16_t)(io + UHCI_CMD), UHCI_CMD_RS | UHCI_CMD_CF | UHCI_CMD_MAXP);

    usb_hc_t hc;
    memset(&hc, 0, sizeof(hc));
    hc.type = USB_HC_UHCI;
    hc.num_ports = 2U;
    hc.pci = *pci;
    hc.io_base = io;
    hc.ops = &g_uhci_ops;
    hc.priv = uc;

    return usb_register_hc(&hc) >= 0;

fail:
    usb_dma_free_page(uc->bounce_phys);
    usb_dma_free_page(uc->td_pool_phys);
    usb_dma_free_page(uc->qh_pool_phys);
    usb_dma_free_page(uc->fl_phys);
    kfree(uc);
    return 0;
}

int uhci_probe_all(void) {
    pci_device_t devs[USB_MAX_CONTROLLERS];
    int n = pci_find_class_progif(PCI_CLASS_SERIAL, PCI_SUBCLASS_USB,
                                  PCI_PROGIF_UHCI, devs, USB_MAX_CONTROLLERS);
    int ok = 0;
    for (int i = 0; i < n; ++i) {
        if (uhci_init_one(&devs[i])) {
            ++ok;
        }
    }
    return ok;
}
