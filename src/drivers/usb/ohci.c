#include "arch/irq.h"
#include "drivers/usb/usb.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);

/* OHCI operational register offsets */
#define OHCI_CONTROL          0x04U
#define OHCI_CMD_STATUS       0x08U
#define OHCI_INT_ENABLE       0x10U
#define OHCI_INT_DISABLE      0x14U
#define OHCI_HCCA             0x18U
#define OHCI_CTRL_HEAD_ED     0x20U
#define OHCI_BULK_HEAD_ED     0x28U
#define OHCI_BULK_CUR_ED      0x2CU
#define OHCI_FM_INTERVAL      0x34U
#define OHCI_PERIODIC_START   0x40U
#define OHCI_RH_DESC_A        0x48U
#define OHCI_RH_STATUS        0x50U
#define OHCI_RH_PORT_STATUS   0x54U

/* HcControl bits */
#define OHCI_CTRL_PLE         (1U << 2)
#define OHCI_CTRL_CLE         (1U << 4)
#define OHCI_CTRL_BLE         (1U << 5)
#define OHCI_CTRL_HCFS_OPER   (2U << 6)
#define OHCI_CTRL_IR          (1U << 8)

/* HcCommandStatus bits */
#define OHCI_CS_HCR           (1U << 0)
#define OHCI_CS_CLF           (1U << 1)
#define OHCI_CS_BLF           (1U << 2)
#define OHCI_CS_OCR           (1U << 3)

/* HcRhPortStatus bits */
#define OHCI_PS_CCS           (1U << 0)
#define OHCI_PS_PES           (1U << 1)
#define OHCI_PS_PRS           (1U << 4)
#define OHCI_PS_PPS           (1U << 8)
#define OHCI_PS_LSDA          (1U << 9)
#define OHCI_PS_CSC           (1U << 16)
#define OHCI_PS_PESC          (1U << 17)
#define OHCI_PS_PRSC          (1U << 20)
#define OHCI_PS_CHANGES       (OHCI_PS_CSC | OHCI_PS_PESC | OHCI_PS_PRSC)

/* TD control bits */
#define OHCI_TD_ROUNDING      (1U << 18)
#define OHCI_TD_PID_SETUP     (0U << 19)
#define OHCI_TD_PID_OUT       (1U << 19)
#define OHCI_TD_PID_IN        (2U << 19)
#define OHCI_TD_NO_INT        (7U << 21)
#define OHCI_TD_DT_DATA0      (2U << 24)
#define OHCI_TD_DT_DATA1      (3U << 24)
#define OHCI_TD_CC_NOT_ACC    (0xFU << 28)
#define OHCI_TD_CC_GET(v)     (((v) >> 28) & 0x0FU)

#define OHCI_MAX_INTR_EPS     16U

typedef struct __attribute__((packed, aligned(256))) {
    uint32_t int_table[32];
    uint16_t frame_num;
    uint16_t pad;
    uint32_t done_head;
    uint8_t  reserved[116];
} ohci_hcca_t;

typedef struct __attribute__((packed, aligned(16))) {
    uint32_t flags;
    uint32_t tail_td;
    uint32_t head_td;
    uint32_t next_ed;
} ohci_ed_t;

typedef struct __attribute__((packed, aligned(16))) {
    uint32_t flags;
    uint32_t cur_buf;
    uint32_t next_td;
    uint32_t buf_end;
} ohci_td_t;

typedef struct {
    int        used;
    ohci_ed_t *ed;
    uint32_t   ed_phys;
    ohci_td_t *td;
    uint32_t   td_phys;
    ohci_td_t *dummy;
    uint32_t   dummy_phys;
    uint32_t   buf_phys;
    uint16_t   req_len;
} ohci_intr_ep_t;

typedef struct {
    volatile uint8_t *mmio;
    uint64_t          hcca_phys;
    ohci_hcca_t      *hcca;
    uint64_t          ed_pool_phys;
    ohci_ed_t        *ed_pool;
    uint64_t          td_pool_phys;
    ohci_td_t        *td_pool;
    uint64_t          bounce_phys;
    uint8_t          *bounce;
    ohci_intr_ep_t    intr_eps[OHCI_MAX_INTR_EPS];
    uint32_t          intr_chain_phys;
} ohci_ctrl_t;

static inline uint32_t ohci_r32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void ohci_w32(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(base + off) = v;
}

static uint32_t ohci_port_off(uint8_t port) {
    return OHCI_RH_PORT_STATUS + (uint32_t)(port - 1U) * 4U;
}

static int ohci_port_connected(usb_hc_t *hc, uint8_t port) {
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    return (ohci_r32(oc->mmio, ohci_port_off(port)) & OHCI_PS_CCS) != 0U;
}

static int ohci_port_changed(usb_hc_t *hc, uint8_t port) {
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    return (ohci_r32(oc->mmio, ohci_port_off(port)) & OHCI_PS_CHANGES) != 0U;
}

static void ohci_port_clear_change(usb_hc_t *hc, uint8_t port) {
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    ohci_w32(oc->mmio, ohci_port_off(port), OHCI_PS_CHANGES);
}

static int ohci_reset_port(usb_hc_t *hc, uint8_t port, uint8_t *speed_out) {
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    uint32_t po = ohci_port_off(port);
    uint32_t ps = ohci_r32(oc->mmio, po);
    if ((ps & OHCI_PS_CCS) == 0U) {
        return 0;
    }

    ohci_w32(oc->mmio, po, OHCI_PS_PRS);
    int ok = 0;
    for (uint32_t t = 0; t < 100U; ++t) {
        usb_delay_ms(2U);
        ps = ohci_r32(oc->mmio, po);
        if ((ps & OHCI_PS_PRSC) != 0U || (ps & OHCI_PS_PRS) == 0U) {
            ok = (ps & OHCI_PS_PES) != 0U;
            break;
        }
    }
    ohci_w32(oc->mmio, po, OHCI_PS_PRSC);
    if (!ok) {
        return 0;
    }
    *speed_out = (ps & OHCI_PS_LSDA) ? USB_SPEED_LOW : USB_SPEED_FULL;
    return 1;
}

static int ohci_set_address(usb_hc_t *hc, usb_device_t *dev, uint8_t addr) {
    (void)hc;
    return usb_control_xfer(dev, USB_RT_DIR_OUT | USB_RT_TYPE_STD | USB_RT_RECIP_DEV,
                            USB_REQ_SET_ADDRESS, addr, 0U, NULL, 0U);
}

static int ohci_control_xfer(usb_hc_t *hc, usb_device_t *dev,
                             const usb_setup_t *setup, void *data, uint16_t len) {
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    if (!setup || len > SWANOS_PAGE_SIZE) {
        return 0;
    }

    int is_in = (setup->bmRequestType & USB_RT_DIR_IN) != 0U;
    uint32_t setup_phys = (uint32_t)oc->bounce_phys;
    uint32_t data_phys  = (uint32_t)(oc->bounce_phys + 64U);
    memcpy(oc->bounce, setup, sizeof(*setup));
    if (len > 0U && data && !is_in) {
        memcpy(oc->bounce + 64U, data, len);
    }

    ohci_ed_t *ed = &oc->ed_pool[0];
    ohci_td_t *t_setup  = &oc->td_pool[0];
    ohci_td_t *t_data   = &oc->td_pool[1];
    ohci_td_t *t_status = &oc->td_pool[2];
    ohci_td_t *t_dummy  = &oc->td_pool[3];

    uint32_t td_base  = (uint32_t)oc->td_pool_phys;
    uint32_t p_setup  = td_base;
    uint32_t p_data   = td_base + sizeof(ohci_td_t);
    uint32_t p_status = td_base + 2U * sizeof(ohci_td_t);
    uint32_t p_dummy  = td_base + 3U * sizeof(ohci_td_t);

    memset(t_setup,  0, sizeof(*t_setup));
    memset(t_data,   0, sizeof(*t_data));
    memset(t_status, 0, sizeof(*t_status));
    memset(t_dummy,  0, sizeof(*t_dummy));

    t_setup->flags   = OHCI_TD_PID_SETUP | OHCI_TD_NO_INT | OHCI_TD_DT_DATA0 | OHCI_TD_CC_NOT_ACC;
    t_setup->cur_buf = setup_phys;
    t_setup->buf_end = setup_phys + 7U;
    t_setup->next_td = (len > 0U) ? p_data : p_status;

    if (len > 0U) {
        t_data->flags   = OHCI_TD_ROUNDING |
                          (is_in ? OHCI_TD_PID_IN : OHCI_TD_PID_OUT) |
                          OHCI_TD_NO_INT | OHCI_TD_DT_DATA1 | OHCI_TD_CC_NOT_ACC;
        t_data->cur_buf = data_phys;
        t_data->buf_end = data_phys + len - 1U;
        t_data->next_td = p_status;
    }

    t_status->flags   = ((len > 0U && is_in) ? OHCI_TD_PID_OUT : OHCI_TD_PID_IN) |
                        OHCI_TD_NO_INT | OHCI_TD_DT_DATA1 | OHCI_TD_CC_NOT_ACC;
    t_status->cur_buf = 0U;
    t_status->buf_end = 0U;
    t_status->next_td = p_dummy;

    uint32_t speed_bit = (dev->speed == USB_SPEED_LOW) ? (1U << 13) : 0U;
    ed->flags   = (uint32_t)dev->address | speed_bit | ((uint32_t)dev->ep0_mps << 16);
    ed->tail_td = p_dummy;
    ed->head_td = p_setup;
    ed->next_ed = 0U;

    __asm__ volatile("" ::: "memory");
    ohci_w32(oc->mmio, OHCI_CTRL_HEAD_ED, (uint32_t)oc->ed_pool_phys);
    ohci_w32(oc->mmio, OHCI_CMD_STATUS, OHCI_CS_CLF);

    int ok = 0;
    for (uint32_t t = 0; t < 2000U; ++t) {
        uint32_t head = ed->head_td;
        if (head & 1U) {
            ok = 0;
            break;
        }
        if ((head & ~0xFU) == p_dummy) {
            ok = (OHCI_TD_CC_GET(t_status->flags) == 0U);
            break;
        }
        if ((t & 0x3FU) == 0x3FU) {
            usb_delay_ms(1U);
        } else {
            __asm__ volatile("pause");
        }
    }

    ohci_w32(oc->mmio, OHCI_CTRL_HEAD_ED, 0U);
    if (ok && len > 0U && data && is_in) {
        memcpy(data, oc->bounce + 64U, len);
    }
    return ok;
}

static int ohci_configure_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    if (ep->type == USB_EP_TYPE_BULK) {
        ep->toggle = 0U;
        ep->hc_priv = NULL;
        return 1;
    }
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    ohci_intr_ep_t *ie = NULL;
    uint32_t idx = 0U;
    for (uint32_t i = 0; i < OHCI_MAX_INTR_EPS; ++i) {
        if (!oc->intr_eps[i].used) {
            ie = &oc->intr_eps[i];
            idx = i;
            break;
        }
    }
    if (!ie) {
        return 0;
    }

    memset(ie, 0, sizeof(*ie));
    ie->used = 1;
    ie->ed = &oc->ed_pool[1U + idx];
    ie->ed_phys = (uint32_t)(oc->ed_pool_phys + (uint64_t)(1U + idx) * sizeof(ohci_ed_t));
    ie->td = &oc->td_pool[4U + idx * 2U];
    ie->td_phys = (uint32_t)(oc->td_pool_phys + (uint64_t)(4U + idx * 2U) * sizeof(ohci_td_t));
    ie->dummy = &oc->td_pool[5U + idx * 2U];
    ie->dummy_phys = ie->td_phys + sizeof(ohci_td_t);

    memset(ie->dummy, 0, sizeof(*ie->dummy));
    uint32_t ep_num = (uint32_t)(ep->addr & 0x0FU);
    uint32_t speed_bit = (dev->speed == USB_SPEED_LOW) ? (1U << 13) : 0U;
    ie->ed->flags   = (uint32_t)dev->address | (ep_num << 7) | (2U << 11) |
                      speed_bit | ((uint32_t)ep->max_packet << 16);
    ie->ed->tail_td = ie->dummy_phys;
    ie->ed->head_td = ie->dummy_phys;
    ie->ed->next_ed = oc->intr_chain_phys;

    __asm__ volatile("" ::: "memory");
    oc->intr_chain_phys = ie->ed_phys;
    for (uint32_t i = 0; i < 32U; ++i) {
        oc->hcca->int_table[i] = ie->ed_phys;
    }

    ep->hc_priv = ie;
    return 1;
}

static void ohci_free_ep(usb_hc_t *hc, usb_device_t *dev, usb_endpoint_t *ep) {
    (void)dev;
    if (ep->type == USB_EP_TYPE_BULK) {
        ep->hc_priv = NULL;
        return;
    }
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    ohci_intr_ep_t *ie = (ohci_intr_ep_t *)ep->hc_priv;
    if (!oc || !ie || !ie->used) {
        return;
    }
    if (oc->intr_chain_phys == ie->ed_phys) {
        oc->intr_chain_phys = ie->ed->next_ed;
        for (uint32_t i = 0; i < 32U; ++i) {
            oc->hcca->int_table[i] = oc->intr_chain_phys;
        }
    } else if (oc->intr_chain_phys != 0U) {
        ohci_ed_t *cur = (ohci_ed_t *)(uintptr_t)oc->intr_chain_phys;
        for (uint32_t k = 0; k < OHCI_MAX_INTR_EPS && cur; ++k) {
            if (cur->next_ed == ie->ed_phys) {
                cur->next_ed = ie->ed->next_ed;
                break;
            }
            if (cur->next_ed == 0U) break;
            cur = (ohci_ed_t *)(uintptr_t)cur->next_ed;
        }
    }
    ie->ed->head_td = ie->dummy_phys;
    ie->ed->tail_td = ie->dummy_phys;
    ie->used = 0;
    ep->hc_priv = NULL;
}

static int ohci_start_intr_in(usb_hc_t *hc, usb_device_t *dev,
                              usb_endpoint_t *ep, void *buf, uint16_t len) {
    (void)hc;
    (void)dev;
    ohci_intr_ep_t *ie = (ohci_intr_ep_t *)ep->hc_priv;
    if (!ie || !buf || len == 0U) {
        return 0;
    }

    ie->req_len = len;
    ie->buf_phys = (uint32_t)(uintptr_t)buf;
    memset(ie->td, 0, sizeof(*ie->td));
    ie->td->flags   = OHCI_TD_ROUNDING | OHCI_TD_PID_IN | OHCI_TD_NO_INT | OHCI_TD_CC_NOT_ACC;
    ie->td->cur_buf = ie->buf_phys;
    ie->td->buf_end = ie->buf_phys + len - 1U;
    ie->td->next_td = ie->dummy_phys;

    uint32_t carry = ie->ed->head_td & 2U; /* Preserve toggle carry bit */
    ie->ed->tail_td = ie->dummy_phys;
    __asm__ volatile("" ::: "memory");
    ie->ed->head_td = ie->td_phys | carry;
    return 1;
}

static int ohci_poll_intr_in(usb_hc_t *hc, usb_device_t *dev,
                             usb_endpoint_t *ep, uint16_t *actual_len) {
    (void)hc;
    (void)dev;
    ohci_intr_ep_t *ie = (ohci_intr_ep_t *)ep->hc_priv;
    if (!ie) {
        return 0;
    }
    uint32_t head = ie->ed->head_td;
    if (head & 1U) {
        return -1; /* Halted */
    }
    if ((head & ~0xFU) != ie->dummy_phys) {
        return 0; /* Still active */
    }
    uint32_t cc = OHCI_TD_CC_GET(ie->td->flags);
    if (cc != 0U && cc != 9U) { /* 0 = NOERROR, 9 = DATAUNDERRUN */
        return -1;
    }
    uint32_t got = ie->req_len;
    if (ie->td->cur_buf != 0U && ie->td->buf_end >= ie->td->cur_buf) {
        uint32_t rem = ie->td->buf_end - ie->td->cur_buf + 1U;
        got = (rem <= ie->req_len) ? (ie->req_len - rem) : 0U;
    }
    if (actual_len) *actual_len = (uint16_t)got;
    return 1;
}

static int ohci_bulk_xfer(usb_hc_t *hc, usb_device_t *dev,
                          usb_endpoint_t *ep, void *data, uint32_t len,
                          uint32_t *actual_len, uint32_t timeout_ms) {
    ohci_ctrl_t *oc = (ohci_ctrl_t *)hc->priv;
    if (actual_len) {
        *actual_len = 0U;
    }
    if (!oc || !ep || (len > 0U && !data)) {
        return USB_BULK_ERR;
    }

    int is_in = (ep->addr & 0x80U) != 0U;
    uint32_t ep_num = (uint32_t)(ep->addr & 0x0FU);
    uint32_t speed_bit = (dev->speed == USB_SPEED_LOW) ? (1U << 13) : 0U;
    uint8_t *ptr = (uint8_t *)data;
    uint32_t rem = len;
    uint32_t total = 0U;
    uint32_t per_wait = (timeout_ms > 0U) ? timeout_ms : 5000U;

    ohci_ed_t *ed = &oc->ed_pool[30];
    uint32_t ed_phys = (uint32_t)(oc->ed_pool_phys + 30ULL * sizeof(ohci_ed_t));
    ohci_td_t *td = &oc->td_pool[40];
    uint32_t td_phys = (uint32_t)(oc->td_pool_phys + 40ULL * sizeof(ohci_td_t));
    ohci_td_t *dummy = &oc->td_pool[41];
    uint32_t dummy_phys = td_phys + sizeof(ohci_td_t);
    uint32_t buf_phys = (uint32_t)oc->bounce_phys;

    do {
        /* Cap each OHCI bulk TD to 512 bytes (8 FS packets) so QEMU pci-ohci
         * and real OHCI controllers complete it cleanly within frame limits. */
        uint32_t max_chunk = (ep->max_packet >= 64U) ? 512U : (uint32_t)ep->max_packet;
        uint32_t chunk = (rem > max_chunk) ? max_chunk : rem;
        if (!is_in && chunk > 0U) {
            memcpy(oc->bounce, ptr, chunk);
        }

        memset(td, 0, sizeof(*td));
        memset(dummy, 0, sizeof(*dummy));
        td->flags = OHCI_TD_ROUNDING |
                    (is_in ? OHCI_TD_PID_IN : OHCI_TD_PID_OUT) |
                    OHCI_TD_NO_INT | OHCI_TD_CC_NOT_ACC;
        td->cur_buf = (chunk > 0U) ? buf_phys : 0U;
        td->buf_end = (chunk > 0U) ? (buf_phys + chunk - 1U) : 0U;
        td->next_td = dummy_phys;

        uint32_t dir_bits = is_in ? (2U << 11) : (1U << 11);
        ed->flags   = (uint32_t)dev->address | (ep_num << 7) | dir_bits |
                      speed_bit | ((uint32_t)ep->max_packet << 16);
        ed->tail_td = dummy_phys;
        ed->head_td = td_phys | (ep->toggle ? 2U : 0U);
        ed->next_ed = 0U;

        __asm__ volatile("mfence" ::: "memory");
        ohci_w32(oc->mmio, OHCI_BULK_CUR_ED, 0U);
        ohci_w32(oc->mmio, OHCI_BULK_HEAD_ED, ed_phys);
        ohci_w32(oc->mmio, OHCI_CMD_STATUS, OHCI_CS_BLF);

        int done = 0;
        uint32_t head = 0U;
        int use_pit = (pit_get_hz() != 0U);
        uint64_t deadline = use_pit ? (pit_get_uptime_ms() + (uint64_t)per_wait) : 0ULL;
        for (uint32_t t = 0; ; ++t) {
            head = *(volatile uint32_t *)&ed->head_td;
            if ((head & 1U) != 0U || (head & ~0xFU) == dummy_phys) {
                done = 1;
                break;
            }
            if (use_pit) {
                if ((t & 0xFFU) == 0xFFU && pit_get_uptime_ms() >= deadline) {
                    break;
                }
            } else if (t >= 20000000U) {
                break;
            }
            __asm__ volatile("pause");
        }

        ohci_w32(oc->mmio, OHCI_BULK_HEAD_ED, 0U);
        ohci_w32(oc->mmio, OHCI_BULK_CUR_ED, 0U);

        if (!done) {
            if (actual_len) *actual_len = total;
            return USB_BULK_ERR;
        }

        ep->toggle = (uint8_t)((head >> 1) & 1U);
        uint32_t cc = OHCI_TD_CC_GET(*(volatile uint32_t *)&td->flags);
        if (cc == 4U) { /* STALL */
            if (actual_len) *actual_len = total;
            return USB_BULK_STALL;
        }
        if ((head & 1U) != 0U || (cc != 0U && cc != 9U)) { /* 0=OK, 9=DATAUNDERRUN */
            if (actual_len) *actual_len = total;
            return USB_BULK_ERR;
        }

        uint32_t got = chunk;
        if (chunk > 0U && td->cur_buf != 0U && td->buf_end >= td->cur_buf) {
            uint32_t left = td->buf_end - td->cur_buf + 1U;
            got = (left <= chunk) ? (chunk - left) : 0U;
        }
        if (is_in && got > 0U) {
            memcpy(ptr, oc->bounce, got);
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

static const usb_hc_ops_t g_ohci_ops = {
    .reset_port        = ohci_reset_port,
    .port_connected    = ohci_port_connected,
    .port_changed      = ohci_port_changed,
    .port_clear_change = ohci_port_clear_change,
    .alloc_device      = NULL,
    .free_device       = NULL,
    .set_address       = ohci_set_address,
    .update_ep0_mps    = NULL,
    .configure_ep      = ohci_configure_ep,
    .free_ep           = ohci_free_ep,
    .reset_ep          = NULL,
    .configure_hub     = NULL,
    .control_xfer      = ohci_control_xfer,
    .bulk_xfer         = ohci_bulk_xfer,
    .start_intr_in     = ohci_start_intr_in,
    .poll_intr_in      = ohci_poll_intr_in,
    .poll_events       = NULL,
};

static int ohci_init_one(const pci_device_t *pci) {
    uint64_t bar_base = 0, bar_size = 0;
    int is_io = 0;
    if (!pci_read_bar(pci, 0U, &bar_base, &bar_size, &is_io) || is_io) {
        return 0;
    }
    if (bar_size == 0ULL || bar_size < 0x1000ULL) {
        bar_size = 0x1000ULL;
    }

    volatile uint8_t *mmio = (volatile uint8_t *)usb_mmio_map(bar_base, bar_size);
    if (!mmio) {
        return 0;
    }

    pci_ensure_d0(pci);
    pci_enable_bus_master_mmio(pci);

    /* SMM/BIOS ownership handoff */
    if (ohci_r32(mmio, OHCI_CONTROL) & OHCI_CTRL_IR) {
        ohci_w32(mmio, OHCI_CMD_STATUS, OHCI_CS_OCR);
        for (uint32_t t = 0; t < 50U; ++t) {
            if ((ohci_r32(mmio, OHCI_CONTROL) & OHCI_CTRL_IR) == 0U) break;
            usb_delay_ms(10U);
        }
    }

    ohci_ctrl_t *oc = (ohci_ctrl_t *)kmalloc(sizeof(ohci_ctrl_t));
    if (!oc) {
        return 0;
    }
    memset(oc, 0, sizeof(*oc));
    oc->mmio = mmio;

    uint32_t fi = ohci_r32(mmio, OHCI_FM_INTERVAL);
    if ((fi & 0x3FFFU) == 0U) {
        fi = 0x2EDFU | (((0x2EDFU - 210U) * 6U / 7U) << 16);
    }

    ohci_w32(mmio, OHCI_INT_DISABLE, 0xFFFFFFFFU);
    ohci_w32(mmio, OHCI_CMD_STATUS, OHCI_CS_HCR);
    for (uint32_t t = 0; t < 50U; ++t) {
        if ((ohci_r32(mmio, OHCI_CMD_STATUS) & OHCI_CS_HCR) == 0U) break;
        usb_delay_ms(1U);
    }

    oc->hcca_phys    = usb_dma_alloc_page(1);
    oc->ed_pool_phys = usb_dma_alloc_page(1);
    oc->td_pool_phys = usb_dma_alloc_page(1);
    oc->bounce_phys  = usb_dma_alloc_page(1);
    if (!oc->hcca_phys || !oc->ed_pool_phys || !oc->td_pool_phys || !oc->bounce_phys) {
        goto fail;
    }

    oc->hcca    = (ohci_hcca_t *)(uintptr_t)oc->hcca_phys;
    oc->ed_pool = (ohci_ed_t *)(uintptr_t)oc->ed_pool_phys;
    oc->td_pool = (ohci_td_t *)(uintptr_t)oc->td_pool_phys;
    oc->bounce  = (uint8_t *)(uintptr_t)oc->bounce_phys;

    ohci_w32(mmio, OHCI_FM_INTERVAL, fi);
    ohci_w32(mmio, OHCI_PERIODIC_START, ((fi & 0x3FFFU) * 9U) / 10U);
    ohci_w32(mmio, OHCI_HCCA, (uint32_t)oc->hcca_phys);
    ohci_w32(mmio, OHCI_CTRL_HEAD_ED, 0U);
    ohci_w32(mmio, OHCI_BULK_HEAD_ED, 0U);
    ohci_w32(mmio, OHCI_CONTROL, OHCI_CTRL_HCFS_OPER | OHCI_CTRL_CLE | OHCI_CTRL_BLE | OHCI_CTRL_PLE);

    uint32_t num_ports = ohci_r32(mmio, OHCI_RH_DESC_A) & 0xFFU;
    if (num_ports == 0U) num_ports = 2U;
    if (num_ports > USB_MAX_ROOT_PORTS) num_ports = USB_MAX_ROOT_PORTS;

    /* Global & per-port power */
    ohci_w32(mmio, OHCI_RH_STATUS, 0x00010000U);
    for (uint32_t p = 1U; p <= num_ports; ++p) {
        ohci_w32(mmio, ohci_port_off((uint8_t)p), OHCI_PS_PPS);
    }

    usb_hc_t hc;
    memset(&hc, 0, sizeof(hc));
    hc.type = USB_HC_OHCI;
    hc.num_ports = (uint8_t)num_ports;
    hc.pci = *pci;
    hc.mmio = mmio;
    hc.ops = &g_ohci_ops;
    hc.priv = oc;

    return usb_register_hc(&hc) >= 0;

fail:
    usb_dma_free_page(oc->bounce_phys);
    usb_dma_free_page(oc->td_pool_phys);
    usb_dma_free_page(oc->ed_pool_phys);
    usb_dma_free_page(oc->hcca_phys);
    kfree(oc);
    return 0;
}

int ohci_probe_all(void) {
    pci_device_t devs[USB_MAX_CONTROLLERS];
    int n = pci_find_class_progif(PCI_CLASS_SERIAL, PCI_SUBCLASS_USB,
                                  PCI_PROGIF_OHCI, devs, USB_MAX_CONTROLLERS);
    int ok = 0;
    for (int i = 0; i < n; ++i) {
        if (ohci_init_one(&devs[i])) {
            ++ok;
        }
    }
    return ok;
}
