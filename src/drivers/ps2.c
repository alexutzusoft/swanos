#include "arch/irq.h"
#include "drivers/ps2.h"

#define PS2_CMD_READ_CONFIG  0x20U
#define PS2_CMD_WRITE_CONFIG 0x60U
#define PS2_CMD_DISABLE_AUX  0xA7U
#define PS2_CMD_ENABLE_AUX   0xA8U
#define PS2_CMD_DISABLE_KBD  0xADU
#define PS2_CMD_ENABLE_KBD   0xAEU
#define PS2_CMD_WRITE_AUX    0xD4U

#define PS2_CFG_IRQ1_EN      (1U << 0)
#define PS2_CFG_IRQ12_EN     (1U << 1)
#define PS2_CFG_KBD_CLK_DIS  (1U << 4)
#define PS2_CFG_AUX_CLK_DIS  (1U << 5)
#define PS2_CFG_TRANSLATE    (1U << 6)

#define PS2_WAIT_LIMIT       500000U
#define PS2_FLUSH_LIMIT      128U

static int g_mouse_ready = 0;

int ps2_wait_write(void) {
    for (uint32_t i = 0; i < PS2_WAIT_LIMIT; ++i) {
        if ((io_inb(PS2_STATUS) & PS2_SR_IBF) == 0U) {
            return 1;
        }
    }
    return 0;
}

int ps2_wait_read(void) {
    for (uint32_t i = 0; i < PS2_WAIT_LIMIT; ++i) {
        if ((io_inb(PS2_STATUS) & PS2_SR_OBF) != 0U) {
            return 1;
        }
    }
    return 0;
}

void ps2_flush(void) {
    for (uint32_t i = 0; i < PS2_FLUSH_LIMIT; ++i) {
        if ((io_inb(PS2_STATUS) & PS2_SR_OBF) == 0U) {
            break;
        }
        (void)io_inb(PS2_DATA);
    }
}

static int ps2_write_cmd(uint8_t cmd) {
    if (!ps2_wait_write()) {
        return 0;
    }
    io_outb(PS2_CMD, cmd);
    return 1;
}

static int ps2_write_data(uint8_t data) {
    if (!ps2_wait_write()) {
        return 0;
    }
    io_outb(PS2_DATA, data);
    return 1;
}

int ps2_read_data(uint8_t *out) {
    if (!out || !ps2_wait_read()) {
        return 0;
    }
    *out = io_inb(PS2_DATA);
    return 1;
}

/* Read a byte strictly from the keyboard port (AUX == 0). */
int ps2_read_kbd_data(uint8_t *out) {
    if (!out) {
        return 0;
    }
    for (uint32_t i = 0; i < PS2_WAIT_LIMIT; ++i) {
        uint8_t st = io_inb(PS2_STATUS);
        if ((st & PS2_SR_OBF) != 0U) {
            if ((st & PS2_SR_AUX) == 0U) {
                *out = io_inb(PS2_DATA);
                return 1;
            }
            /* Leave AUX byte unread so touchpad packets are never stolen. */
            return 0;
        }
    }
    return 0;
}

/* Read a byte strictly from the aux/mouse/touchpad port (AUX == 1). */
int ps2_read_aux_data(uint8_t *out) {
    if (!out) {
        return 0;
    }
    for (uint32_t i = 0; i < PS2_WAIT_LIMIT; ++i) {
        uint8_t st = io_inb(PS2_STATUS);
        if ((st & PS2_SR_OBF) != 0U) {
            uint8_t b = io_inb(PS2_DATA);
            if ((st & PS2_SR_AUX) != 0U) {
                *out = b;
                return 1;
            }
        }
    }
    return 0;
}

int ps2_write_kbd(uint8_t byte) {
    return ps2_write_data(byte);
}

int ps2_write_mouse(uint8_t byte) {
    if (!ps2_write_cmd(PS2_CMD_WRITE_AUX)) {
        return 0;
    }
    return ps2_write_data(byte);
}

int ps2_mouse_ready(void) {
    return g_mouse_ready;
}

int ps2_init(uint32_t screen_w, uint32_t screen_h) {
    g_mouse_ready = 0;

    /* Mask keyboard and mouse IRQs during controller reconfiguration. */
    pic_set_mask(1);
    pic_set_mask(12);

    if (!ps2_write_cmd(PS2_CMD_DISABLE_KBD) ||
        !ps2_write_cmd(PS2_CMD_DISABLE_AUX)) {
        return 0;
    }
    ps2_flush();

    uint8_t config = 0;
    if (!ps2_write_cmd(PS2_CMD_READ_CONFIG) || !ps2_read_data(&config)) {
        return 0;
    }

    config &= (uint8_t)~(PS2_CFG_KBD_CLK_DIS | PS2_CFG_AUX_CLK_DIS);
    config |= (uint8_t)(PS2_CFG_IRQ1_EN | PS2_CFG_IRQ12_EN | PS2_CFG_TRANSLATE);

    if (!ps2_write_cmd(PS2_CMD_WRITE_CONFIG) || !ps2_write_data(config)) {
        return 0;
    }

    /* Probe and enable auxiliary/mouse port before enabling keyboard traffic. */
    if (ps2_write_cmd(PS2_CMD_ENABLE_AUX)) {
        g_mouse_ready = mouse_init(screen_w, screen_h);
        if (!g_mouse_ready) {
            (void)ps2_write_cmd(PS2_CMD_DISABLE_AUX);
        }
    }

    ps2_flush();

    if (!ps2_write_cmd(PS2_CMD_ENABLE_KBD)) {
        return 0;
    }
    kbd_init();

    return 1;
}
