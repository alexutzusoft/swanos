#include "arch/irq.h"
#include "drivers/ps2.h"

#define MOUSE_CMD_DEFAULTS 0xF6U
#define MOUSE_CMD_ENABLE   0xF4U
#define MOUSE_ACK          0xFAU
#define MOUSE_RESEND       0xFEU

#define MOUSE_QUEUE_MASK   (PS2_QUEUE_SIZE - 1U)

static mouse_event_t     g_queue[PS2_QUEUE_SIZE];
static volatile uint32_t g_head = 0;
static volatile uint32_t g_tail = 0;

static mouse_state_t     g_state = {0, 0, 0};
static volatile uint32_t g_seq   = 0;

static int32_t g_max_x     = 0;
static int32_t g_max_y     = 0;
static uint8_t g_cycle     = 0;
static uint8_t g_packet[3] = {0, 0, 0};

static int mouse_send_cmd(uint8_t cmd) {
    if (!ps2_write_mouse(cmd)) {
        return 0;
    }
    for (uint32_t i = 0; i < 4U; ++i) {
        uint8_t resp = 0;
        if (!ps2_read_data(&resp)) {
            return 0;
        }
        if (resp == MOUSE_ACK) {
            return 1;
        }
        if (resp == MOUSE_RESEND) {
            return 0;
        }
    }
    return 0;
}

static void mouse_push_event(mouse_event_t ev) {
    uint32_t head = g_head;
    uint32_t next = (head + 1U) & MOUSE_QUEUE_MASK;
    if (next == g_tail) {
        return;
    }
    g_queue[head] = ev;
    __asm__ volatile("" ::: "memory");
    g_head = next;
}

static void mouse_irq_handler(uint32_t irq) {
    (void)irq;

    uint8_t status = io_inb(PS2_STATUS);
    if ((status & (PS2_SR_OBF | PS2_SR_AUX)) != (PS2_SR_OBF | PS2_SR_AUX)) {
        return;
    }

    uint8_t byte = io_inb(PS2_DATA);
    if (g_cycle == 0U) {
        /* Bit 3 is always 1 in byte 0 of a standard PS/2 mouse packet. */
        if ((byte & 0x08U) == 0U) {
            return;
        }
        g_packet[0] = byte;
        g_cycle = 1U;
        return;
    }
    if (g_cycle == 1U) {
        g_packet[1] = byte;
        g_cycle = 2U;
        return;
    }

    g_packet[2] = byte;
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

    int32_t nx = g_state.x + dx;
    int32_t ny = g_state.y + dy;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > g_max_x) nx = g_max_x;
    if (ny > g_max_y) ny = g_max_y;

    const uint8_t buttons = (uint8_t)(b0 & 0x07U);

    g_seq++;
    __asm__ volatile("" ::: "memory");
    g_state.x = nx;
    g_state.y = ny;
    g_state.buttons = buttons;
    __asm__ volatile("" ::: "memory");
    g_seq++;

    mouse_event_t ev;
    ev.x = nx;
    ev.y = ny;
    ev.dx = dx;
    ev.dy = dy;
    ev.buttons = buttons;
    mouse_push_event(ev);
}

int mouse_init(uint32_t screen_w, uint32_t screen_h) {
    g_head = 0;
    g_tail = 0;
    g_cycle = 0;
    g_seq = 0;
    g_max_x = (screen_w > 0U) ? (int32_t)(screen_w - 1U) : 0;
    g_max_y = (screen_h > 0U) ? (int32_t)(screen_h - 1U) : 0;
    g_state.x = (int32_t)(screen_w / 2U);
    g_state.y = (int32_t)(screen_h / 2U);
    g_state.buttons = 0;

    if (!mouse_send_cmd(MOUSE_CMD_DEFAULTS)) {
        return 0;
    }
    if (!mouse_send_cmd(MOUSE_CMD_ENABLE)) {
        return 0;
    }

    irq_register_handler(12, mouse_irq_handler);
    /* pic_clear_mask(12) automatically unmasks cascade line IRQ 2. */
    pic_clear_mask(12);
    return 1;
}

void mouse_get_state(mouse_state_t *out) {
    if (!out) {
        return;
    }
    for (;;) {
        uint32_t s1 = g_seq;
        if ((s1 & 1U) != 0U) {
            continue;
        }
        __asm__ volatile("" ::: "memory");
        mouse_state_t snap = g_state;
        __asm__ volatile("" ::: "memory");
        uint32_t s2 = g_seq;
        if (s1 == s2) {
            *out = snap;
            return;
        }
    }
}

int mouse_poll_event(mouse_event_t *out) {
    if (!out) {
        return 0;
    }
    uint32_t tail = g_tail;
    if (tail == g_head) {
        return 0;
    }
    __asm__ volatile("" ::: "memory");
    *out = g_queue[tail];
    __asm__ volatile("" ::: "memory");
    g_tail = (tail + 1U) & MOUSE_QUEUE_MASK;
    return 1;
}
