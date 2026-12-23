#include "drivers/i2c/dw_i2c.h"

#ifndef SWANOS_HOST_TEST
#include "drivers/pci.h"
#include "drivers/usb/usb.h"
#include "kernel/swanos.h"
#endif

#include <stddef.h>

void *memset(void *dst, int value, size_t count);

/* Standard DesignWare APB I2C registers */
#define DW_IC_CON            0x00U
#define DW_IC_TAR            0x04U
#define DW_IC_DATA_CMD       0x10U
#define DW_IC_SS_SCL_HCNT    0x14U
#define DW_IC_SS_SCL_LCNT    0x18U
#define DW_IC_FS_SCL_HCNT    0x1CU
#define DW_IC_FS_SCL_LCNT    0x20U
#define DW_IC_INTR_MASK      0x30U
#define DW_IC_RAW_INTR_STAT  0x34U
#define DW_IC_CLR_INTR       0x40U
#define DW_IC_CLR_TX_ABRT    0x54U
#define DW_IC_ENABLE         0x6CU
#define DW_IC_STATUS         0x70U
#define DW_IC_TXFLR          0x74U
#define DW_IC_RXFLR          0x78U
#define DW_IC_TX_ABRT_SOURCE 0x80U
#define DW_IC_ENABLE_STATUS  0x9CU
#define DW_IC_COMP_TYPE      0xFCU

#define DW_IC_COMP_TYPE_VAL  0x44570140U

/* Intel LPSS / Serial IO private registers */
#define LPSS_PRIV_CLOCK      0x200U
#define LPSS_PRIV_RESETS     0x204U

/* IC_CON bits */
#define DW_CON_MASTER        (1U << 0)
#define DW_CON_SPEED_STD     (1U << 1)
#define DW_CON_SPEED_FAST    (2U << 1)
#define DW_CON_RESTART_EN    (1U << 5)
#define DW_CON_SLAVE_DIS     (1U << 6)

/* IC_DATA_CMD bits */
#define DW_CMD_READ          (1U << 8)
#define DW_CMD_STOP          (1U << 9)
#define DW_CMD_RESTART       (1U << 10)

/* IC_STATUS bits */
#define DW_ST_TFNF           (1U << 1)
#define DW_ST_TFE            (1U << 2)
#define DW_ST_RFNE           (1U << 3)
#define DW_ST_MST_ACTIVITY   (1U << 5)

/* IC_RAW_INTR_STAT bits */
#define DW_INTR_TX_ABRT      (1U << 6)

#define DW_POLL_LIMIT        200000U

static dw_i2c_ctrl_t g_ctrls[DW_I2C_MAX_CTRLS];
static uint32_t      g_ctrl_count = 0U;

static inline uint32_t dw_r32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void dw_w32(volatile uint8_t *base, uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(base + off) = v;
}

static int dw_set_enable(dw_i2c_ctrl_t *c, int enable) {
    uint32_t target = enable ? 1U : 0U;
    dw_w32(c->mmio, DW_IC_ENABLE, target);
    for (uint32_t i = 0; i < DW_POLL_LIMIT; ++i) {
        if ((dw_r32(c->mmio, DW_IC_ENABLE_STATUS) & 1U) == target) {
            return 1;
        }
#ifndef SWANOS_HOST_TEST
        __asm__ volatile("pause");
#endif
    }
    return 0;
}

int dw_i2c_init_mmio(dw_i2c_ctrl_t *c, volatile uint8_t *mmio, uint32_t mmio_len,
                     int is_intel_lpss, int is_amd, const char *name) {
    if (!c || !mmio || mmio_len < 0x100U) {
        return 0;
    }

    if (is_intel_lpss && mmio_len >= 0x208U) {
        /* Release LPSS private reset and enable clock gating if needed */
        uint32_t rst = dw_r32(mmio, LPSS_PRIV_RESETS);
        if ((rst & 0x03U) != 0x03U) {
            dw_w32(mmio, LPSS_PRIV_RESETS, rst | 0x07U);
#ifndef SWANOS_HOST_TEST
            usb_delay_ms(5U);
#endif
        }
        uint32_t clk = dw_r32(mmio, LPSS_PRIV_CLOCK);
        if ((clk & 0x01U) == 0U) {
            dw_w32(mmio, LPSS_PRIV_CLOCK, clk | 0x01U);
        }
    }

    uint32_t comp = dw_r32(mmio, DW_IC_COMP_TYPE);
    if (comp != DW_IC_COMP_TYPE_VAL) {
        return 0;
    }

    memset(c, 0, sizeof(*c));
    c->mmio = mmio;
    c->mmio_len = mmio_len;
    c->is_amd = is_amd ? 1U : 0U;
    c->speed_fast = 1U;
    if (name) {
        for (uint32_t i = 0; i < 7U && name[i] != '\0'; ++i) {
            c->name[i] = name[i];
        }
    }

    (void)dw_set_enable(c, 0);
    dw_w32(c->mmio, DW_IC_INTR_MASK, 0U);
    (void)dw_r32(c->mmio, DW_IC_CLR_INTR);

    /* Preserve firmware-programmed SCL timing when non-zero */
    if (dw_r32(c->mmio, DW_IC_SS_SCL_HCNT) == 0U ||
        dw_r32(c->mmio, DW_IC_SS_SCL_LCNT) == 0U) {
        dw_w32(c->mmio, DW_IC_SS_SCL_HCNT, 500U);
        dw_w32(c->mmio, DW_IC_SS_SCL_LCNT, 500U);
    }
    if (dw_r32(c->mmio, DW_IC_FS_SCL_HCNT) == 0U ||
        dw_r32(c->mmio, DW_IC_FS_SCL_LCNT) == 0U) {
        dw_w32(c->mmio, DW_IC_FS_SCL_HCNT, 120U);
        dw_w32(c->mmio, DW_IC_FS_SCL_LCNT, 130U);
    }

    uint32_t con = DW_CON_MASTER | DW_CON_SLAVE_DIS | DW_CON_RESTART_EN |
                   (c->speed_fast ? DW_CON_SPEED_FAST : DW_CON_SPEED_STD);
    dw_w32(c->mmio, DW_IC_CON, con);
    return 1;
}

static int dw_prepare_target(dw_i2c_ctrl_t *c, uint16_t addr7) {
    if (!c || !c->mmio || addr7 < 0x08U || addr7 > 0x77U) {
        return 0;
    }
    (void)dw_set_enable(c, 0);
    (void)dw_r32(c->mmio, DW_IC_CLR_INTR);
    (void)dw_r32(c->mmio, DW_IC_CLR_TX_ABRT);
    dw_w32(c->mmio, DW_IC_TAR, (uint32_t)(addr7 & 0x7FU));
    dw_w32(c->mmio, DW_IC_INTR_MASK, 0U);
    return dw_set_enable(c, 1);
}

static int dw_wait_tx_space(dw_i2c_ctrl_t *c) {
    for (uint32_t i = 0; i < DW_POLL_LIMIT; ++i) {
        if (dw_r32(c->mmio, DW_IC_RAW_INTR_STAT) & DW_INTR_TX_ABRT) {
            return 0;
        }
        if (dw_r32(c->mmio, DW_IC_STATUS) & DW_ST_TFNF) {
            return 1;
        }
#ifndef SWANOS_HOST_TEST
        __asm__ volatile("pause");
#endif
    }
    return 0;
}

static int dw_wait_rx_byte(dw_i2c_ctrl_t *c, uint8_t *out) {
    for (uint32_t i = 0; i < DW_POLL_LIMIT; ++i) {
        if (dw_r32(c->mmio, DW_IC_RAW_INTR_STAT) & DW_INTR_TX_ABRT) {
            return 0;
        }
        if (dw_r32(c->mmio, DW_IC_STATUS) & DW_ST_RFNE) {
            *out = (uint8_t)(dw_r32(c->mmio, DW_IC_DATA_CMD) & 0xFFU);
            return 1;
        }
#ifndef SWANOS_HOST_TEST
        __asm__ volatile("pause");
#endif
    }
    return 0;
}

static int dw_finish(dw_i2c_ctrl_t *c, int ok) {
    if (ok) {
        for (uint32_t i = 0; i < DW_POLL_LIMIT; ++i) {
            if (dw_r32(c->mmio, DW_IC_RAW_INTR_STAT) & DW_INTR_TX_ABRT) {
                ok = 0;
                break;
            }
            uint32_t st = dw_r32(c->mmio, DW_IC_STATUS);
            if ((st & DW_ST_TFE) != 0U && (st & DW_ST_MST_ACTIVITY) == 0U) {
                break;
            }
#ifndef SWANOS_HOST_TEST
            __asm__ volatile("pause");
#endif
        }
    }
    if (!ok) {
        (void)dw_r32(c->mmio, DW_IC_CLR_TX_ABRT);
    }
    (void)dw_set_enable(c, 0);
    return ok;
}

int dw_i2c_write(dw_i2c_ctrl_t *c, uint16_t addr7, const uint8_t *buf, uint16_t len) {
    if (!c || !buf || len == 0U) {
        return 0;
    }
    if (!dw_prepare_target(c, addr7)) {
        return 0;
    }

    int ok = 1;
    for (uint16_t i = 0; i < len; ++i) {
        if (!dw_wait_tx_space(c)) {
            ok = 0;
            break;
        }
        uint32_t cmd = (uint32_t)buf[i];
        if (i + 1U == len) {
            cmd |= DW_CMD_STOP;
        }
        dw_w32(c->mmio, DW_IC_DATA_CMD, cmd);
    }
    return dw_finish(c, ok);
}

int dw_i2c_read(dw_i2c_ctrl_t *c, uint16_t addr7, uint8_t *buf, uint16_t len) {
    if (!c || !buf || len == 0U) {
        return 0;
    }
    if (!dw_prepare_target(c, addr7)) {
        return 0;
    }

    /* Pipeline up to 16 read commands at a time to stay inside small FIFOs */
    uint16_t issued = 0U;
    uint16_t received = 0U;
    int ok = 1;

    while (received < len) {
        while (issued < len && (issued - received) < 16U) {
            if (!dw_wait_tx_space(c)) {
                ok = 0;
                break;
            }
            uint32_t cmd = DW_CMD_READ;
            if (issued + 1U == len) {
                cmd |= DW_CMD_STOP;
            }
            dw_w32(c->mmio, DW_IC_DATA_CMD, cmd);
            issued++;
        }
        if (!ok) {
            break;
        }
        if (!dw_wait_rx_byte(c, &buf[received])) {
            ok = 0;
            break;
        }
        received++;
    }
    return dw_finish(c, ok);
}

int dw_i2c_write_read(dw_i2c_ctrl_t *c, uint16_t addr7,
                      const uint8_t *wbuf, uint16_t wlen,
                      uint8_t *rbuf, uint16_t rlen) {
    if (!c || !wbuf || wlen == 0U || !rbuf || rlen == 0U) {
        return 0;
    }
    if (!dw_prepare_target(c, addr7)) {
        return 0;
    }

    int ok = 1;
    for (uint16_t i = 0; i < wlen; ++i) {
        if (!dw_wait_tx_space(c)) {
            ok = 0;
            break;
        }
        dw_w32(c->mmio, DW_IC_DATA_CMD, (uint32_t)wbuf[i]);
    }

    uint16_t issued = 0U;
    uint16_t received = 0U;
    while (ok && received < rlen) {
        while (issued < rlen && (issued - received) < 16U) {
            if (!dw_wait_tx_space(c)) {
                ok = 0;
                break;
            }
            uint32_t cmd = DW_CMD_READ;
            if (issued == 0U) {
                cmd |= DW_CMD_RESTART;
            }
            if (issued + 1U == rlen) {
                cmd |= DW_CMD_STOP;
            }
            dw_w32(c->mmio, DW_IC_DATA_CMD, cmd);
            issued++;
        }
        if (!ok) {
            break;
        }
        if (!dw_wait_rx_byte(c, &rbuf[received])) {
            ok = 0;
            break;
        }
        received++;
    }
    return dw_finish(c, ok);
}

uint32_t dw_i2c_get_count(void) {
    return g_ctrl_count;
}

dw_i2c_ctrl_t *dw_i2c_get_ctrl(uint32_t idx) {
    if (idx >= g_ctrl_count) {
        return NULL;
    }
    return &g_ctrls[idx];
}

int dw_i2c_discover(const acpi_i2c_info_t *acpi,
                    uint32_t *intel_count_out,
                    uint32_t *amd_count_out) {
    memset(g_ctrls, 0, sizeof(g_ctrls));
    g_ctrl_count = 0U;
    uint32_t intel_n = 0U;
    uint32_t amd_n = 0U;

#ifndef SWANOS_HOST_TEST
    /* 1. Intel LPSS / Serial IO DesignWare I2C on PCI (class 0x0C, subclass 0x80) */
    for (uint32_t bus = 0; bus < 256U && g_ctrl_count < DW_I2C_MAX_CTRLS; ++bus) {
        for (uint32_t slot = 0; slot < 32U && g_ctrl_count < DW_I2C_MAX_CTRLS; ++slot) {
            uint16_t v0 = pci_read16((uint8_t)bus, (uint8_t)slot, 0U, 0x00U);
            if (v0 == 0xFFFFU) continue;
            uint8_t hdr = pci_read8((uint8_t)bus, (uint8_t)slot, 0U, 0x0EU);
            uint32_t max_f = (hdr & 0x80U) ? 8U : 1U;
            for (uint32_t fn = 0; fn < max_f && g_ctrl_count < DW_I2C_MAX_CTRLS; ++fn) {
                uint16_t v = (fn == 0U) ? v0
                    : pci_read16((uint8_t)bus, (uint8_t)slot, (uint8_t)fn, 0x00U);
                if (v != 0x8086U) continue;
                uint8_t cc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)fn, 0x0BU);
                uint8_t sc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)fn, 0x0AU);
                if (cc != 0x0CU || sc != 0x80U) continue;

                pci_device_t dev;
                memset(&dev, 0, sizeof(dev));
                dev.bus = (uint8_t)bus;
                dev.slot = (uint8_t)slot;
                dev.func = (uint8_t)fn;
                dev.vendor_id = v;
                uint64_t base = 0ULL, sz = 0ULL;
                int is_io = 0;
                if (!pci_read_bar(&dev, 0U, &base, &sz, &is_io) || is_io) {
                    continue;
                }
                pci_ensure_d0(&dev);
                if (sz < 0x1000ULL) sz = 0x1000ULL;
                volatile uint8_t *mmio = (volatile uint8_t *)usb_mmio_map(base, sz);
                if (!mmio) continue;
                pci_enable_bus_master_mmio(&dev);

                char nm[8] = {'I', '2', 'C', (char)('0' + intel_n), 0};
                if (dw_i2c_init_mmio(&g_ctrls[g_ctrl_count], mmio, (uint32_t)sz, 1, 0, nm)) {
                    g_ctrl_count++;
                    intel_n++;
                }
            }
        }
    }

    /* 2. AMD AMDI0010 / AMDI0019 DesignWare I2C from ACPI */
    if (acpi) {
        for (uint32_t i = 0; i < acpi->ctrl_count && g_ctrl_count < DW_I2C_MAX_CTRLS; ++i) {
            uint64_t base = acpi->ctrls[i].mmio_base;
            uint32_t sz   = acpi->ctrls[i].mmio_len;
            if (sz < 0x1000U) sz = 0x1000U;
            volatile uint8_t *mmio = (volatile uint8_t *)usb_mmio_map(base, sz);
            if (!mmio) continue;
            if (dw_i2c_init_mmio(&g_ctrls[g_ctrl_count], mmio, sz, 0, 1,
                                 acpi->ctrls[i].name)) {
                g_ctrl_count++;
                amd_n++;
            }
        }
    }
#else
    (void)acpi;
#endif

    if (intel_count_out) *intel_count_out = intel_n;
    if (amd_count_out)   *amd_count_out   = amd_n;
    return (int)g_ctrl_count;
}
