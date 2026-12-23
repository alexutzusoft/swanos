#include "drivers/hid_core.h"
#include "drivers/input.h"
#include "drivers/usb/usb_hid.h"
#include "mm/heap.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);

/* HID class requests */
#define HID_REQ_SET_REPORT   0x09U
#define HID_REQ_SET_IDLE     0x0AU
#define HID_REQ_SET_PROTOCOL 0x0BU

/* HID subclasses / protocols */
#define HID_SUBCLASS_BOOT 0x01U
#define HID_PROTO_KBD     0x01U
#define HID_PROTO_MOUSE   0x02U

#define HID_MAX_DEVICES   16U
#define HID_MAX_DESC_SIZE 2048U

typedef struct {
    uint8_t          used;
    uint8_t          iface_num;
    uint8_t          boot_mode;
    uint8_t          last_leds;
    uint16_t         report_len;
    uint64_t         buf_phys;
    uint8_t         *buf;
    usb_device_t    *dev;
    usb_endpoint_t   ep_in;
    hid_desc_state_t state;
} hid_device_t;

static hid_device_t     g_hid_devs[HID_MAX_DEVICES];
static uint32_t         g_screen_w = 1280U;
static uint32_t         g_screen_h = 800U;
static volatile uint8_t g_target_leds = 0U;

static void hid_led_listener(uint8_t led_mask) {
    g_target_leds = led_mask;
}

static void hid_send_leds(hid_device_t *hd, uint8_t led_mask) {
    if (!hd->dev || hd->state.role != HID_ROLE_KBD) {
        return;
    }
    uint8_t report[4];
    uint16_t rid = 0U;
    uint16_t len = hid_core_pack_leds(hd->boot_mode ? NULL : &hd->state,
                                      led_mask, report, sizeof(report), &rid);
    if (len == 0U) {
        return;
    }
    (void)usb_control_xfer(hd->dev,
                           USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE,
                           HID_REQ_SET_REPORT,
                           (uint16_t)((0x02U << 8) | rid),
                           hd->iface_num,
                           report, len);
    hd->last_leds = led_mask;
}

void usb_hid_init(uint32_t screen_w, uint32_t screen_h) {
    memset(g_hid_devs, 0, sizeof(g_hid_devs));
    g_screen_w = (screen_w > 0U) ? screen_w : 1280U;
    g_screen_h = (screen_h > 0U) ? screen_h : 800U;
    g_target_leds = input_get_lock_leds();
    input_register_led_listener(hid_led_listener);
}

int usb_hid_attach(usb_device_t *dev, const usb_iface_desc_t *iface,
                   const usb_ep_desc_t *ep_in, uint16_t report_desc_len) {
    if (!dev || !iface || !ep_in || !dev->hc || !dev->hc->ops) {
        return 0;
    }

    hid_device_t *hd = NULL;
    for (uint32_t i = 0; i < HID_MAX_DEVICES; ++i) {
        if (!g_hid_devs[i].used) {
            hd = &g_hid_devs[i];
            memset(hd, 0, sizeof(*hd));
            hd->used = 1U;
            break;
        }
    }
    if (!hd) {
        return 0;
    }

    hd->dev = dev;
    hd->iface_num = iface->bInterfaceNumber;
    hd->last_leds = 0xFFU;
    hd->ep_in.addr = ep_in->bEndpointAddress;
    hd->ep_in.type = USB_EP_TYPE_INTR;
    hd->ep_in.max_packet = (uint16_t)(ep_in->wMaxPacketSize & 0x07FFU);
    if (hd->ep_in.max_packet == 0U)    hd->ep_in.max_packet = 8U;
    if (hd->ep_in.max_packet > 1024U)  hd->ep_in.max_packet = 1024U;
    hd->ep_in.interval = (ep_in->bInterval > 0U) ? ep_in->bInterval : 10U;
    hd->ep_in.toggle = 0U;

    int parsed = 0;
    if (report_desc_len > 0U && report_desc_len <= HID_MAX_DESC_SIZE) {
        uint8_t *rdesc = (uint8_t *)kmalloc(report_desc_len);
        if (rdesc) {
            memset(rdesc, 0, report_desc_len);
            if (usb_get_descriptor(dev, USB_DESC_REPORT, 0U, iface->bInterfaceNumber,
                                   rdesc, report_desc_len)) {
                parsed = hid_core_parse_report_desc(&hd->state, rdesc, report_desc_len);
            }
            kfree(rdesc);
        }
    }

    if (parsed) {
        hd->boot_mode = 0U;
        if (iface->bInterfaceSubClass == HID_SUBCLASS_BOOT) {
            (void)usb_control_xfer(dev,
                                   USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE,
                                   HID_REQ_SET_PROTOCOL, 1U, iface->bInterfaceNumber,
                                   NULL, 0U);
        }
    } else if (iface->bInterfaceSubClass == HID_SUBCLASS_BOOT &&
               (iface->bInterfaceProtocol == HID_PROTO_KBD ||
                iface->bInterfaceProtocol == HID_PROTO_MOUSE)) {
        hd->boot_mode = 1U;
        hd->state.has_report_id = 0U;
        hd->state.role = (iface->bInterfaceProtocol == HID_PROTO_KBD)
            ? HID_ROLE_KBD : HID_ROLE_MOUSE;
        (void)usb_control_xfer(dev,
                               USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE,
                               HID_REQ_SET_PROTOCOL, 0U, iface->bInterfaceNumber,
                               NULL, 0U);
    } else {
        hd->used = 0U;
        return 0;
    }

    if (hd->state.role == HID_ROLE_KBD) {
        (void)usb_control_xfer(dev,
                               USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE,
                               HID_REQ_SET_IDLE, 0U, iface->bInterfaceNumber,
                               NULL, 0U);
    }

    if (dev->hc->ops->configure_ep && !dev->hc->ops->configure_ep(dev->hc, dev, &hd->ep_in)) {
        hd->used = 0U;
        return 0;
    }

    int req32 = (dev->hc->type != USB_HC_XHCI);
    hd->buf_phys = usb_dma_alloc_page(req32);
    if (!hd->buf_phys) {
        hd->used = 0U;
        return 0;
    }
    hd->buf = (uint8_t *)(uintptr_t)hd->buf_phys;
    hd->report_len = hd->ep_in.max_packet;

    if (!dev->hc->ops->start_intr_in(dev->hc, dev, &hd->ep_in, hd->buf, hd->report_len)) {
        usb_dma_free_page(hd->buf_phys);
        hd->used = 0U;
        return 0;
    }

    usb_log_str("usb: HID ");
    if (hd->state.role == HID_ROLE_KBD)         usb_log_str("keyboard");
    else if (hd->state.role == HID_ROLE_TABLET) usb_log_str("tablet");
    else                                        usb_log_str("mouse");
    usb_log_str(hd->boot_mode ? " (boot)" : " (report)");
    usb_log_str(" addr=");
    usb_log_u32(dev->address);
    usb_log_str(" ep=");
    usb_log_u32(hd->ep_in.addr & 0x0FU);
    usb_log_str("\n");

    return 1;
}

void usb_hid_detach_device(usb_device_t *dev) {
    if (!dev) {
        return;
    }
    for (uint32_t i = 0; i < HID_MAX_DEVICES; ++i) {
        hid_device_t *hd = &g_hid_devs[i];
        if (hd->used && hd->dev == dev) {
            if (hd->state.role == HID_ROLE_KBD) {
                input_set_usb_modifiers(0U);
            }
            if (dev->hc && dev->hc->ops && dev->hc->ops->free_ep) {
                dev->hc->ops->free_ep(dev->hc, dev, &hd->ep_in);
            }
            if (hd->buf_phys) {
                usb_dma_free_page(hd->buf_phys);
            }
            memset(hd, 0, sizeof(*hd));
        }
    }
}

void usb_hid_poll(void) {
    uint8_t want_leds = g_target_leds;

    for (uint32_t i = 0; i < HID_MAX_DEVICES; ++i) {
        hid_device_t *hd = &g_hid_devs[i];
        if (!hd->used || !hd->dev || !hd->dev->hc || !hd->dev->hc->ops) {
            continue;
        }

        uint16_t actual = 0U;
        int got = hd->dev->hc->ops->poll_intr_in(hd->dev->hc, hd->dev, &hd->ep_in, &actual);
        if (got > 0) {
            if (hd->boot_mode) {
                if (hd->state.role == HID_ROLE_KBD) {
                    hid_core_process_boot_kbd(&hd->state, hd->buf, actual);
                } else {
                    hid_core_process_boot_mouse(hd->buf, actual);
                }
            } else {
                hid_core_process_report(&hd->state, hd->buf, actual, g_screen_w, g_screen_h);
            }
            memset(hd->buf, 0, hd->report_len);
            (void)hd->dev->hc->ops->start_intr_in(hd->dev->hc, hd->dev,
                                                  &hd->ep_in, hd->buf, hd->report_len);
        } else if (got < 0) {
            memset(hd->buf, 0, hd->report_len);
            (void)hd->dev->hc->ops->start_intr_in(hd->dev->hc, hd->dev,
                                                  &hd->ep_in, hd->buf, hd->report_len);
        }

        if (hd->state.role == HID_ROLE_KBD && hd->last_leds != want_leds) {
            hid_send_leds(hd, want_leds);
        }
    }
}

void usb_hid_get_stats(uint32_t *keyboards, uint32_t *mice, uint32_t *tablets) {
    uint32_t k = 0, m = 0, t = 0;
    for (uint32_t i = 0; i < HID_MAX_DEVICES; ++i) {
        if (!g_hid_devs[i].used) continue;
        if (g_hid_devs[i].state.role == HID_ROLE_KBD)         ++k;
        else if (g_hid_devs[i].state.role == HID_ROLE_MOUSE)  ++m;
        else if (g_hid_devs[i].state.role == HID_ROLE_TABLET) ++t;
    }
    if (keyboards) *keyboards = k;
    if (mice)      *mice = m;
    if (tablets)   *tablets = t;
}
