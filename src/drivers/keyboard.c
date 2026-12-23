#include "arch/irq.h"
#include "drivers/ps2.h"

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

static uint8_t g_extended = 0;
static uint8_t g_shift_l  = 0;
static uint8_t g_shift_r  = 0;
static uint8_t g_ctrl_l   = 0;
static uint8_t g_ctrl_r   = 0;
static uint8_t g_alt_l    = 0;
static uint8_t g_alt_r    = 0;

static uint8_t ps2_non_lock_mods(void) {
    uint8_t mods = 0;
    if (g_shift_l || g_shift_r) mods |= KEY_MOD_SHIFT;
    if (g_ctrl_l  || g_ctrl_r)  mods |= KEY_MOD_CTRL;
    if (g_alt_l   || g_alt_r)   mods |= KEY_MOD_ALT;
    return mods;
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

static uint8_t map_fn_key(uint8_t code) {
    switch (code) {
    case 0x3BU: return KEY_F1;
    case 0x3CU: return KEY_F2;
    case 0x3DU: return KEY_F3;
    case 0x3EU: return KEY_F4;
    case 0x3FU: return KEY_F5;
    case 0x40U: return KEY_F6;
    case 0x41U: return KEY_F7;
    case 0x42U: return KEY_F8;
    case 0x43U: return KEY_F9;
    case 0x44U: return KEY_F10;
    case 0x57U: return KEY_F11;
    case 0x58U: return KEY_F12;
    default:    return 0;
    }
}

static void kbd_set_leds_callback(uint8_t led_mask) {
    /*
     * Runs outside IRQ context via input_poll().
     * Remap USB HID LED bit order (0=Num, 1=Caps, 2=Scroll) to PS/2 0xED
     * command bit order (0=Scroll, 1=Num, 2=Caps).
     */
    uint8_t ps2_val = 0U;
    if (led_mask & INPUT_LED_SCROLL) ps2_val |= (1U << 0);
    if (led_mask & INPUT_LED_NUM)    ps2_val |= (1U << 1);
    if (led_mask & INPUT_LED_CAPS)   ps2_val |= (1U << 2);

    /* Mask both keyboard and mouse IRQs and never steal AUX bytes. */
    pic_set_mask(1);
    pic_set_mask(12);

    if ((io_inb(PS2_STATUS) & (PS2_SR_OBF | PS2_SR_AUX)) == 0U) {
        if (ps2_write_kbd(0xEDU)) {
            uint8_t resp = 0;
            if (ps2_read_kbd_data(&resp) && resp == 0xFAU) {
                if (ps2_write_kbd(ps2_val)) {
                    (void)ps2_read_kbd_data(&resp);
                }
            }
        }
    }

    pic_clear_mask(1);
    if (ps2_mouse_ready()) {
        pic_clear_mask(12);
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
    if (sc == 0xE1U || sc == 0xFAU || sc == 0xFEU) {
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
            input_set_ps2_modifiers(ps2_non_lock_mods());
            return;
        }
        if (code == 0x38U) {
            g_alt_r = pressed;
            input_set_ps2_modifiers(ps2_non_lock_mods());
            return;
        }
    } else {
        switch (code) {
        case 0x2AU:
            g_shift_l = pressed;
            input_set_ps2_modifiers(ps2_non_lock_mods());
            return;
        case 0x36U:
            g_shift_r = pressed;
            input_set_ps2_modifiers(ps2_non_lock_mods());
            return;
        case 0x1DU:
            g_ctrl_l = pressed;
            input_set_ps2_modifiers(ps2_non_lock_mods());
            return;
        case 0x38U:
            g_alt_l = pressed;
            input_set_ps2_modifiers(ps2_non_lock_mods());
            return;
        case 0x3AU:
            if (pressed) {
                (void)input_toggle_lock(KEY_MOD_CAPS);
                key_event_t lv = {KEY_CAPSLOCK, 0, kbd_get_modifiers(), 1U};
                input_push_key(lv);
            }
            return;
        case 0x45U:
            if (pressed) {
                (void)input_toggle_lock(KEY_MOD_NUM);
                key_event_t lv = {KEY_NUMLOCK, 0, kbd_get_modifiers(), 1U};
                input_push_key(lv);
            }
            return;
        case 0x46U:
            if (pressed) {
                (void)input_toggle_lock(KEY_MOD_SCROLL);
                key_event_t lv = {KEY_SCROLLLOCK, 0, kbd_get_modifiers(), 1U};
                input_push_key(lv);
            }
            return;
        default:
            break;
        }
    }

    input_set_ps2_modifiers(ps2_non_lock_mods());
    const uint8_t mods = kbd_get_modifiers();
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
        uint8_t fn = map_fn_key(code);
        if (fn != 0U) {
            ev.key = fn;
            ev.ascii = 0;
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
    }

    input_push_key(ev);
}

void kbd_init(void) {
    g_extended = 0;
    g_shift_l = 0;
    g_shift_r = 0;
    g_ctrl_l = 0;
    g_ctrl_r = 0;
    g_alt_l = 0;
    g_alt_r = 0;

    input_register_led_listener(kbd_set_leds_callback);
    irq_register_handler(1, kbd_irq_handler);
    pic_clear_mask(1);
}
