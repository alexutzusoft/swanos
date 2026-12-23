#include "arch/irq.h"
#include "drivers/usb/usb.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);

/* Capability register offsets */
#define EHCI_CAP_CAPLENGTH   0x00U
#define EHCI_CAP_HCSPARAMS   0x04U
#define EHCI_CAP_HCCPARAMS   0x08U

/* Operational register offsets (from op_base) */
#define EHCI_OP_USBCMD       0x00U
#define EHCI_OP_USBSTS       0x04U
#define EHCI_OP_USBINTR      0x08U
#define EHCI_OP_FRINDEX      0x0CU
#define EHCI_OP_CTRLDSSEG    0x10U
#define EHCI_OP_PERIODICLIST 0x14U
#define EHCI_OP_ASYNCLIST    0x18U
#define EHCI_OP_CONFIGFLAG   0x40U
#define EHCI_OP_PORTSC_BASE  0x44U

/* USBCMD bits */
#define EHCI_CMD_RS          (1U << 0)
#define EHCI_CMD_HCRESET     (1U << 1)
#define EHCI_CMD_PSE         (1U << 4)
#define EHCI_CMD_ASE         (1U << 5)
#define EHCI_CMD_IAAD        (1U << 6)

/* USBSTS bits */
#define EHCI_STS_IAA         (1U << 5)
#define EHCI_STS_HCH         (1U << 12)

/* PORTSC bits */
#define EHCI_PS_CCS          (1U << 0)
#define EHCI_PS_CSC          (1U << 1)
#define EHCI_PS_PE           (1U << 2)
#define EHCI_PS_PEC          (1U << 3)
#define EHCI_PS_OCC          (1U << 5)
#define EHCI_PS_PR           (1U << 8)
#define EHCI_PS_LS_MASK      (3U << 10)
#define EHCI_PS_LS_KSTATE    (1U << 10)
#define EHCI_PS_PP           (1U << 12)
#define EHCI_PS_OWNER        (1U << 13)
#define EHCI_PS_RW1C         (EHCI_PS_CSC | EHCI_PS_PEC | EHCI_PS_OCC)

/* QH / qTD link type bits */
#define EHCI_LINK_TERM       (1U << 0)
#define EHCI_LINK_TYPE_QH    (1U << 1)

/* qTD token bits */
#define EHCI_QTD_PING        (1U << 0)
#define EHCI_QTD_ACTIVE      (1U << 7)
#define EHCI_QTD_HALTED      (1U << 6)
#define EHCI_QTD_ERR_MASK    (0x7CU)
#define EHCI_QTD_PID_OUT     (0U << 8)
#define EHCI_QTD_PID_IN      (1U << 8)
#define EHCI_QTD_PID_SETUP   (2U << 8)
#define EHCI_QTD_CERR(n)     ((uint32_t)(n) << 10)
#define EHCI_QTD_LEN(n)      ((uint32_t)(n) << 16)
#define EHCI_QTD_DT          (1U << 31)

#define EHCI_POOL_SIZE       32U
#define EHCI_MAX_INTR_EPS    16U

typedef struct __attribute__((packed, aligned(32))) {
    uint32_t next;
    uint32_t alt_next;
    uint32_t token;
    uint32_t buf[5];
    uint32_t pad[8]; /* Pad to 64 bytes for clean alignment */
} ehci_qtd_t;

typedef struct __attribute__((packed, aligned(32))) {
    uint32_t   horiz_link;
    uint32_t   ep_char;
    uint32_t   ep_cap;
    uint32_t   curr_qtd;
    uint32_t   next_qtd;
    uint32_t   alt_next_qtd;
    uint32_t   token;
    uint32_t   buf[5];
    uint32_t   pad[4]; /* Pad to 64 bytes */
} ehci_qh_t;

typedef struct {
    int         used;
    ehci_qh_t  *qh;
    uint32_t    qh_phys;
    ehci_qtd_t *qtd;
    uint32_t    qtd_phys;
    uint32_t    buf_phys;
    uint16_t    req_len;
} ehci_intr_ep_t;

typedef struct {
    volatile uint8_t *cap;
    volatile uint8_t *op;
    uint64_t          periodic_phys;
    uint32_t         *periodic_list;
    uint64_t          qh_pool_phys;
    ehci_qh_t        *qh_pool;
    uint64_t          qtd_pool_phys;
    ehci_qtd_t       *qtd_pool;
    uint64_t          bounce_phys;
    uint8_t          *bounce;
    ehci_qh_t        *async_head;
    uint32_t          async_head_phys;
    ehci_qh_t        *ctrl_qh;
    uint32_t          ctrl_qh_phys;
    ehci_qh_t        *intr_head;
    uint32_t          intr_head_phys;
    ehci_intr_ep_t    intr_eps[EHCI_MAX_INTR_EPS];
} ehci_ctrl_t;

static inline uint32_t ehci_r32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void ehci_w32(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(base + off) = v;
}

static uint32_t ehci_port_off(uint8_t port) {
    return EHCI_OP_PORTSC_BASE + (uint32_t)(port - 1U) * 4U;
}

static void ehci_bios_handoff(const pci_device_t *pci, volatile uint8_t *cap) {
    uint32_t hccp = ehci_r32(cap, EHCI_CAP_HCCPARAMS);
    uint8_t eecp = (uint8_t)((hccp >> 8) & 0xFFU);
    if (eecp < 0x40U) {
        return;
    }

    for (uint32_t iter = 0; iter < 16U; ++iter) {
        uint32_t val = pci_read32(pci->bus, pci->slot, pci->func, eecp);
        uint8_t id = (uint8_t)(val & 0xFFU);
        if (id == 1U) {
            if (val & (1U << 16)) {
                pci_write8(pci->bus, pci->slot, pci->func, (uint8_t)(eecp + 3U), 1U);
                for (uint32_t t = 0; t < 50U; ++t) {
                    if ((pci_read8(pci->bus, pci->slot, pci->func, (uint8_t)(eecp + 2U)) & 1U) == 0U) {
                        break;
                    }
                    usb_delay_ms(10U);
                }
            }
            /* Disable legacy SMI enables in USBLEGCTLSTS */
            pci_write32(pci->bus, pci->slot, pci->func, (uint8_t)(eecp + 4U), 0U);
            return;
        }
        eecp = (uint8_t)((val >> 8) & 0xFFU);
        if (eecp < 0x40U) {
            break;
        }
    }
}

static void ehci_qtd_fill_buf(ehci_qtd_t *qtd, uint32_t phys, uint16_t len) {
    qtd->buf[0] = phys;
    uint32_t page = phys & ~0xFFFU;
    for (int i = 1; i < 5; ++i) {
        qtd->buf[i] = page + (uint32_t)i * 0x1000U;
    }
    (void)len;
}

static int ehci_port_connected(usb_hc_t *hc, uint8_t port) {
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    uint32_t ps = ehci_r32(ec->op, ehci_port_off(port));
    if (ps & EHCI_PS_OWNER) {
        return 0; /* Handed off to companion controller */
    }
    return (ps & EHCI_PS_CCS) != 0U;
}

static int ehci_port_changed(usb_hc_t *hc, uint8_t port) {
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    uint32_t ps = ehci_r32(ec->op, ehci_port_off(port));
    return (ps & EHCI_PS_RW1C) != 0U;
}

static void ehci_port_clear_change(usb_hc_t *hc, uint8_t port) {
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    uint32_t po = ehci_port_off(port);
    uint32_t ps = ehci_r32(ec->op, po);
    ehci_w32(ec->op, po, ps);
}

static int ehci_reset_port(usb_hc_t *hc, uint8_t port, uint8_t *speed_out) {
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    uint32_t po = ehci_port_off(port);
    uint32_t ps = ehci_r32(ec->op, po);

    if ((ps & EHCI_PS_OWNER) != 0U || (ps & EHCI_PS_CCS) == 0U) {
        return 0;
    }

    /* Low-speed (K-state): immediately hand off to companion UHCI/OHCI */
    if ((ps & EHCI_PS_LS_MASK) == EHCI_PS_LS_KSTATE) {
        ehci_w32(ec->op, po, (ps & ~EHCI_PS_RW1C) | EHCI_PS_OWNER);
        return 0;
    }

    /* Reset port (must clear PE while asserting PR per EHCI spec) */
    uint32_t v = (ps & ~(EHCI_PS_RW1C | EHCI_PS_PE)) | EHCI_PS_PR;
    ehci_w32(ec->op, po, v);
    usb_delay_ms(50U);

    v = ehci_r32(ec->op, po) & ~(EHCI_PS_RW1C | EHCI_PS_PR);
    ehci_w32(ec->op, po, v);

    for (uint32_t t = 0; t < 50U; ++t) {
        usb_delay_ms(2U);
        ps = ehci_r32(ec->op, po);
        if ((ps & EHCI_PS_PR) == 0U) {
            break;
        }
    }

    if ((ps & EHCI_PS_PE) == 0U) {
        /* Full-speed device: release to companion controller */
        ehci_w32(ec->op, po, (ps & ~EHCI_PS_RW1C) | EHCI_PS_OWNER);
        return 0;
    }

    *speed_out = USB_SPEED_HIGH;
    return 1;
}

static uint32_t ehci_speed_enc(uint8_t speed) {
    switch (speed) {
    case USB_SPEED_LOW:  return 1U;
    case USB_SPEED_FULL: return 0U;
    default:             return 2U; /* High-speed */
    }
}

static int ehci_set_address(usb_hc_t *hc, usb_device_t *dev, uint8_t addr) {
    (void)hc;
    return usb_control_xfer(dev, USB_RT_DIR_OUT | USB_RT_TYPE_STD | USB_RT_RECIP_DEV,
                            USB_REQ_SET_ADDRESS, addr, 0U, NULL, 0U);
}

static int ehci_control_xfer(usb_hc_t *hc, usb_device_t *dev,
                             const usb_setup_t *setup, void *data, uint16_t len) {
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    if (!setup || len > SWANOS_PAGE_SIZE) {
        return 0;
    }

    int is_in = (setup->bmRequestType & USB_RT_DIR_IN) != 0U;
    uint32_t setup_phys = (uint32_t)ec->bounce_phys;
    uint32_t data_phys  = (uint32_t)(ec->bounce_phys + 64U);
    memcpy(ec->bounce, setup, sizeof(*setup));
    if (len > 0U && data && !is_in) {
        memcpy(ec->bounce + 64U, data, len);
    }

    ehci_qtd_t *q_setup  = &ec->qtd_pool[0];
    ehci_qtd_t *q_data   = &ec->qtd_pool[1];
    ehci_qtd_t *q_status = &ec->qtd_pool[2];
    memset(q_setup,  0, sizeof(*q_setup));
    memset(q_data,   0, sizeof(*q_data));
    memset(q_status, 0, sizeof(*q_status));

    uint32_t q_setup_p  = (uint32_t)ec->qtd_pool_phys;
    uint32_t q_data_p   = q_setup_p + sizeof(ehci_qtd_t);
    uint32_t q_status_p = q_data_p  + sizeof(ehci_qtd_t);

    q_setup->next     = (len > 0U) ? q_data_p : q_status_p;
    q_setup->alt_next = EHCI_LINK_TERM;
    q_setup->token    = EHCI_QTD_ACTIVE | EHCI_QTD_PID_SETUP | EHCI_QTD_CERR(3) | EHCI_QTD_LEN(8);
    ehci_qtd_fill_buf(q_setup, setup_phys, 8U);

    if (len > 0U) {
        q_data->next     = q_status_p;
        q_data->alt_next = EHCI_LINK_TERM;
        q_data->token    = EHCI_QTD_ACTIVE | EHCI_QTD_DT |
                           (is_in ? EHCI_QTD_PID_IN : EHCI_QTD_PID_OUT) |
                           EHCI_QTD_CERR(3) | EHCI_QTD_LEN(len);
        ehci_qtd_fill_buf(q_data, data_phys, len);
    }

    q_status->next     = EHCI_LINK_TERM;
    q_status->alt_next = EHCI_LINK_TERM;
    q_status->token    = EHCI_QTD_ACTIVE | EHCI_QTD_DT |
                         ((len > 0U && is_in) ? EHCI_QTD_PID_OUT : EHCI_QTD_PID_IN) |
                         EHCI_QTD_CERR(3);

    ehci_qh_t *qh = ec->ctrl_qh;
    memset(qh, 0, sizeof(*qh));
    qh->horiz_link = ec->async_head_phys | EHCI_LINK_TYPE_QH;
    uint32_t ep_char = (uint32_t)dev->address |
                       (ehci_speed_enc(dev->speed) << 12) |
                       (1U << 14) | /* DTC */
                       ((uint32_t)dev->ep0_mps << 16) |
                       (1U << 28); /* RL = 1? Set 0 for HS or 4 */
    ep_char &= ~(0xFU << 28);
    ep_char |= (4U << 28);
    if (dev->speed != USB_SPEED_HIGH) {
        ep_char |= (1U << 27); /* Control Endpoint flag for LS/FS behind TT */
    }
    qh->ep_char = ep_char;
    uint32_t ep_cap = (1U << 30); /* Mult = 1 */
    if (dev->speed != USB_SPEED_HIGH && dev->tt_hub_addr != 0U) {
        ep_cap |= ((uint32_t)dev->tt_hub_addr << 16) | ((uint32_t)dev->tt_port << 23);
    }
    qh->ep_cap       = ep_cap;
    qh->next_qtd     = q_setup_p;
    qh->alt_next_qtd = EHCI_LINK_TERM;

    __asm__ volatile("" ::: "memory");
    ec->async_head->horiz_link = ec->ctrl_qh_phys | EHCI_LINK_TYPE_QH;

    int ok = 0;
    for (uint32_t t = 0; t < 2000U; ++t) {
        uint32_t st = q_status->token;
        if ((st & EHCI_QTD_ACTIVE) == 0U) {
            ok = (st & EHCI_QTD_HALTED) == 0U;
            break;
        }
        if ((q_setup->token & EHCI_QTD_HALTED) || (len > 0U && (q_data->token & EHCI_QTD_HALTED))) {
            ok = 0;
            break;
        }
        if ((t & 0x3FU) == 0x3FU) {
            usb_delay_ms(1U);
        } else {
            __asm__ volatile("pause");
        }
    }

    /* Unlink control QH from async list */
    ec->async_head->horiz_link = ec->async_head_phys | EHCI_LINK_TYPE_QH;
    usb_delay_ms(1U);

    if (ok && len > 0U && data && is_in) {
        memcpy(data, ec->bounce + 64U, len);
    }
    return ok;
}

static int ehci_configure_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    if (ep->type == USB_EP_TYPE_BULK) {
        ep->toggle = 0U;
        ep->hc_priv = NULL;
        return 1;
    }
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    ehci_intr_ep_t *ie = NULL;
    uint32_t idx = 0U;
    for (uint32_t i = 0; i < EHCI_MAX_INTR_EPS; ++i) {
        if (!ec->intr_eps[i].used) {
            ie = &ec->intr_eps[i];
            idx = i;
            break;
        }
    }
    if (!ie) {
        return 0;
    }

    memset(ie, 0, sizeof(*ie));
    ie->used = 1;
    ie->qh = &ec->qh_pool[2U + idx];
    ie->qh_phys = (uint32_t)(ec->qh_pool_phys + (uint64_t)(2U + idx) * sizeof(ehci_qh_t));
    ie->qtd = &ec->qtd_pool[4U + idx];
    ie->qtd_phys = (uint32_t)(ec->qtd_pool_phys + (uint64_t)(4U + idx) * sizeof(ehci_qtd_t));

    memset(ie->qh, 0, sizeof(*ie->qh));
    uint32_t ep_num = (uint32_t)(ep->addr & 0x0FU);
    uint32_t ep_char = (uint32_t)dev->address |
                       (ep_num << 8) |
                       (ehci_speed_enc(dev->speed) << 12) |
                       ((uint32_t)ep->max_packet << 16);
    uint32_t ep_cap = (1U << 30) | 0x01U; /* Mult=1, S-mask=uframe 0 */
    if (dev->speed != USB_SPEED_HIGH && dev->tt_hub_addr != 0U) {
        ep_cap |= (0x1CU << 8) | /* C-mask uframes 2,3,4 */
                  ((uint32_t)dev->tt_hub_addr << 16) |
                  ((uint32_t)dev->tt_port << 23);
    }
    ie->qh->ep_char      = ep_char;
    ie->qh->ep_cap       = ep_cap;
    ie->qh->next_qtd     = EHCI_LINK_TERM;
    ie->qh->alt_next_qtd = EHCI_LINK_TERM;
    ie->qh->horiz_link   = ec->intr_head->horiz_link;
    __asm__ volatile("" ::: "memory");
    ec->intr_head->horiz_link = ie->qh_phys | EHCI_LINK_TYPE_QH;

    ep->hc_priv = ie;
    return 1;
}

static void ehci_free_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    (void)dev;
    if (ep->type == USB_EP_TYPE_BULK) {
        ep->hc_priv = NULL;
        return;
    }
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    ehci_intr_ep_t *ie = (ehci_intr_ep_t *)ep->hc_priv;
    if (!ec || !ie || !ie->used) {
        return;
    }
    /* Unlink QH from periodic interrupt chain */
    ehci_qh_t *prev = ec->intr_head;
    while (prev && (prev->horiz_link & EHCI_LINK_TERM) == 0U) {
        uint32_t next_p = prev->horiz_link & ~0x1FU;
        if (next_p == ie->qh_phys) {
            prev->horiz_link = ie->qh->horiz_link;
            break;
        }
        ehci_qh_t *next = (ehci_qh_t *)(uintptr_t)next_p;
        if (next == prev) break;
        prev = next;
    }
    ie->qh->next_qtd = EHCI_LINK_TERM;
    ie->used = 0;
    ep->hc_priv = NULL;
}

static void ehci_free_device(usb_hc_t *hc, usb_device_t *dev) {
    (void)hc;
    (void)dev;
}

static int ehci_start_intr_in(usb_hc_t *hc, usb_device_t *dev,
                              usb_endpoint_t *ep, void *buf, uint16_t len) {
    (void)hc;
    (void)dev;
    ehci_intr_ep_t *ie = (ehci_intr_ep_t *)ep->hc_priv;
    if (!ie || !buf || len == 0U) {
        return 0;
    }

    ie->req_len = len;
    ie->buf_phys = (uint32_t)(uintptr_t)buf;
    memset(ie->qtd, 0, sizeof(*ie->qtd));
    ie->qtd->next     = EHCI_LINK_TERM;
    ie->qtd->alt_next = EHCI_LINK_TERM;
    ie->qtd->token    = EHCI_QTD_ACTIVE | EHCI_QTD_PID_IN |
                        EHCI_QTD_CERR(3) | EHCI_QTD_LEN(len) |
                        (ep->toggle ? EHCI_QTD_DT : 0U);
    ehci_qtd_fill_buf(ie->qtd, ie->buf_phys, len);

    ie->qh->token &= ~EHCI_QTD_HALTED;
    ie->qh->alt_next_qtd = EHCI_LINK_TERM;
    __asm__ volatile("" ::: "memory");
    ie->qh->next_qtd = ie->qtd_phys;
    return 1;
}

static int ehci_poll_intr_in(usb_hc_t *hc, usb_device_t *dev,
                             usb_endpoint_t *ep, uint16_t *actual_len) {
    (void)hc;
    (void)dev;
    ehci_intr_ep_t *ie = (ehci_intr_ep_t *)ep->hc_priv;
    if (!ie) {
        return 0;
    }
    uint32_t tok = ie->qtd->token;
    if (tok & EHCI_QTD_ACTIVE) {
        return 0;
    }
    if (tok & EHCI_QTD_HALTED) {
        return -1;
    }
    uint32_t remain = (tok >> 16) & 0x7FFFU;
    uint32_t got = (remain <= ie->req_len) ? (uint32_t)(ie->req_len - remain) : 0U;
    ep->toggle = (uint8_t)((tok >> 31) & 1U);
    if (actual_len) *actual_len = (uint16_t)got;
    return 1;
}

static void ehci_wait_async_advance(ehci_ctrl_t *ec) {
    ehci_w32(ec->op, EHCI_OP_USBSTS, EHCI_STS_IAA);
    ehci_w32(ec->op, EHCI_OP_USBCMD, ehci_r32(ec->op, EHCI_OP_USBCMD) | EHCI_CMD_IAAD);
    for (uint32_t t = 0; t < 2000U; ++t) {
        if ((ehci_r32(ec->op, EHCI_OP_USBSTS) & EHCI_STS_IAA) != 0U) {
            ehci_w32(ec->op, EHCI_OP_USBSTS, EHCI_STS_IAA);
            return;
        }
        __asm__ volatile("pause");
    }
    usb_delay_ms(1U);
}

static int ehci_bulk_xfer(usb_hc_t *hc, usb_device_t *dev,
                          usb_endpoint_t *ep, void *data, uint32_t len,
                          uint32_t *actual_len, uint32_t timeout_ms) {
    ehci_ctrl_t *ec = (ehci_ctrl_t *)hc->priv;
    if (actual_len) {
        *actual_len = 0U;
    }
    if (!ec || !ep || (len > 0U && !data)) {
        return USB_BULK_ERR;
    }

    int is_in = (ep->addr & 0x80U) != 0U;
    uint32_t ep_num = (uint32_t)(ep->addr & 0x0FU);
    uint8_t *ptr = (uint8_t *)data;
    uint32_t rem = len;
    uint32_t total = 0U;
    uint32_t per_wait = (timeout_ms > 0U) ? timeout_ms : 5000U;

    ehci_qh_t *qh = &ec->qh_pool[30];
    uint32_t qh_phys = (uint32_t)(ec->qh_pool_phys + 30ULL * sizeof(ehci_qh_t));
    ehci_qtd_t *qtd = &ec->qtd_pool[3];
    uint32_t qtd_phys = (uint32_t)(ec->qtd_pool_phys + 3ULL * sizeof(ehci_qtd_t));
    uint32_t buf_phys = (uint32_t)ec->bounce_phys;

    do {
        uint32_t chunk = (rem > SWANOS_PAGE_SIZE) ? SWANOS_PAGE_SIZE : rem;
        if (!is_in && chunk > 0U) {
            memcpy(ec->bounce, ptr, chunk);
        }

        memset(qtd, 0, sizeof(*qtd));
        qtd->next     = EHCI_LINK_TERM;
        qtd->alt_next = EHCI_LINK_TERM;
        qtd->token    = EHCI_QTD_ACTIVE |
                        (is_in ? EHCI_QTD_PID_IN : EHCI_QTD_PID_OUT) |
                        EHCI_QTD_CERR(3) | EHCI_QTD_LEN(chunk) |
                        (ep->toggle ? EHCI_QTD_DT : 0U);
        ehci_qtd_fill_buf(qtd, buf_phys, (uint16_t)chunk);

        memset(qh, 0, sizeof(*qh));
        qh->horiz_link = ec->async_head_phys | EHCI_LINK_TYPE_QH;
        uint32_t ep_char = (uint32_t)dev->address |
                           (ep_num << 8) |
                           (ehci_speed_enc(dev->speed) << 12) |
                           (1U << 14) | /* DTC */
                           ((uint32_t)ep->max_packet << 16) |
                           (4U << 28);  /* RL = 4 */
        qh->ep_char = ep_char;
        uint32_t ep_cap = (1U << 30); /* Mult = 1 */
        if (dev->speed != USB_SPEED_HIGH && dev->tt_hub_addr != 0U) {
            ep_cap |= ((uint32_t)dev->tt_hub_addr << 16) | ((uint32_t)dev->tt_port << 23);
        }
        qh->ep_cap       = ep_cap;
        qh->next_qtd     = qtd_phys;
        qh->alt_next_qtd = EHCI_LINK_TERM;

        __asm__ volatile("" ::: "memory");
        ec->async_head->horiz_link = qh_phys | EHCI_LINK_TYPE_QH;

        int done = 0;
        uint32_t tok = 0U;
        int use_pit = (pit_get_hz() != 0U);
        uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)per_wait) : 0ULL;
        for (uint32_t t = 0; t < 20000000U; ++t) {
            tok = *(volatile uint32_t *)&qtd->token;
            if ((tok & EHCI_QTD_ACTIVE) == 0U) {
                done = 1;
                break;
            }
            if (use_pit && (t & 0xFFU) == 0xFFU && pit_get_uptime_ms() >= deadline) {
                break;
            }
            __asm__ volatile("pause");
        }

        ec->async_head->horiz_link = ec->async_head_phys | EHCI_LINK_TYPE_QH;
        ehci_wait_async_advance(ec);

        if (!done) {
            if (actual_len) *actual_len = total;
            return USB_BULK_ERR;
        }
        if ((tok & EHCI_QTD_HALTED) != 0U) {
            if (actual_len) *actual_len = total;
            /* No bus error bits (0x38) -> device STALL. */
            return ((tok & 0x38U) == 0U) ? USB_BULK_STALL : USB_BULK_ERR;
        }

        uint32_t remain = (tok >> 16) & 0x7FFFU;
        uint32_t got = (remain <= chunk) ? (chunk - remain) : 0U;
        ep->toggle = (uint8_t)((tok >> 31) & 1U);
        if (is_in && got > 0U) {
            memcpy(ptr, ec->bounce, got);
        }
        total += got;
        if (chunk > 0U) {
            ptr += got;
            rem -= chunk;
        }
        if (got < chunk) {
            break;
        }
    } while (rem > 0U);

    if (actual_len) {
        *actual_len = total;
    }
    return USB_BULK_OK;
}

static const usb_hc_ops_t g_ehci_ops = {
    .reset_port        = ehci_reset_port,
    .port_connected    = ehci_port_connected,
    .port_changed      = ehci_port_changed,
    .port_clear_change = ehci_port_clear_change,
    .alloc_device      = NULL,
    .free_device       = ehci_free_device,
    .set_address       = ehci_set_address,
    .update_ep0_mps    = NULL,
    .configure_ep      = ehci_configure_ep,
    .free_ep           = ehci_free_ep,
    .reset_ep          = NULL,
    .control_xfer      = ehci_control_xfer,
    .bulk_xfer         = ehci_bulk_xfer,
    .start_intr_in     = ehci_start_intr_in,
    .poll_intr_in      = ehci_poll_intr_in,
    .poll_events       = NULL,
};

static int ehci_init_one(const pci_device_t *pci) {
    uint64_t bar_base = 0, bar_size = 0;
    int is_io = 0;
    if (!pci_read_bar(pci, 0U, &bar_base, &bar_size, &is_io) || is_io) {
        return 0;
    }
    if (bar_size == 0ULL || bar_size < 0x1000ULL) {
        bar_size = 0x1000ULL;
    }

    volatile uint8_t *cap = (volatile uint8_t *)usb_mmio_map(bar_base, bar_size);
    if (!cap) {
        return 0;
    }

    pci_ensure_d0(pci);
    pci_enable_bus_master_mmio(pci);
    ehci_bios_handoff(pci, cap);

    ehci_ctrl_t *ec = (ehci_ctrl_t *)kmalloc(sizeof(ehci_ctrl_t));
    if (!ec) {
        return 0;
    }
    memset(ec, 0, sizeof(*ec));
    ec->cap = cap;
    ec->op = cap + *(volatile uint8_t *)(cap + EHCI_CAP_CAPLENGTH);

    /* Halt & reset */
    ehci_w32(ec->op, EHCI_OP_USBCMD, ehci_r32(ec->op, EHCI_OP_USBCMD) & ~EHCI_CMD_RS);
    for (uint32_t t = 0; t < 100U; ++t) {
        if (ehci_r32(ec->op, EHCI_OP_USBSTS) & EHCI_STS_HCH) break;
        usb_delay_ms(1U);
    }
    ehci_w32(ec->op, EHCI_OP_USBCMD, EHCI_CMD_HCRESET);
    for (uint32_t t = 0; t < 200U; ++t) {
        if ((ehci_r32(ec->op, EHCI_OP_USBCMD) & EHCI_CMD_HCRESET) == 0U) break;
        usb_delay_ms(1U);
    }

    ec->periodic_phys = usb_dma_alloc_page(1);
    ec->qh_pool_phys  = usb_dma_alloc_page(1);
    ec->qtd_pool_phys = usb_dma_alloc_page(1);
    ec->bounce_phys   = usb_dma_alloc_page(1);
    if (!ec->periodic_phys || !ec->qh_pool_phys || !ec->qtd_pool_phys || !ec->bounce_phys) {
        goto fail;
    }

    ec->periodic_list = (uint32_t *)(uintptr_t)ec->periodic_phys;
    ec->qh_pool       = (ehci_qh_t *)(uintptr_t)ec->qh_pool_phys;
    ec->qtd_pool      = (ehci_qtd_t *)(uintptr_t)ec->qtd_pool_phys;
    ec->bounce        = (uint8_t *)(uintptr_t)ec->bounce_phys;

    /* Async head (dummy QH, H-bit set) + control QH */
    ec->async_head      = &ec->qh_pool[0];
    ec->async_head_phys = (uint32_t)ec->qh_pool_phys;
    ec->ctrl_qh         = &ec->qh_pool[1];
    ec->ctrl_qh_phys    = ec->async_head_phys + sizeof(ehci_qh_t);

    ec->async_head->horiz_link   = ec->async_head_phys | EHCI_LINK_TYPE_QH;
    ec->async_head->ep_char      = (1U << 15); /* H = head of reclamation list */
    ec->async_head->next_qtd     = EHCI_LINK_TERM;
    ec->async_head->alt_next_qtd = EHCI_LINK_TERM;
    ec->async_head->token        = EHCI_QTD_HALTED;

    /* Periodic interrupt head QH linked from all 1024 frame list entries */
    ec->intr_head      = &ec->qh_pool[31];
    ec->intr_head_phys = (uint32_t)(ec->qh_pool_phys + 31ULL * sizeof(ehci_qh_t));
    ec->intr_head->horiz_link   = EHCI_LINK_TERM;
    ec->intr_head->next_qtd     = EHCI_LINK_TERM;
    ec->intr_head->alt_next_qtd = EHCI_LINK_TERM;
    ec->intr_head->token        = EHCI_QTD_HALTED;

    for (uint32_t i = 0; i < 1024U; ++i) {
        ec->periodic_list[i] = ec->intr_head_phys | EHCI_LINK_TYPE_QH;
    }

    ehci_w32(ec->op, EHCI_OP_USBINTR, 0U);
    ehci_w32(ec->op, EHCI_OP_CTRLDSSEG, 0U);
    ehci_w32(ec->op, EHCI_OP_FRINDEX, 0U);
    ehci_w32(ec->op, EHCI_OP_PERIODICLIST, (uint32_t)ec->periodic_phys);
    ehci_w32(ec->op, EHCI_OP_ASYNCLIST, ec->async_head_phys);
    ehci_w32(ec->op, EHCI_OP_USBCMD,
             EHCI_CMD_RS | EHCI_CMD_ASE | EHCI_CMD_PSE | (8U << 16));
    ehci_w32(ec->op, EHCI_OP_CONFIGFLAG, 1U);

    uint32_t num_ports = ehci_r32(cap, EHCI_CAP_HCSPARAMS) & 0x0FU;
    if (num_ports > USB_MAX_ROOT_PORTS) num_ports = USB_MAX_ROOT_PORTS;
    for (uint32_t p = 1U; p <= num_ports; ++p) {
        uint32_t po = ehci_port_off((uint8_t)p);
        uint32_t pv = ehci_r32(ec->op, po);
        ehci_w32(ec->op, po, (pv & ~EHCI_PS_RW1C) | EHCI_PS_PP);
    }

    usb_hc_t hc;
    memset(&hc, 0, sizeof(hc));
    hc.type = USB_HC_EHCI;
    hc.num_ports = (uint8_t)num_ports;
    hc.pci = *pci;
    hc.mmio = cap;
    hc.ops = &g_ehci_ops;
    hc.priv = ec;

    return usb_register_hc(&hc) >= 0;

fail:
    usb_dma_free_page(ec->bounce_phys);
    usb_dma_free_page(ec->qtd_pool_phys);
    usb_dma_free_page(ec->qh_pool_phys);
    usb_dma_free_page(ec->periodic_phys);
    kfree(ec);
    return 0;
}

int ehci_probe_all(void) {
    pci_device_t devs[USB_MAX_CONTROLLERS];
    int n = pci_find_class_progif(PCI_CLASS_SERIAL, PCI_SUBCLASS_USB,
                                  PCI_PROGIF_EHCI, devs, USB_MAX_CONTROLLERS);
    int ok = 0;
    for (int i = 0; i < n; ++i) {
        if (ehci_init_one(&devs[i])) {
            ++ok;
        }
    }
    return ok;
}
