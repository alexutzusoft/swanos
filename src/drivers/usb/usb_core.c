#include "arch/irq.h"
#include "drivers/usb/usb.h"
#include "drivers/usb/usb_hid.h"
#include "drivers/usb/usb_msc.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);
void *memcpy(void *dst, const void *src, size_t count);

#define USB_MAX_MMIO_MAP      (2ULL * 1024ULL * 1024ULL)
#define USB_HOTPLUG_PERIOD_MS 120ULL
#define USB_MAX_CFG_LEN       4096U

static usb_hc_t     g_hcs[USB_MAX_CONTROLLERS];
static uint32_t     g_hc_count = 0;
static usb_device_t g_devs[USB_MAX_DEVICES];
static usb_hub_t    g_hubs[USB_MAX_HUBS];

static uint64_t g_last_hotplug_ms = 0;
static uint32_t g_screen_w = 1280U;
static uint32_t g_screen_h = 800U;
static int      g_usb_ready = 0;

void usb_log_str(const char *s) {
    serial_write_str(s);
}

void usb_log_u32(uint32_t v) {
    char buf[12];
    int i = 0;
    if (v == 0U) {
        buf[i++] = '0';
    } else {
        char rev[12];
        int n = 0;
        while (v > 0U) {
            rev[n++] = (char)('0' + (v % 10U));
            v /= 10U;
        }
        while (n > 0) {
            buf[i++] = rev[--n];
        }
    }
    buf[i] = '\0';
    serial_write_str(buf);
}

void usb_log_hex32(uint32_t v) {
    static const char hex[] = "0123456789ABCDEF";
    char buf[11];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 8; ++i) {
        buf[2 + i] = hex[(v >> (28 - i * 4)) & 0xFU];
    }
    buf[10] = '\0';
    serial_write_str(buf);
}

void *usb_mmio_map(uint64_t phys, uint64_t size) {
    if (phys == 0ULL || size == 0ULL || size > USB_MAX_MMIO_MAP) {
        return NULL;
    }

    uint64_t start = phys & ~(SWANOS_PAGE_SIZE - 1ULL);
    uint64_t end   = (phys + size + SWANOS_PAGE_SIZE - 1ULL) & ~(SWANOS_PAGE_SIZE - 1ULL);
    if (end <= start) {
        return NULL;
    }

    uint64_t flags = VMM_PTE_PRESENT | VMM_PTE_WRITABLE | VMM_PTE_PCD | VMM_PTE_PWT;
    for (uint64_t addr = start; addr < end; addr += SWANOS_PAGE_SIZE) {
        if (!vmm_map_page(addr, addr, flags)) {
            return NULL;
        }
    }
    return (void *)(uintptr_t)phys;
}

uint64_t usb_dma_alloc_page(int require_32bit) {
    uint64_t phys = require_32bit ? pmm_alloc_page_below(0x100000000ULL) : pmm_alloc_page();
    if (phys == 0ULL) {
        return 0ULL;
    }
    if (require_32bit && phys >= 0x100000000ULL) {
        pmm_free_page(phys);
        return 0ULL;
    }
    memset((void *)(uintptr_t)phys, 0, SWANOS_PAGE_SIZE);
    return phys;
}

void usb_dma_free_page(uint64_t phys) {
    if (phys != 0ULL) {
        pmm_free_page(phys);
    }
}

void usb_delay_ms(uint32_t ms) {
    if (ms == 0U) {
        return;
    }
    if (pit_get_hz() == 0U) {
        for (volatile uint32_t i = 0; i < ms * 20000U; ++i) {
            __asm__ volatile("pause");
        }
        return;
    }

    uint64_t start = pit_get_uptime_ms();
    uint64_t target = start + (uint64_t)ms;
    /* Guard against stalled PIT while remaining responsive to IRQs */
    uint32_t max_iters = ms * 20000U + 100000U;
    for (uint32_t iter = 0; iter < max_iters; ++iter) {
        if (pit_get_uptime_ms() >= target) {
            break;
        }
        __asm__ volatile("pause");
    }
}

int usb_register_hc(usb_hc_t *hc) {
    if (!hc || g_hc_count >= USB_MAX_CONTROLLERS) {
        return -1;
    }
    uint32_t idx = g_hc_count++;
    g_hcs[idx] = *hc;
    g_hcs[idx].index = (uint8_t)idx;
    if (g_hcs[idx].next_addr == 0U) {
        g_hcs[idx].next_addr = 1U;
    }
    return (int)idx;
}

int usb_control_xfer(usb_device_t *dev, uint8_t bmRequestType, uint8_t bRequest,
                     uint16_t wValue, uint16_t wIndex, void *data, uint16_t len) {
    if (!dev || !dev->hc || !dev->hc->ops || !dev->hc->ops->control_xfer) {
        return 0;
    }
    usb_setup_t setup;
    setup.bmRequestType = bmRequestType;
    setup.bRequest = bRequest;
    setup.wValue = wValue;
    setup.wIndex = wIndex;
    setup.wLength = len;
    return dev->hc->ops->control_xfer(dev->hc, dev, &setup, data, len);
}

int usb_bulk_xfer(usb_device_t *dev, usb_endpoint_t *ep, void *data, uint32_t len,
                  uint32_t *actual_len, uint32_t timeout_ms) {
    if (actual_len) {
        *actual_len = 0U;
    }
    if (!dev || !ep || !dev->hc || !dev->hc->ops || !dev->hc->ops->bulk_xfer) {
        return USB_BULK_ERR;
    }
    return dev->hc->ops->bulk_xfer(dev->hc, dev, ep, data, len, actual_len,
                                   (timeout_ms > 0U) ? timeout_ms : 5000U);
}

int usb_clear_halt(usb_device_t *dev, usb_endpoint_t *ep) {
    if (!dev || !ep) {
        return 0;
    }
    int ok = usb_control_xfer(dev,
                              USB_RT_DIR_OUT | USB_RT_TYPE_STD | USB_RT_RECIP_EP,
                              USB_REQ_CLEAR_FEATURE, 0U /* ENDPOINT_HALT */,
                              ep->addr, NULL, 0U);
    ep->toggle = 0U;
    if (dev->hc && dev->hc->ops && dev->hc->ops->reset_ep) {
        (void)dev->hc->ops->reset_ep(dev->hc, dev, ep);
    }
    return ok;
}

int usb_get_descriptor(usb_device_t *dev, uint8_t desc_type, uint8_t desc_idx,
                       uint16_t iface_or_lang, void *buf, uint16_t len) {
    uint8_t rt = (uint8_t)(USB_RT_DIR_IN | USB_RT_TYPE_STD | USB_RT_RECIP_DEV);
    if (desc_type == USB_DESC_REPORT || desc_type == USB_DESC_HID) {
        rt = (uint8_t)(USB_RT_DIR_IN | USB_RT_TYPE_STD | USB_RT_RECIP_IFACE);
    } else if (desc_type == USB_DESC_HUB || desc_type == USB_DESC_SS_HUB) {
        rt = (uint8_t)(USB_RT_DIR_IN | USB_RT_TYPE_CLASS | USB_RT_RECIP_DEV);
    }
    return usb_control_xfer(dev, rt, USB_REQ_GET_DESC,
                            (uint16_t)(((uint16_t)desc_type << 8) | desc_idx),
                            iface_or_lang, buf, len);
}

static usb_device_t *alloc_dev_struct(void) {
    for (uint32_t i = 0; i < USB_MAX_DEVICES; ++i) {
        if (!g_devs[i].used) {
            memset(&g_devs[i], 0, sizeof(usb_device_t));
            g_devs[i].used = 1U;
            return &g_devs[i];
        }
    }
    return NULL;
}

static usb_hub_t *alloc_hub_struct(uint8_t *idx_out) {
    for (uint32_t i = 0; i < USB_MAX_HUBS; ++i) {
        if (!g_hubs[i].used) {
            memset(&g_hubs[i], 0, sizeof(usb_hub_t));
            g_hubs[i].used = 1U;
            *idx_out = (uint8_t)i;
            return &g_hubs[i];
        }
    }
    return NULL;
}

static uint8_t alloc_usb_address(usb_hc_t *hc) {
    uint8_t addr = hc->next_addr;
    if (addr == 0U || addr > 127U) {
        addr = 1U;
    }
    for (uint32_t tries = 0; tries < 127U; ++tries) {
        int used = 0;
        for (uint32_t i = 0; i < USB_MAX_DEVICES; ++i) {
            if (g_devs[i].used && g_devs[i].hc == hc && g_devs[i].address == addr) {
                used = 1;
                break;
            }
        }
        if (!used) {
            hc->next_addr = (uint8_t)((addr < 127U) ? (addr + 1U) : 1U);
            return addr;
        }
        addr = (uint8_t)((addr < 127U) ? (addr + 1U) : 1U);
    }
    return 0U;
}

/* Forward declaration for recursive teardown/enumeration */
static void detach_device(usb_device_t *dev);
static usb_device_t *enumerate_device(usb_hc_t *hc, usb_hub_t *parent_hub,
                                      uint8_t parent_port, uint8_t speed);

static int hub_get_port_status(usb_device_t *hub_dev, uint8_t port, uint32_t *status_out) {
    uint32_t st = 0;
    if (!usb_control_xfer(hub_dev,
                          USB_RT_DIR_IN | USB_RT_TYPE_CLASS | USB_RT_RECIP_OTHER,
                          USB_REQ_GET_STATUS, 0U, port, &st, 4U)) {
        return 0;
    }
    *status_out = st;
    return 1;
}

static int hub_set_port_feature(usb_device_t *hub_dev, uint8_t port, uint16_t feat) {
    return usb_control_xfer(hub_dev,
                            USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_OTHER,
                            USB_REQ_SET_FEATURE, feat, port, NULL, 0U);
}

static int hub_clear_port_feature(usb_device_t *hub_dev, uint8_t port, uint16_t feat) {
    return usb_control_xfer(hub_dev,
                            USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_OTHER,
                            USB_REQ_CLEAR_FEATURE, feat, port, NULL, 0U);
}

static int hub_attach(usb_device_t *dev) {
    if (dev->depth >= USB_MAX_HUB_DEPTH) {
        return 0;
    }

    uint8_t hub_idx = 0;
    usb_hub_t *hub = alloc_hub_struct(&hub_idx);
    if (!hub) {
        return 0;
    }

    uint8_t desc_type = (dev->speed == USB_SPEED_SUPER) ? USB_DESC_SS_HUB : USB_DESC_HUB;
    uint8_t desc_buf[32];
    memset(desc_buf, 0, sizeof(desc_buf));

    if (dev->speed == USB_SPEED_SUPER) {
        (void)usb_control_xfer(dev, USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_DEV,
                               USB_REQ_SET_HUB_DEPTH, dev->depth, 0U, NULL, 0U);
    }

    if (!usb_get_descriptor(dev, desc_type, 0U, 0U, desc_buf, 16U)) {
        /* Fallback to standard 2.0 hub descriptor */
        if (!usb_get_descriptor(dev, USB_DESC_HUB, 0U, 0U, desc_buf, 16U)) {
            hub->used = 0U;
            return 0;
        }
        hub->is_ss = 0U;
    } else {
        hub->is_ss = (dev->speed == USB_SPEED_SUPER) ? 1U : 0U;
    }

    usb_hub_desc_t *hd = (usb_hub_desc_t *)desc_buf;
    uint8_t nports = hd->bNbrPorts;
    if (nports == 0U) {
        hub->used = 0U;
        return 0;
    }
    if (nports > USB_MAX_HUB_PORTS) {
        nports = USB_MAX_HUB_PORTS;
    }

    hub->dev = dev;
    hub->num_ports = nports;
    hub->pwr_on_ms = (uint8_t)((hd->bPwrOn2PwrGood > 0U) ? (hd->bPwrOn2PwrGood * 2U) : 20U);
    if (hub->pwr_on_ms < 20U) hub->pwr_on_ms = 20U;
    if (hub->pwr_on_ms > 200U) hub->pwr_on_ms = 200U;

    dev->is_hub = 1U;
    dev->hub_idx = hub_idx;
    dev->num_ports = nports;

    if (dev->hc && dev->hc->ops && dev->hc->ops->configure_hub) {
        int is_mtt = (dev->speed == USB_SPEED_HIGH &&
                      (hd->wHubCharacteristics & 0x0080U) != 0U) ? 1 : 0;
        (void)dev->hc->ops->configure_hub(dev->hc, dev, nports, is_mtt);
    }

    /* Power on all downstream hub ports */
    for (uint8_t p = 1U; p <= nports; ++p) {
        (void)hub_set_port_feature(dev, p, USB_HUB_FEAT_PORT_POWER);
    }
    usb_delay_ms(hub->pwr_on_ms);

    usb_log_str("usb: hub attached (ports=");
    usb_log_u32(nports);
    usb_log_str(", depth=");
    usb_log_u32(dev->depth);
    usb_log_str(")\n");

    return 1;
}

static void hub_poll_ports(usb_hub_t *hub) {
    if (!hub || !hub->used || !hub->dev) {
        return;
    }

    usb_device_t *hdev = hub->dev;
    for (uint8_t p = 1U; p <= hub->num_ports; ++p) {
        uint8_t idx = (uint8_t)(p - 1U);
        uint32_t ps = 0;
        if (!hub_get_port_status(hdev, p, &ps)) {
            continue;
        }

        if (ps & USB_HUB_PC_CONNECTION) {
            (void)hub_clear_port_feature(hdev, p, USB_HUB_FEAT_C_CONNECTION);
        }
        if (ps & USB_HUB_PC_ENABLE) {
            (void)hub_clear_port_feature(hdev, p, USB_HUB_FEAT_C_ENABLE);
        }
        if (ps & USB_HUB_PC_OVER_CUR) {
            (void)hub_clear_port_feature(hdev, p, USB_HUB_FEAT_C_OVER_CUR);
        }
        if (ps & USB_HUB_PC_RESET) {
            (void)hub_clear_port_feature(hdev, p, USB_HUB_FEAT_C_RESET);
        }
        if (ps & USB_HUB_PC_BH_RESET) {
            (void)hub_clear_port_feature(hdev, p, USB_HUB_FEAT_C_BH_RESET);
        }

        int conn = (ps & USB_HUB_PS_CONNECTION) != 0U;
        if (!conn && hub->connected[idx]) {
            hub->connected[idx] = 0U;
            if (hub->children[idx]) {
                detach_device(hub->children[idx]);
                hub->children[idx] = NULL;
            }
            continue;
        }

        if (conn && !hub->connected[idx]) {
            /* Debounce and reset downstream hub port */
            usb_delay_ms(50U);
            (void)hub_set_port_feature(hdev, p, USB_HUB_FEAT_PORT_RESET);

            uint32_t ps2 = 0;
            int reset_ok = 0;
            for (int t = 0; t < 20; ++t) {
                usb_delay_ms(10U);
                if (!hub_get_port_status(hdev, p, &ps2)) {
                    break;
                }
                if ((ps2 & USB_HUB_PC_RESET) != 0U ||
                    ((ps2 & USB_HUB_PS_RESET) == 0U && (ps2 & USB_HUB_PS_ENABLE) != 0U)) {
                    reset_ok = 1;
                    break;
                }
            }
            (void)hub_clear_port_feature(hdev, p, USB_HUB_FEAT_C_RESET);
            (void)hub_clear_port_feature(hdev, p, USB_HUB_FEAT_C_CONNECTION);

            if (!reset_ok || (ps2 & USB_HUB_PS_CONNECTION) == 0U) {
                continue;
            }

            usb_delay_ms(20U);

            uint8_t speed = USB_SPEED_FULL;
            if (hub->is_ss) {
                speed = USB_SPEED_SUPER;
            } else if (ps2 & USB_HUB_PS_LOW_SPEED) {
                speed = USB_SPEED_LOW;
            } else if (ps2 & USB_HUB_PS_HIGH_SPEED) {
                speed = USB_SPEED_HIGH;
            }

            hub->connected[idx] = 1U;
            usb_device_t *child = enumerate_device(hdev->hc, hub, p, speed);
            hub->children[idx] = child;
            if (child && child->is_hub) {
                hub_poll_ports(&g_hubs[child->hub_idx]);
            }
        }
    }
}

static void detach_device(usb_device_t *dev) {
    if (!dev || !dev->used) {
        return;
    }

    if (dev->is_hub) {
        usb_hub_t *hub = &g_hubs[dev->hub_idx];
        for (uint8_t i = 0; i < hub->num_ports; ++i) {
            if (hub->children[i]) {
                detach_device(hub->children[i]);
                hub->children[i] = NULL;
            }
            hub->connected[i] = 0U;
        }
        hub->used = 0U;
        hub->dev = NULL;
        usb_log_str("usb: hub detached\n");
    }

    usb_hid_detach_device(dev);
    usb_msc_detach_device(dev);

    if (dev->hc && dev->hc->ops && dev->hc->ops->free_device) {
        dev->hc->ops->free_device(dev->hc, dev);
    }

    usb_log_str("usb: device detached (addr=");
    usb_log_u32(dev->address);
    usb_log_str(")\n");

    dev->used = 0U;
    dev->hc = NULL;
    dev->parent_hub = NULL;
    dev->hc_priv = NULL;
}

static uint16_t default_ep0_mps(uint8_t speed) {
    switch (speed) {
    case USB_SPEED_LOW:   return 8U;
    case USB_SPEED_HIGH:  return 64U;
    case USB_SPEED_SUPER: return 512U;
    default:              return 8U; /* Full-speed starts at 8 until desc read */
    }
}

static void parse_and_attach_interfaces(usb_device_t *dev, const uint8_t *cfg, uint16_t total_len) {
    uint16_t off = 0U;
    const usb_iface_desc_t *cur_iface = NULL;
    usb_ep_desc_t ep_in = {0};
    usb_ep_desc_t ep_bulk_in = {0};
    usb_ep_desc_t ep_bulk_out = {0};
    int has_intr_in = 0;
    int has_bulk_in = 0;
    int has_bulk_out = 0;
    uint16_t hid_report_len = 0U;
    int hub_found = 0;

    while (off + 2U <= total_len) {
        uint8_t dlen  = cfg[off];
        uint8_t dtype = cfg[off + 1U];
        if (dlen < 2U || off + dlen > total_len) {
            break;
        }

        if (dtype == USB_DESC_INTERFACE && dlen >= sizeof(usb_iface_desc_t)) {
            /* Flush previous interface before moving on */
            if (cur_iface) {
                if (cur_iface->bInterfaceClass == USB_CLASS_HID && has_intr_in) {
                    (void)usb_hid_attach(dev, cur_iface, &ep_in, hid_report_len);
                } else if (cur_iface->bInterfaceClass == USB_CLASS_MSC &&
                           cur_iface->bInterfaceSubClass == USB_MSC_SUBCLASS_SCSI &&
                           cur_iface->bInterfaceProtocol == USB_MSC_PROTO_BOT &&
                           has_bulk_in && has_bulk_out) {
                    (void)usb_msc_attach(dev, cur_iface, &ep_bulk_in, &ep_bulk_out);
                }
            }
            cur_iface = (const usb_iface_desc_t *)(cfg + off);
            has_intr_in = 0;
            has_bulk_in = 0;
            has_bulk_out = 0;
            hid_report_len = 0U;
            if (cur_iface->bInterfaceClass == USB_CLASS_HUB && !hub_found) {
                hub_found = 1;
            }
        } else if (dtype == USB_DESC_HID && dlen >= 9U && cur_iface &&
                   cur_iface->bInterfaceClass == USB_CLASS_HID) {
            uint8_t num_desc = cfg[off + 5U];
            for (uint8_t k = 0; k < num_desc; ++k) {
                uint16_t sub_off = (uint16_t)(off + 6U + k * 3U);
                if (sub_off + 3U <= off + dlen && cfg[sub_off] == USB_DESC_REPORT) {
                    hid_report_len = (uint16_t)((uint16_t)cfg[sub_off + 1U] |
                                                ((uint16_t)cfg[sub_off + 2U] << 8));
                    break;
                }
            }
        } else if (dtype == USB_DESC_ENDPOINT && dlen >= sizeof(usb_ep_desc_t) && cur_iface) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)(cfg + off);
            uint8_t xtype = (uint8_t)(ep->bmAttributes & 0x03U);
            if (xtype == USB_EP_TYPE_INTR &&
                (ep->bEndpointAddress & 0x80U) != 0U && !has_intr_in) {
                ep_in = *ep;
                has_intr_in = 1;
            } else if (xtype == USB_EP_TYPE_BULK) {
                if ((ep->bEndpointAddress & 0x80U) != 0U && !has_bulk_in) {
                    ep_bulk_in = *ep;
                    has_bulk_in = 1;
                } else if ((ep->bEndpointAddress & 0x80U) == 0U && !has_bulk_out) {
                    ep_bulk_out = *ep;
                    has_bulk_out = 1;
                }
            }
        }

        off = (uint16_t)(off + dlen);
    }

    if (cur_iface) {
        if (cur_iface->bInterfaceClass == USB_CLASS_HID && has_intr_in) {
            (void)usb_hid_attach(dev, cur_iface, &ep_in, hid_report_len);
        } else if (cur_iface->bInterfaceClass == USB_CLASS_MSC &&
                   cur_iface->bInterfaceSubClass == USB_MSC_SUBCLASS_SCSI &&
                   cur_iface->bInterfaceProtocol == USB_MSC_PROTO_BOT &&
                   has_bulk_in && has_bulk_out) {
            (void)usb_msc_attach(dev, cur_iface, &ep_bulk_in, &ep_bulk_out);
        }
    }

    if (hub_found) {
        (void)hub_attach(dev);
    }
}

static usb_device_t *enumerate_device(usb_hc_t *hc, usb_hub_t *parent_hub,
                                      uint8_t parent_port, uint8_t speed) {
    if (!hc || !hc->ops) {
        return NULL;
    }

    usb_device_t *dev = alloc_dev_struct();
    if (!dev) {
        return NULL;
    }

    dev->hc = hc;
    dev->parent_hub = parent_hub;
    dev->parent_port = parent_port;
    dev->speed = speed;
    dev->ep0_mps = default_ep0_mps(speed);

    if (parent_hub && parent_hub->dev) {
        usb_device_t *pdev = parent_hub->dev;
        dev->root_port = pdev->root_port;
        dev->depth = (uint8_t)(pdev->depth + 1U);
        dev->parent_hc_priv = pdev->hc_priv;
        /* xHCI Route String: 4 bits per hub tier (1..5) */
        if (pdev->depth < 5U) {
            uint8_t tier_port = (parent_port > 15U) ? 15U : parent_port;
            dev->route_string = pdev->route_string |
                                ((uint32_t)tier_port << (pdev->depth * 4U));
        } else {
            dev->route_string = pdev->route_string;
        }
        /* Split-transaction TT info for Low/Full-speed devices behind an HS hub */
        if (speed == USB_SPEED_LOW || speed == USB_SPEED_FULL) {
            if (pdev->speed == USB_SPEED_HIGH) {
                dev->tt_hub_addr = pdev->address;
                dev->tt_port = parent_port;
            } else {
                dev->tt_hub_addr = pdev->tt_hub_addr;
                dev->tt_port = pdev->tt_port;
            }
        }
    } else {
        dev->root_port = parent_port;
        dev->depth = 0U;
        dev->route_string = 0U;
    }

    if (hc->ops->alloc_device && !hc->ops->alloc_device(hc, dev)) {
        dev->used = 0U;
        return NULL;
    }

    uint8_t addr = alloc_usb_address(hc);
    if (addr == 0U) {
        goto fail;
    }

    /*
     * xHCI assigns the address via Address Device command before reading the
     * descriptor; UHCI/OHCI/EHCI read 8 bytes at address 0 first.
     */
    if (hc->type == USB_HC_XHCI) {
        if (!hc->ops->set_address(hc, dev, addr)) {
            goto fail;
        }
        dev->address = addr;
    }

    usb_dev_desc_t ddesc;
    memset(&ddesc, 0, sizeof(ddesc));

    if (!usb_get_descriptor(dev, USB_DESC_DEVICE, 0U, 0U, &ddesc, 8U)) {
        goto fail;
    }

    uint16_t actual_mps = ddesc.bMaxPacketSize0;
    if (speed == USB_SPEED_SUPER) {
        /* USB 3.0 encodes EP0 MPS as exponent (9 -> 512) */
        if (actual_mps >= 9U && actual_mps <= 11U) {
            actual_mps = (uint16_t)(1U << actual_mps);
        } else {
            actual_mps = 512U;
        }
    }
    if (actual_mps >= 8U && actual_mps != dev->ep0_mps) {
        dev->ep0_mps = actual_mps;
        if (hc->ops->update_ep0_mps) {
            (void)hc->ops->update_ep0_mps(hc, dev, actual_mps);
        }
    }

    if (hc->type != USB_HC_XHCI) {
        if (!hc->ops->set_address(hc, dev, addr)) {
            goto fail;
        }
        dev->address = addr;
        usb_delay_ms(5U);
    }

    if (!usb_get_descriptor(dev, USB_DESC_DEVICE, 0U, 0U, &ddesc, sizeof(ddesc))) {
        goto fail;
    }

    dev->vendor_id = ddesc.idVendor;
    dev->product_id = ddesc.idProduct;

    usb_cfg_desc_t cdesc;
    memset(&cdesc, 0, sizeof(cdesc));
    if (!usb_get_descriptor(dev, USB_DESC_CONFIG, 0U, 0U, &cdesc, sizeof(cdesc))) {
        goto fail;
    }

    uint16_t total_len = cdesc.wTotalLength;
    if (total_len < sizeof(cdesc) || total_len > USB_MAX_CFG_LEN) {
        goto fail;
    }

    uint8_t *cfg_buf = (uint8_t *)kmalloc(total_len);
    if (!cfg_buf) {
        goto fail;
    }
    memset(cfg_buf, 0, total_len);

    if (!usb_get_descriptor(dev, USB_DESC_CONFIG, 0U, 0U, cfg_buf, total_len)) {
        kfree(cfg_buf);
        goto fail;
    }

    dev->config_val = cdesc.bConfigurationValue;
    if (!usb_control_xfer(dev, USB_RT_DIR_OUT | USB_RT_TYPE_STD | USB_RT_RECIP_DEV,
                          USB_REQ_SET_CONFIG, dev->config_val, 0U, NULL, 0U)) {
        kfree(cfg_buf);
        goto fail;
    }

    parse_and_attach_interfaces(dev, cfg_buf, total_len);
    kfree(cfg_buf);

    /* If hub descriptor didn't appear via interface but device class is hub */
    if (!dev->is_hub && ddesc.bDeviceClass == USB_CLASS_HUB) {
        (void)hub_attach(dev);
    }

    return dev;

fail:
    if (hc->ops->free_device) {
        hc->ops->free_device(hc, dev);
    }
    dev->used = 0U;
    return NULL;
}

static void hc_poll_root_ports(usb_hc_t *hc) {
    if (!hc || !hc->ops) {
        return;
    }

    uint8_t max_p = hc->num_ports;
    if (max_p > USB_MAX_ROOT_PORTS) {
        max_p = USB_MAX_ROOT_PORTS;
    }

    for (uint8_t i = 0; i < max_p; ++i) {
        uint8_t port = (uint8_t)(i + 1U);
        int conn = hc->ops->port_connected(hc, port);
        int changed = hc->ops->port_changed ? hc->ops->port_changed(hc, port) : 0;

        if (changed && hc->ops->port_clear_change) {
            hc->ops->port_clear_change(hc, port);
        }

        if (!conn && hc->root_connected[i]) {
            hc->root_connected[i] = 0U;
            if (hc->root_devs[i]) {
                detach_device(hc->root_devs[i]);
                hc->root_devs[i] = NULL;
            }
            continue;
        }

        if (conn && !hc->root_connected[i]) {
            uint8_t speed = USB_SPEED_FULL;
            if (!hc->ops->reset_port(hc, port, &speed)) {
                /* May have been handed off to a companion controller (EHCI) */
                continue;
            }
            if (!hc->ops->port_connected(hc, port)) {
                continue;
            }
            usb_delay_ms(20U);
            hc->root_connected[i] = 1U;
            usb_device_t *dev = enumerate_device(hc, NULL, port, speed);
            hc->root_devs[i] = dev;
            if (dev && dev->is_hub) {
                hub_poll_ports(&g_hubs[dev->hub_idx]);
            }
        }
    }
}

int usb_init(uint32_t screen_w, uint32_t screen_h) {
    memset(g_hcs, 0, sizeof(g_hcs));
    memset(g_devs, 0, sizeof(g_devs));
    memset(g_hubs, 0, sizeof(g_hubs));
    g_hc_count = 0;
    g_screen_w = screen_w;
    g_screen_h = screen_h;
    g_usb_ready = 0;

    usb_hid_init(screen_w, screen_h);
    usb_msc_init();

    /* Probe in spec order: xHCI -> EHCI -> OHCI -> UHCI */
    (void)xhci_probe_all();
    (void)ehci_probe_all();
    (void)ohci_probe_all();
    (void)uhci_probe_all();

    if (g_hc_count == 0U) {
        return 0;
    }

    /* Allow companion ports and powered root hubs to settle before initial scan */
    usb_delay_ms(80U);

    for (uint32_t i = 0; i < g_hc_count; ++i) {
        hc_poll_root_ports(&g_hcs[i]);
    }
    for (uint32_t i = 0; i < USB_MAX_HUBS; ++i) {
        if (g_hubs[i].used) {
            hub_poll_ports(&g_hubs[i]);
        }
    }

    g_last_hotplug_ms = pit_get_uptime_ms();
    g_usb_ready = 1;
    return 1;
}

void usb_poll(void) {
    if (!g_usb_ready) {
        return;
    }

    /* Poll host controller event rings first */
    for (uint32_t i = 0; i < g_hc_count; ++i) {
        if (g_hcs[i].ops && g_hcs[i].ops->poll_events) {
            g_hcs[i].ops->poll_events(&g_hcs[i]);
        }
    }

    /* Poll all active HID interrupt IN endpoints & LED sync */
    usb_hid_poll();

    /* Periodic hot-plug scan on root ports & attached hubs */
    uint64_t now = pit_get_uptime_ms();
    if (now >= g_last_hotplug_ms + USB_HOTPLUG_PERIOD_MS) {
        g_last_hotplug_ms = now;
        for (uint32_t i = 0; i < g_hc_count; ++i) {
            hc_poll_root_ports(&g_hcs[i]);
        }
        for (uint32_t i = 0; i < USB_MAX_HUBS; ++i) {
            if (g_hubs[i].used) {
                hub_poll_ports(&g_hubs[i]);
            }
        }
    }
}

void usb_get_stats(usb_stats_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < g_hc_count; ++i) {
        switch (g_hcs[i].type) {
        case USB_HC_XHCI: out->xhci_count++; break;
        case USB_HC_EHCI: out->ehci_count++; break;
        case USB_HC_OHCI: out->ohci_count++; break;
        case USB_HC_UHCI: out->uhci_count++; break;
        default: break;
        }
    }
    for (uint32_t i = 0; i < USB_MAX_HUBS; ++i) {
        if (g_hubs[i].used) {
            out->hubs++;
        }
    }
    usb_hid_get_stats(&out->keyboards, &out->mice, &out->tablets);
    out->msc_count = usb_msc_get_drive_count();
}
