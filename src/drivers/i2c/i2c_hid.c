#include "drivers/hid_core.h"
#include "drivers/i2c/acpi_i2c.h"
#include "drivers/i2c/dw_i2c.h"
#include "drivers/i2c/i2c_hid.h"
#include "drivers/input.h"
#include "drivers/usb/usb.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);

/* Microsoft HID-over-I2C v1.0 opcodes */
#define I2C_HID_OP_RESET     0x01U
#define I2C_HID_OP_SET_REP   0x03U
#define I2C_HID_OP_SET_POWER 0x08U
#define I2C_HID_PWR_ON       0x00U

#define I2C_HID_MAX_DEVS     4U
#define I2C_HID_MAX_REPORT   1024U
#define I2C_HID_MAX_RDESC    2048U

typedef struct __attribute__((packed)) {
    uint16_t wHIDDescLength;
    uint16_t bcdVersion;
    uint16_t wReportDescLength;
    uint16_t wReportDescRegister;
    uint16_t wInputRegister;
    uint16_t wMaxInputLength;
    uint16_t wOutputRegister;
    uint16_t wMaxOutputLength;
    uint16_t wCommandRegister;
    uint16_t wDataRegister;
    uint16_t wVendorID;
    uint16_t wProductID;
    uint16_t wVersionID;
    uint32_t reserved;
} i2c_hid_desc_t;

typedef struct {
    uint8_t          used;
    uint16_t         addr7;
    uint16_t         hid_desc_reg;
    uint8_t          last_leds;
    uint8_t          saw_report;
    uint8_t          ptp_tried;
    uint32_t         idle_polls;
    dw_i2c_ctrl_t   *ctrl;
    i2c_hid_desc_t   desc;
    hid_desc_state_t state;
    uint8_t         *in_buf;
} i2c_hid_dev_t;

static i2c_hid_dev_t    g_devs[I2C_HID_MAX_DEVS];
static i2c_hid_stats_t  g_stats;
static uint32_t         g_screen_w = 1280U;
static uint32_t         g_screen_h = 800U;
static volatile uint8_t g_target_leds = 0U;

static void i2c_hid_led_listener(uint8_t led_mask) {
    g_target_leds = led_mask;
}

static int i2c_hid_valid_desc(const i2c_hid_desc_t *d) {
    return d->wHIDDescLength == 0x001EU &&
           d->bcdVersion == 0x0100U &&
           d->wReportDescLength > 0U &&
           d->wReportDescLength <= I2C_HID_MAX_RDESC &&
           d->wMaxInputLength >= 3U &&
           d->wMaxInputLength <= I2C_HID_MAX_REPORT;
}

static int i2c_hid_send_cmd(dw_i2c_ctrl_t *c, uint16_t addr7,
                            uint16_t cmd_reg, uint8_t opcode, uint8_t param) {
    uint8_t buf[4];
    buf[0] = (uint8_t)(cmd_reg & 0xFFU);
    buf[1] = (uint8_t)(cmd_reg >> 8);
    buf[2] = param;
    buf[3] = opcode;
    return dw_i2c_write(c, addr7, buf, 4U);
}

static int i2c_hid_try_attach(dw_i2c_ctrl_t *c, uint16_t addr7, uint16_t desc_reg) {
    if (!c) {
        return 0;
    }

    /* Deduplicate already-attached (ctrl, addr7) */
    for (uint32_t i = 0; i < I2C_HID_MAX_DEVS; ++i) {
        if (g_devs[i].used && g_devs[i].ctrl == c && g_devs[i].addr7 == addr7) {
            return 0;
        }
    }

    i2c_hid_dev_t *slot = NULL;
    for (uint32_t i = 0; i < I2C_HID_MAX_DEVS; ++i) {
        if (!g_devs[i].used) {
            slot = &g_devs[i];
            break;
        }
    }
    if (!slot) {
        return 0;
    }

    uint8_t reg_le[2] = {(uint8_t)(desc_reg & 0xFFU), (uint8_t)(desc_reg >> 8)};
    i2c_hid_desc_t hd;
    memset(&hd, 0, sizeof(hd));
    if (!dw_i2c_write_read(c, addr7, reg_le, 2U, (uint8_t *)&hd, sizeof(hd))) {
        return 0;
    }
    if (!i2c_hid_valid_desc(&hd)) {
        return 0;
    }

    /* Power ON and RESET device per Microsoft HID-over-I2C v1.0 */
    (void)i2c_hid_send_cmd(c, addr7, hd.wCommandRegister, I2C_HID_OP_SET_POWER, I2C_HID_PWR_ON);
#ifndef SWANOS_HOST_TEST
    usb_delay_ms(5U);
#endif
    (void)i2c_hid_send_cmd(c, addr7, hd.wCommandRegister, I2C_HID_OP_RESET, 0x00U);
#ifndef SWANOS_HOST_TEST
    usb_delay_ms(10U);
#endif
    uint8_t sentinel[2];
    (void)dw_i2c_read(c, addr7, sentinel, 2U); /* Optional 0x0000 reset response */

    uint8_t *rdesc = (uint8_t *)kmalloc(hd.wReportDescLength);
    if (!rdesc) {
        return 0;
    }
    memset(rdesc, 0, hd.wReportDescLength);

    uint8_t rreg_le[2] = {
        (uint8_t)(hd.wReportDescRegister & 0xFFU),
        (uint8_t)(hd.wReportDescRegister >> 8),
    };
    int got_rd = dw_i2c_write_read(c, addr7, rreg_le, 2U, rdesc, hd.wReportDescLength);
    if (!got_rd) {
        kfree(rdesc);
        return 0;
    }

    memset(slot, 0, sizeof(*slot));
    int parsed = hid_core_parse_report_desc(&slot->state, rdesc, hd.wReportDescLength);
    kfree(rdesc);
    if (!parsed) {
        return 0;
    }

    slot->in_buf = (uint8_t *)kmalloc(hd.wMaxInputLength);
    if (!slot->in_buf) {
        return 0;
    }
    memset(slot->in_buf, 0, hd.wMaxInputLength);

    slot->used = 1U;
    slot->addr7 = addr7;
    slot->hid_desc_reg = desc_reg;
    slot->last_leds = 0xFFU;
    slot->ctrl = c;
    slot->desc = hd;

#ifndef SWANOS_HOST_TEST
    usb_log_str("i2c-hid: ");
    if (slot->state.role == HID_ROLE_KBD)         usb_log_str("keyboard");
    else if (slot->state.role == HID_ROLE_TABLET) usb_log_str("touchpad/tablet");
    else                                          usb_log_str("mouse");
    usb_log_str(" addr=");
    usb_log_hex32(addr7);
    usb_log_str(" reg=");
    usb_log_hex32(desc_reg);
    usb_log_str("\n");
#endif

    return 1;
}

/*
 * Microsoft HID-over-I2C v1.0 SET_REPORT (Feature, opcode 0x03) to switch a
 * silent Precision Touchpad into active touchpad mode (0x03).
 */
static void i2c_hid_set_input_mode(i2c_hid_dev_t *d, uint8_t mode) {
    if (!d || !d->ctrl || !d->state.has_input_mode) {
        return;
    }
    if (d->desc.wCommandRegister == 0U || d->desc.wDataRegister == 0U) {
        return;
    }

    uint8_t rid = d->state.input_mode_rid;
    uint8_t pkt[12];
    uint16_t n = 0U;

    /* Command register address + SET_REPORT command */
    pkt[n++] = (uint8_t)(d->desc.wCommandRegister & 0xFFU);
    pkt[n++] = (uint8_t)(d->desc.wCommandRegister >> 8);
    if (rid < 15U) {
        pkt[n++] = (uint8_t)(0x30U | rid); /* ReportType=Feature(3) | ReportID */
        pkt[n++] = I2C_HID_OP_SET_REP;
    } else {
        pkt[n++] = 0x3FU;                  /* Extended Report ID marker */
        pkt[n++] = I2C_HID_OP_SET_REP;
        pkt[n++] = rid;
    }

    /* Data register address + length + Feature report payload */
    uint16_t dlen = (uint16_t)(2U + (rid != 0U ? 1U : 0U) + 1U);
    pkt[n++] = (uint8_t)(d->desc.wDataRegister & 0xFFU);
    pkt[n++] = (uint8_t)(d->desc.wDataRegister >> 8);
    pkt[n++] = (uint8_t)(dlen & 0xFFU);
    pkt[n++] = (uint8_t)(dlen >> 8);
    if (rid != 0U) {
        pkt[n++] = rid;
    }
    pkt[n++] = mode;

    (void)dw_i2c_write(d->ctrl, d->addr7, pkt, n);
#ifndef SWANOS_HOST_TEST
    usb_log_str("i2c-hid: PTP Input Mode set to ");
    usb_log_u32(mode);
    usb_log_str(" addr=");
    usb_log_hex32(d->addr7);
    usb_log_str("\n");
#endif
}

static void i2c_hid_send_leds(i2c_hid_dev_t *d, uint8_t led_mask) {
    if (!d || d->state.role != HID_ROLE_KBD || d->desc.wOutputRegister == 0U) {
        return;
    }
    uint8_t payload[4];
    uint16_t rid = 0U;
    uint16_t plen = hid_core_pack_leds(&d->state, led_mask, payload, sizeof(payload), &rid);
    if (plen == 0U) {
        return;
    }

    /* Output report format: [out_reg_lo, out_reg_hi, len_lo, len_hi, payload...] */
    uint8_t pkt[8];
    uint16_t total_len = (uint16_t)(2U + plen);
    pkt[0] = (uint8_t)(d->desc.wOutputRegister & 0xFFU);
    pkt[1] = (uint8_t)(d->desc.wOutputRegister >> 8);
    pkt[2] = (uint8_t)(total_len & 0xFFU);
    pkt[3] = (uint8_t)(total_len >> 8);
    for (uint16_t i = 0; i < plen; ++i) {
        pkt[4U + i] = payload[i];
    }
    (void)dw_i2c_write(d->ctrl, d->addr7, pkt, (uint16_t)(4U + plen));
    d->last_leds = led_mask;
}

int i2c_hid_init(uint32_t screen_w, uint32_t screen_h) {
    memset(g_devs, 0, sizeof(g_devs));
    memset(&g_stats, 0, sizeof(g_stats));
    g_screen_w = (screen_w > 0U) ? screen_w : 1280U;
    g_screen_h = (screen_h > 0U) ? screen_h : 800U;
    g_target_leds = input_get_lock_leds();
    input_register_led_listener(i2c_hid_led_listener);

    acpi_i2c_info_t acpi;
    memset(&acpi, 0, sizeof(acpi));
#ifndef SWANOS_HOST_TEST
    (void)acpi_i2c_scan(boot_get_acpi_rsdp(), &acpi);
#endif
    g_stats.acpi_devices = acpi.hid_count;

    uint32_t intel_n = 0U, amd_n = 0U;
    g_stats.ctrl_count = (uint32_t)dw_i2c_discover(&acpi, &intel_n, &amd_n);
    g_stats.intel_ctrls = intel_n;
    g_stats.amd_ctrls = amd_n;

    if (g_stats.ctrl_count == 0U) {
        return 0;
    }

    /* 1. Try ACPI-discovered PNP0C50 / ACPI0C50 devices first */
    for (uint32_t i = 0; i < acpi.hid_count; ++i) {
        const acpi_i2c_hid_dev_t *ad = &acpi.hids[i];
        int attached = 0;
        for (uint32_t ci = 0; ci < g_stats.ctrl_count && !attached; ++ci) {
            dw_i2c_ctrl_t *c = dw_i2c_get_ctrl(ci);
            if (ad->ctrl_hint[0] != '\0') {
                /* Prefer matching controller name if available */
                int match = 1;
                for (uint32_t k = 0; k < 4U; ++k) {
                    if (ad->ctrl_hint[k] == '\0' || c->name[k] == '\0') break;
                    if (ad->ctrl_hint[k] != c->name[k]) {
                        match = 0;
                        break;
                    }
                }
                if (!match) continue;
            }
            if (i2c_hid_try_attach(c, ad->slave_addr, ad->hid_desc_reg)) {
                g_stats.hid_devices++;
                attached = 1;
            }
        }
        /* If hint didn't match any controller name, try all controllers */
        if (!attached) {
            for (uint32_t ci = 0; ci < g_stats.ctrl_count && !attached; ++ci) {
                if (i2c_hid_try_attach(dw_i2c_get_ctrl(ci), ad->slave_addr, ad->hid_desc_reg)) {
                    g_stats.hid_devices++;
                    attached = 1;
                }
            }
        }
    }

    /* 2. Bounded fallback probe if ACPI yielded no working I2C-HID device */
    if (g_stats.hid_devices == 0U) {
        static const uint16_t k_addrs[] = {0x15U, 0x2CU, 0x20U, 0x38U, 0x5DU, 0x40U, 0x10U, 0x14U};
        static const uint16_t k_regs[]  = {0x0001U, 0x0020U, 0x0000U};
        for (uint32_t ci = 0; ci < g_stats.ctrl_count; ++ci) {
            dw_i2c_ctrl_t *c = dw_i2c_get_ctrl(ci);
            for (uint32_t ai = 0; ai < (sizeof(k_addrs) / sizeof(k_addrs[0])); ++ai) {
                for (uint32_t ri = 0; ri < (sizeof(k_regs) / sizeof(k_regs[0])); ++ri) {
                    if (i2c_hid_try_attach(c, k_addrs[ai], k_regs[ri])) {
                        g_stats.hid_devices++;
                        break;
                    }
                }
            }
        }
    }

    return g_stats.hid_devices > 0U;
}

void i2c_hid_poll(void) {
    uint8_t want_leds = g_target_leds;

    for (uint32_t i = 0; i < I2C_HID_MAX_DEVS; ++i) {
        i2c_hid_dev_t *d = &g_devs[i];
        if (!d->used || !d->ctrl || !d->in_buf) {
            continue;
        }

        if (dw_i2c_read(d->ctrl, d->addr7, d->in_buf, d->desc.wMaxInputLength)) {
            uint16_t pkt_len = (uint16_t)((uint16_t)d->in_buf[0] |
                                          ((uint16_t)d->in_buf[1] << 8));
            if (pkt_len >= 3U && pkt_len != 0xFFFFU && pkt_len <= d->desc.wMaxInputLength) {
                d->saw_report = 1U;
                hid_core_process_report(&d->state, d->in_buf + 2, (uint16_t)(pkt_len - 2U),
                                        g_screen_w, g_screen_h);
            }
        }

        /* If a Precision Touchpad stays silent after ~2.5s (~150 polls), wake PTP mode. */
        if (!d->saw_report && !d->ptp_tried && d->state.has_input_mode) {
            d->idle_polls++;
            if (d->idle_polls >= 150U) {
                d->ptp_tried = 1U;
                i2c_hid_set_input_mode(d, 0x03U);
            }
        }

        if (d->state.role == HID_ROLE_KBD && d->last_leds != want_leds) {
            i2c_hid_send_leds(d, want_leds);
        }
    }
}

void i2c_hid_get_stats(i2c_hid_stats_t *out) {
    if (out) {
        *out = g_stats;
    }
}
