#include "arch/irq.h"
#include "drivers/ps2.h"

#define KBD_QUEUE_MASK (PS2_QUEUE_SIZE - 1U)

/* US QWERTY Scancode Set 1 tables (indices 0x00..0x58) */
static const char k_set1_normal[128] = {
    0,    0x1B, '1',  '2',  '3',  '4',  '5',  '6',  /* 0x00..0x07 */
    '7',  '8',  '9',  '0',  '-',  '=',  '\b', '\t', /* 0x08..0x0F */
    'q',  'w',  'e',  'r',  't',  'y',  'u',  'i',  /* 0x10..0x17 */
    'o',  'p',  '[',  ']',  '\n', 0,    'a',  's',  /* 0x18..0x1F */
    'd',  'f',  'g',  'h',  'j',  'k',  'l',  ';',  /* 0x20..0x27 */
    '\'', '`',  0,    '\\', 'z',  'x',  'c',  'v',  /* 0x28..0x2F */
    'b',  'n',  'm',  ',',  '.',  '/',  0,    '*',  /* 0x30..0x37 */
    0,    ' ',  0,    0,    0,    0,    0,    0,    /* 0x38..0x3F */
    0,    0,    0,    0,    0,    0,    0,    '7',  /* 0x40..0x47 */
    '8',  '9',  '-',  '4',  '5',  '6',  '+',  '1',  /* 0x48..0x4F */
    '2',  '3',  '0',  '.',  0,    0,    0,    0,    /* 0x50..0x57 */
};

static const char k_set1_shift[128] = {
    0,    0x1B, '!',  '@',  '#',  '$',  '%',  '^',  /* 0x00..0x07 */
    '&',  '*',  '(',  ')',  '_',  '+',  '\b', '\t', /* 0x08..0x0F */
    'Q',  'W',  'E',  'R',  'T',  'Y',  'U',  'I',  /* 0x10..0x17 */
    'O',  'P',  '{',  '}',  '\n', 0,    'A',  'S',  /* 0x18..0x1F */
    'D',  'F',  'G',  'H',  'J',  'K',  'L',  ':',  /* 0x20..0x27 */
    '"',  '~',  0,    '|',  'Z',  'X',  'C',  'V',  /* 0x28..0x2F */
    'B',  'N',  'M',  '<',  '>',  '?',  0,    '*',  /* 0x30..0x37 */
    0,    ' ',  0,    0,    0,    0,    0,    0,    /* 0x38..0x3F */
    0,    0,    0,    0,    0,    0,    0,    '7',  /* 0x40..0x47 */
    '8',  '9',  '-',  '4',  '5',  '6',  '+',  '1',  /* 0x48..0x4F */
    '2',  '3',  '0',  '.',  0,    0,    0,    0,    /* 0x50..0x57 */
};

static key_event_t       g_queue[PS2_QUEUE_SIZE];
static volatile uint32_t g_head = 0;
static volatile uint32_t g_tail = 0;

static uint8_t g_extended = 0;
static uint8_t g_shift_l  = 0;
static uint8_t g_shift_r  = 0;
static uint8_t g_ctrl_l   = 0;
static uint8_t g_ctrl_r   = 0;
static uint8_t g_alt_l    = 0;
static uint8_t g_alt_r    = 0;
static uint8_t g_caps     = 0;

static uint8_t current_modifiers(void) {
    uint8_t mods = 0;
    if (g_shift_l || g_shift_r) mods |= KEY_MOD_SHIFT;
    if (g_ctrl_l  || g_ctrl_r)  mods |= KEY_MOD_CTRL;
    if (g_alt_l   || g_alt_r)   mods |= KEY_MOD_ALT;
    if (g_caps)                 mods |= KEY_MOD_CAPS;
    return mods;
}

static void kbd_push_event(key_event_t ev) {
    uint32_t head = g_head;
    uint32_t next = (head + 1U) & KBD_QUEUE_MASK;
    if (next == g_tail) {
        return;
    }
    g_queue[head] = ev;
    __asm__ volatile("" ::: "memory");
    g_head = next;
}

static uint8_t map_extended_key(uint8_t code, char *ascii_out) {
    *ascii_out = 0;
    switch (code) {
    case 0x48U: return KEY_UP;
    case 0x50U: return KEY_DOWN;
    case 0x4BU: return KEY_LEFT;
    case 0x4DU: return KEY_RIGHT;
    case 0x47U: return KEY_HOME;
    case 0x4FU: return KEY_END;
    case 0x49U: return KEY_PGUP;
    case 0x51U: return KEY_PGDN;
    case 0x53U: return KEY_DELETE;
    case 0x52U: return KEY_INSERT;
    case 0x1CU: *ascii_out = '\n'; return code;
    case 0x35U: *ascii_out = '/';  return code;
    default:    return 0;
    }
}

static void kbd_irq_handler(uint32_t irq) {
    (void)irq;

    uint8_t status = io_inb(PS2_STATUS);
    if ((status & PS2_SR_OBF) == 0U || (status & PS2_SR_AUX) != 0U) {
        return;
    }

    uint8_t sc = io_inb(PS2_DATA);
    if (sc == 0xE0U) {
        g_extended = 1U;
        return;
    }
    if (sc == 0xE1U) {
        return;
    }

    const uint8_t ext      = g_extended;
    const uint8_t released = (uint8_t)((sc & 0x80U) != 0U);
    const uint8_t pressed  = (uint8_t)!released;
    const uint8_t code     = (uint8_t)(sc & 0x7FU);
    g_extended = 0U;

    /* Update modifier state */
    if (ext) {
        if (code == 0x1DU) {
            g_ctrl_r = pressed;
        } else if (code == 0x38U) {
            g_alt_r = pressed;
        }
    } else {
        switch (code) {
        case 0x2AU: g_shift_l = pressed; break;
        case 0x36U: g_shift_r = pressed; break;
        case 0x1DU: g_ctrl_l  = pressed; break;
        case 0x38U: g_alt_l   = pressed; break;
        case 0x3AU:
            if (pressed) {
                g_caps = (uint8_t)!g_caps;
            }
            break;
        default:
            break;
        }
    }

    const uint8_t mods = current_modifiers();
    key_event_t ev;
    ev.key = code;
    ev.ascii = 0;
    ev.modifiers = mods;
    ev.pressed = pressed;

    if (ext) {
        uint8_t mapped = map_extended_key(code, &ev.ascii);
        if (mapped == 0U) {
            return;
        }
        ev.key = mapped;
    } else {
        char base = k_set1_normal[code];
        if (base >= 'a' && base <= 'z') {
            uint8_t upper = (uint8_t)(((mods & KEY_MOD_SHIFT) != 0U) ^
                                      ((mods & KEY_MOD_CAPS) != 0U));
            ev.ascii = upper ? k_set1_shift[code] : base;
        } else if ((mods & KEY_MOD_SHIFT) != 0U) {
            ev.ascii = k_set1_shift[code];
        } else {
            ev.ascii = base;
        }
    }

    kbd_push_event(ev);
}

void kbd_init(void) {
    g_head = 0;
    g_tail = 0;
    g_extended = 0;
    g_shift_l = 0;
    g_shift_r = 0;
    g_ctrl_l = 0;
    g_ctrl_r = 0;
    g_alt_l = 0;
    g_alt_r = 0;
    g_caps = 0;

    irq_register_handler(1, kbd_irq_handler);
    pic_clear_mask(1);
}

int kbd_poll_event(key_event_t *out) {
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
    g_tail = (tail + 1U) & KBD_QUEUE_MASK;
    return 1;
}

int kbd_poll_char(char *out) {
    if (!out) {
        return 0;
    }
    key_event_t ev;
    while (kbd_poll_event(&ev)) {
        if (ev.pressed && ev.ascii != '\0') {
            *out = ev.ascii;
            return 1;
        }
    }
    return 0;
}

uint8_t kbd_get_modifiers(void) {
    return current_modifiers();
}
