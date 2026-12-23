#include "arch/irq.h"
#include "drivers/ps2.h"

#define MOUSE_CMD_SAMPLE_RATE 0xF3U
#define MOUSE_CMD_GET_ID      0xF2U
#define MOUSE_CMD_DEFAULTS    0xF6U
#define MOUSE_CMD_ENABLE      0xF4U
#define MOUSE_CMD_RESET       0xFFU
#define MOUSE_ACK             0xFAU
#define MOUSE_RESEND          0xFEU
#define MOUSE_BAT_OK          0xAAU

static uint8_t g_cycle       = 0;
static uint8_t g_packet_size = 3;
static uint8_t g_packet[4]   = {0, 0, 0, 0};

static int mouse_send_cmd(uint8_t cmd) {
    for (uint32_t attempt = 0; attempt < 3U; ++attempt) {
        if (!ps2_write_mouse(cmd)) {
            return 0;
        }
        for (uint32_t i = 0; i < 8U; ++i) {
            uint8_t resp = 0;
            if (!ps2_read_aux_data(&resp)) {
                break;
            }
            if (resp == MOUSE_ACK) {
                return 1;
            }
            if (resp == MOUSE_RESEND) {
                break;
            }
        }
    }
    return 0;
}

static int mouse_set_sample_rate(uint8_t rate) {
    if (!mouse_send_cmd(MOUSE_CMD_SAMPLE_RATE)) {
        return 0;
    }
    return mouse_send_cmd(rate);
}

static int mouse_get_id(uint8_t *id_out) {
    if (!mouse_send_cmd(MOUSE_CMD_GET_ID)) {
        return 0;
    }
    return ps2_read_aux_data(id_out);
}

static void mouse_try_reset(void) {
    if (!ps2_write_mouse(MOUSE_CMD_RESET)) {
        return;
    }
    /* Real PS/2 touchpads can take longer for BAT (0xAA) + ID (0x00). */
    int saw_bat = 0;
    for (uint32_t i = 0; i < 16U; ++i) {
        uint8_t b = 0;
        if (!ps2_read_aux_data(&b)) {
            break;
        }
        if (b == MOUSE_BAT_OK) {
            saw_bat = 1;
            continue;
        }
        if (saw_bat) {
            /* Trailing device ID after BAT pass. */
            break;
        }
        if (b == MOUSE_RESEND) {
            break;
        }
    }
}

uint8_t ps2_mouse_packet_size(void) {
    return g_packet_size;
}

static void mouse_irq_handler(uint32_t irq) {
    (void)irq;

    uint8_t status = io_inb(PS2_STATUS);
    if ((status & (PS2_SR_OBF | PS2_SR_AUX)) != (PS2_SR_OBF | PS2_SR_AUX)) {
        return;
    }

    uint8_t byte = io_inb(PS2_DATA);
    if (g_cycle == 0U) {
        /* Bit 3 is always 1 in byte 0 of a standard/IntelliMouse PS/2 packet. */
        if ((byte & 0x08U) == 0U) {
            return;
        }
        g_packet[0] = byte;
        g_cycle = 1U;
        return;
    }

    g_packet[g_cycle++] = byte;
    if (g_cycle < g_packet_size) {
        return;
    }
    g_cycle = 0U;

    const uint8_t b0 = g_packet[0];
    /* Discard packet on X or Y overflow. */
    if ((b0 & 0xC0U) != 0U) {
        return;
    }

    int32_t dx = (int32_t)g_packet[1];
    int32_t dy = (int32_t)g_packet[2];
    if ((b0 & 0x10U) != 0U) {
        dx -= 256;
    }
    if ((b0 & 0x20U) != 0U) {
        dy -= 256;
    }

    /* Invert Y so positive screen Y moves downward. */
    dy = -dy;

    /* Optional 4th byte: IntelliMouse signed scroll wheel delta. */
    int32_t wheel = 0;
    if (g_packet_size == 4U) {
        int8_t z = (int8_t)g_packet[3];
        /* Mask to 4-bit signed nibble for ID 4 (5-button) compatibility. */
        z = (int8_t)((z & 0x08) ? (z | 0xF0) : (z & 0x0F));
        wheel = (int32_t)(-z);
    }

    const uint8_t buttons = (uint8_t)(b0 & 0x07U);
    input_push_mouse_rel(dx, dy, wheel, buttons);
}

int mouse_init(uint32_t screen_w, uint32_t screen_h) {
    (void)screen_w;
    (void)screen_h;
    g_cycle = 0;
    g_packet_size = 3;

    /* Reset touchpad/mouse cleanly out of any leftover UEFI vendor mode. */
    mouse_try_reset();

    if (!mouse_send_cmd(MOUSE_CMD_DEFAULTS)) {
        return 0;
    }

    /*
     * Probe IntelliMouse wheel mode (ID 3 or 4 -> 4-byte packets).
     * Many laptop PS/2 touchpads emit 4-byte packets once initialized.
     */
    if (mouse_set_sample_rate(200U) &&
        mouse_set_sample_rate(100U) &&
        mouse_set_sample_rate(80U)) {
        uint8_t id = 0;
        if (mouse_get_id(&id) && (id == 3U || id == 4U)) {
            g_packet_size = 4U;
        }
    }

    if (!mouse_send_cmd(MOUSE_CMD_ENABLE)) {
        return 0;
    }

    g_cycle = 0;
    irq_register_handler(12, mouse_irq_handler);
    /* pic_clear_mask(12) automatically unmasks cascade line IRQ 2. */
    pic_clear_mask(12);
    return 1;
}
