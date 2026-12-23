#include "drivers/hid_core.h"
#include "drivers/input.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);

/* HID item flags */
#define HID_DATA_CONST (1U << 0)
#define HID_DATA_VAR   (1U << 1)
#define HID_DATA_REL   (1U << 2)

/* HID Usage Pages */
#define HID_UP_GENERIC_DESKTOP 0x01U
#define HID_UP_KEYBOARD        0x07U
#define HID_UP_LED             0x08U
#define HID_UP_BUTTON          0x09U
#define HID_UP_DIGITIZER       0x0DU

/* Generic Desktop / Digitizer Usages */
#define HID_UGD_POINTER    0x01U
#define HID_UGD_MOUSE      0x02U
#define HID_UGD_KEYBOARD   0x06U
#define HID_UGD_KEYPAD     0x07U
#define HID_UGD_X          0x30U
#define HID_UGD_Y          0x31U
#define HID_UGD_WHEEL      0x38U
#define HID_UDIG_TOUCH_PAD 0x05U
#define HID_UDIG_TIP_SW    0x42U
#define HID_UDIG_IN_MODE   0x52U

#define HID_MAX_STACK  8U
#define HID_MAX_USAGES 64U

typedef struct {
    uint16_t usage_page;
    int32_t  logical_min;
    int32_t  logical_max;
    uint32_t report_size;
    uint32_t report_count;
    uint8_t  report_id;
} hid_global_t;

/* HID Usage Page 0x07 -> ASCII (unshifted / shifted) */
static const char k_hid_normal[104] = {
    0,    0,    0,    0,    'a',  'b',  'c',  'd',
    'e',  'f',  'g',  'h',  'i',  'j',  'k',  'l',
    'm',  'n',  'o',  'p',  'q',  'r',  's',  't',
    'u',  'v',  'w',  'x',  'y',  'z',  '1',  '2',
    '3',  '4',  '5',  '6',  '7',  '8',  '9',  '0',
    '\n', 0x1B, '\b', '\t', ' ',  '-',  '=',  '[',
    ']',  '\\', '#',  ';',  '\'', '`',  ',',  '.',
    '/',  0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    '/',  '*',  '-',  '+',
    '\n', '1',  '2',  '3',  '4',  '5',  '6',  '7',
    '8',  '9',  '0',  '.',  '\\', 0,    0,    '=',
};

static const char k_hid_shift[104] = {
    0,    0,    0,    0,    'A',  'B',  'C',  'D',
    'E',  'F',  'G',  'H',  'I',  'J',  'K',  'L',
    'M',  'N',  'O',  'P',  'Q',  'R',  'S',  'T',
    'U',  'V',  'W',  'X',  'Y',  'Z',  '!',  '@',
    '#',  '$',  '%',  '^',  '&',  '*',  '(',  ')',
    '\n', 0x1B, '\b', '\t', ' ',  '_',  '+',  '{',
    '}',  '|',  '~',  ':',  '"',  '~',  '<',  '>',
    '?',  0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    0,    0,    0,    0,
    0,    0,    0,    0,    '/',  '*',  '-',  '+',
    '\n', '1',  '2',  '3',  '4',  '5',  '6',  '7',
    '8',  '9',  '0',  '.',  '|',  0,    0,    '=',
};

static uint8_t hid_usage_to_key(uint8_t usage) {
    switch (usage) {
    case 0x39U: return KEY_CAPSLOCK;
    case 0x3AU: return KEY_F1;
    case 0x3BU: return KEY_F2;
    case 0x3CU: return KEY_F3;
    case 0x3DU: return KEY_F4;
    case 0x3EU: return KEY_F5;
    case 0x3FU: return KEY_F6;
    case 0x40U: return KEY_F7;
    case 0x41U: return KEY_F8;
    case 0x42U: return KEY_F9;
    case 0x43U: return KEY_F10;
    case 0x44U: return KEY_F11;
    case 0x45U: return KEY_F12;
    case 0x47U: return KEY_SCROLLLOCK;
    case 0x49U: return KEY_INSERT;
    case 0x4AU: return KEY_HOME;
    case 0x4BU: return KEY_PGUP;
    case 0x4CU: return KEY_DELETE;
    case 0x4DU: return KEY_END;
    case 0x4EU: return KEY_PGDN;
    case 0x4FU: return KEY_RIGHT;
    case 0x50U: return KEY_LEFT;
    case 0x51U: return KEY_DOWN;
    case 0x52U: return KEY_UP;
    case 0x53U: return KEY_NUMLOCK;
    case 0x28U: return 0x1CU; /* Enter */
    case 0x29U: return 0x01U; /* Escape */
    case 0x2AU: return 0x0EU; /* Backspace */
    case 0x2BU: return 0x0FU; /* Tab */
    case 0x2CU: return 0x39U; /* Space */
    default:
        if (usage >= 0x04U && usage <= 0x67U) {
            return usage;
        }
        return 0U;
    }
}

static char hid_usage_to_ascii(uint8_t usage, uint8_t mods) {
    if (usage >= sizeof(k_hid_normal)) {
        return 0;
    }
    char base = k_hid_normal[usage];
    if (base >= 'a' && base <= 'z') {
        uint8_t upper = (uint8_t)(((mods & KEY_MOD_SHIFT) != 0U) ^
                                  ((mods & KEY_MOD_CAPS) != 0U));
        return upper ? k_hid_shift[usage] : base;
    }
    if ((mods & KEY_MOD_SHIFT) != 0U) {
        return k_hid_shift[usage];
    }
    return base;
}

static uint8_t hid_mod_byte_to_swanos(uint8_t mod_bits) {
    uint8_t out = 0U;
    if (mod_bits & ((1U << 1) | (1U << 5))) out |= KEY_MOD_SHIFT;
    if (mod_bits & ((1U << 0) | (1U << 4))) out |= KEY_MOD_CTRL;
    if (mod_bits & ((1U << 2) | (1U << 6))) out |= KEY_MOD_ALT;
    return out;
}

static uint32_t read_bits_u(const uint8_t *buf, uint16_t len, uint32_t bit_off, uint32_t bit_sz) {
    if (bit_sz == 0U || bit_sz > 32U) {
        return 0U;
    }
    uint32_t val = 0U;
    for (uint32_t i = 0; i < bit_sz; ++i) {
        uint32_t b = bit_off + i;
        uint32_t byte_i = b >> 3;
        if (byte_i >= len) {
            break;
        }
        if ((buf[byte_i] >> (b & 7U)) & 1U) {
            val |= (1U << i);
        }
    }
    return val;
}

static int32_t read_bits_s(const uint8_t *buf, uint16_t len, uint32_t bit_off, uint32_t bit_sz) {
    uint32_t u = read_bits_u(buf, len, bit_off, bit_sz);
    if (bit_sz > 0U && bit_sz < 32U) {
        uint32_t sign_bit = 1U << (bit_sz - 1U);
        if (u & sign_bit) {
            u |= ~(sign_bit - 1U);
        }
    }
    return (int32_t)u;
}

static uint32_t item_read_u(const uint8_t *data, uint8_t sz) {
    uint32_t v = 0U;
    for (uint8_t i = 0; i < sz; ++i) {
        v |= ((uint32_t)data[i] << (i * 8U));
    }
    return v;
}

static int32_t item_read_s(const uint8_t *data, uint8_t sz) {
    uint32_t u = item_read_u(data, sz);
    if (sz == 1U && (u & 0x80U))   return (int32_t)(u | 0xFFFFFF00U);
    if (sz == 2U && (u & 0x8000U)) return (int32_t)(u | 0xFFFF0000U);
    return (int32_t)u;
}

static void add_field(hid_desc_state_t *st, uint8_t kind, uint8_t is_out, uint8_t rid,
                      uint8_t flags, uint16_t bit_off, uint16_t bit_sz, uint16_t count,
                      uint16_t usage_base, int32_t lmin, int32_t lmax) {
    if (st->field_count >= HID_MAX_FIELDS) {
        return;
    }
    hid_field_t *f = &st->fields[st->field_count++];
    f->kind = kind;
    f->is_output = is_out;
    f->report_id = rid;
    f->flags = flags;
    f->bit_offset = bit_off;
    f->bit_size = bit_sz;
    f->count = count;
    f->usage_base = usage_base;
    f->logical_min = lmin;
    f->logical_max = lmax;
}

int hid_core_parse_report_desc(hid_desc_state_t *st, const uint8_t *desc, uint16_t len) {
    if (!st || !desc || len == 0U) {
        return 0;
    }

    hid_global_t g;
    memset(&g, 0, sizeof(g));
    hid_global_t stack[HID_MAX_STACK];
    uint32_t sp = 0;

    uint32_t usages[HID_MAX_USAGES];
    uint32_t usage_count = 0;
    uint32_t usage_min = 0;
    uint32_t usage_max = 0;
    int      has_umin = 0;
    int      has_umax = 0;

    uint8_t  rid_list[16];
    uint16_t rid_in_bits[16];
    uint16_t rid_out_bits[16];
    uint32_t rid_count = 0;

    int seen_kbd = 0;
    int seen_mouse = 0;
    int seen_abs_xy = 0;
    int seen_x = 0;
    int seen_y = 0;

    uint16_t off = 0U;
    while (off < len) {
        uint8_t prefix = desc[off++];
        if (prefix == 0xFEU) {
            if (off + 2U > len) break;
            uint8_t dsz = desc[off];
            off = (uint16_t)(off + 2U + dsz);
            continue;
        }

        uint8_t bSize = (uint8_t)(prefix & 0x03U);
        uint8_t sz    = (bSize == 3U) ? 4U : bSize;
        uint8_t bType = (uint8_t)((prefix >> 2) & 0x03U);
        uint8_t bTag  = (uint8_t)((prefix >> 4) & 0x0FU);
        if (off + sz > len) break;

        const uint8_t *d = desc + off;
        off = (uint16_t)(off + sz);

        if (bType == 1U) {
            switch (bTag) {
            case 0x0U: g.usage_page = (uint16_t)item_read_u(d, sz); break;
            case 0x1U: g.logical_min = item_read_s(d, sz); break;
            case 0x2U: g.logical_max = item_read_s(d, sz); break;
            case 0x7U: g.report_size = item_read_u(d, sz); break;
            case 0x8U:
                g.report_id = (uint8_t)item_read_u(d, sz);
                if (g.report_id != 0U) st->has_report_id = 1U;
                break;
            case 0x9U: g.report_count = item_read_u(d, sz); break;
            case 0xAU:
                if (sp < HID_MAX_STACK) stack[sp++] = g;
                break;
            case 0xBU:
                if (sp > 0U) g = stack[--sp];
                break;
            default: break;
            }
        } else if (bType == 2U) {
            switch (bTag) {
            case 0x0U:
                if (usage_count < HID_MAX_USAGES) {
                    usages[usage_count++] = item_read_u(d, sz);
                }
                break;
            case 0x1U: usage_min = item_read_u(d, sz); has_umin = 1; break;
            case 0x2U: usage_max = item_read_u(d, sz); has_umax = 1; break;
            default: break;
            }
        } else if (bType == 0U) {
            if (bTag == 0xAU) {
                if (g.usage_page == HID_UP_GENERIC_DESKTOP) {
                    for (uint32_t i = 0; i < usage_count; ++i) {
                        uint16_t u = (uint16_t)(usages[i] & 0xFFFFU);
                        if (u == HID_UGD_KEYBOARD || u == HID_UGD_KEYPAD) seen_kbd = 1;
                        if (u == HID_UGD_MOUSE || u == HID_UGD_POINTER) seen_mouse = 1;
                    }
                } else if (g.usage_page == HID_UP_DIGITIZER) {
                    for (uint32_t i = 0; i < usage_count; ++i) {
                        uint16_t u = (uint16_t)(usages[i] & 0xFFFFU);
                        if (u == HID_UDIG_TOUCH_PAD) seen_mouse = 1;
                    }
                }
            } else if (bTag == 0xBU) {
                /* Feature item: record Precision Touchpad Input Mode report ID */
                if (g.usage_page == HID_UP_DIGITIZER) {
                    for (uint32_t i = 0; i < usage_count; ++i) {
                        if ((usages[i] & 0xFFFFU) == HID_UDIG_IN_MODE) {
                            st->has_input_mode = 1U;
                            st->input_mode_rid = g.report_id;
                            break;
                        }
                    }
                }
            } else if (bTag == 0x8U || bTag == 0x9U) {
                uint8_t is_out = (bTag == 0x9U) ? 1U : 0U;
                uint8_t flags = (uint8_t)item_read_u(d, sz);
                uint32_t bits_total = g.report_size * g.report_count;

                uint32_t rslot = 0U;
                int found = 0;
                for (uint32_t i = 0; i < rid_count; ++i) {
                    if (rid_list[i] == g.report_id) {
                        rslot = i;
                        found = 1;
                        break;
                    }
                }
                if (!found && rid_count < 16U) {
                    rslot = rid_count++;
                    rid_list[rslot] = g.report_id;
                    rid_in_bits[rslot] = 0U;
                    rid_out_bits[rslot] = 0U;
                }
                uint16_t bit_off = is_out ? rid_out_bits[rslot] : rid_in_bits[rslot];

                if ((flags & HID_DATA_CONST) == 0U && g.report_size > 0U && g.report_count > 0U) {
                    if (!is_out) {
                        if (g.usage_page == HID_UP_KEYBOARD) {
                            seen_kbd = 1;
                            if ((flags & HID_DATA_VAR) == 0U) {
                                add_field(st, HID_FK_KBD_ARRAY, 0U, g.report_id, flags,
                                          bit_off, (uint16_t)g.report_size,
                                          (uint16_t)g.report_count, 0U,
                                          g.logical_min, g.logical_max);
                            } else if (has_umin && has_umax &&
                                       usage_min >= 0xE0U && usage_max <= 0xE7U) {
                                add_field(st, HID_FK_KBD_MOD, 0U, g.report_id, flags,
                                          bit_off, (uint16_t)g.report_size,
                                          (uint16_t)g.report_count, (uint16_t)usage_min,
                                          g.logical_min, g.logical_max);
                            } else if (has_umin && has_umax && g.report_size == 1U) {
                                add_field(st, HID_FK_KBD_BIT, 0U, g.report_id, flags,
                                          bit_off, 1U, (uint16_t)g.report_count,
                                          (uint16_t)usage_min, g.logical_min, g.logical_max);
                            }
                        } else if (g.usage_page == HID_UP_BUTTON) {
                            uint16_t base = has_umin ? (uint16_t)usage_min
                                : ((usage_count > 0U) ? (uint16_t)(usages[0] & 0xFFFFU) : 1U);
                            add_field(st, HID_FK_BTN, 0U, g.report_id, flags,
                                      bit_off, (uint16_t)g.report_size,
                                      (uint16_t)g.report_count, base,
                                      g.logical_min, g.logical_max);
                        } else if (g.usage_page == HID_UP_DIGITIZER &&
                                   (flags & HID_DATA_VAR) != 0U) {
                            for (uint32_t i = 0; i < g.report_count; ++i) {
                                uint32_t u = (i < usage_count)
                                    ? usages[i]
                                    : (has_umin ? (usage_min + i) : 0U);
                                if ((u & 0xFFFFU) == HID_UDIG_TIP_SW) {
                                    add_field(st, HID_FK_BTN, 0U, g.report_id, flags,
                                              (uint16_t)(bit_off + i * g.report_size),
                                              (uint16_t)g.report_size, 1U, 1U,
                                              g.logical_min, g.logical_max);
                                }
                            }
                        } else if (g.usage_page == HID_UP_GENERIC_DESKTOP &&
                                   (flags & HID_DATA_VAR) != 0U) {
                            for (uint32_t i = 0; i < g.report_count; ++i) {
                                uint32_t u = (i < usage_count)
                                    ? usages[i]
                                    : (has_umin ? (usage_min + i) : 0U);
                                uint16_t f_off = (uint16_t)(bit_off + i * g.report_size);
                                u &= 0xFFFFU;
                                if (u == HID_UGD_X) {
                                    seen_x = 1;
                                    if ((flags & HID_DATA_REL) == 0U) seen_abs_xy = 1;
                                    add_field(st, HID_FK_X, 0U, g.report_id, flags,
                                              f_off, (uint16_t)g.report_size, 1U,
                                              (uint16_t)u, g.logical_min, g.logical_max);
                                } else if (u == HID_UGD_Y) {
                                    seen_y = 1;
                                    if ((flags & HID_DATA_REL) == 0U) seen_abs_xy = 1;
                                    add_field(st, HID_FK_Y, 0U, g.report_id, flags,
                                              f_off, (uint16_t)g.report_size, 1U,
                                              (uint16_t)u, g.logical_min, g.logical_max);
                                } else if (u == HID_UGD_WHEEL) {
                                    add_field(st, HID_FK_WHEEL, 0U, g.report_id, flags,
                                              f_off, (uint16_t)g.report_size, 1U,
                                              (uint16_t)u, g.logical_min, g.logical_max);
                                }
                            }
                        }
                    } else if (g.usage_page == HID_UP_LED) {
                        uint16_t base = has_umin ? (uint16_t)usage_min
                            : ((usage_count > 0U) ? (uint16_t)(usages[0] & 0xFFFFU) : 1U);
                        st->led_has_output = 1U;
                        st->led_report_id = g.report_id;
                        add_field(st, HID_FK_LED, 1U, g.report_id, flags,
                                  bit_off, (uint16_t)g.report_size,
                                  (uint16_t)g.report_count, base,
                                  g.logical_min, g.logical_max);
                    }
                }

                if (found || rid_count > 0U) {
                    if (is_out) {
                        rid_out_bits[rslot] = (uint16_t)(rid_out_bits[rslot] + bits_total);
                    } else {
                        rid_in_bits[rslot] = (uint16_t)(rid_in_bits[rslot] + bits_total);
                    }
                }
            }

            usage_count = 0U;
            has_umin = 0;
            has_umax = 0;
        }
    }

    if (seen_kbd && st->field_count > 0U) {
        st->role = HID_ROLE_KBD;
        return 1;
    }
    if (seen_x && seen_y) {
        st->role = seen_abs_xy ? HID_ROLE_TABLET : HID_ROLE_MOUSE;
        return 1;
    }
    if (seen_mouse && st->field_count > 0U) {
        st->role = HID_ROLE_MOUSE;
        return 1;
    }
    return 0;
}

static void emit_kbd_diff(hid_desc_state_t *st, uint8_t cur_mods,
                          const uint8_t *cur_keys, uint8_t cur_count) {
    st->prev_mods = cur_mods;
    input_set_usb_modifiers(hid_mod_byte_to_swanos(cur_mods));
    uint8_t mods = kbd_get_modifiers();

    for (uint8_t i = 0; i < st->prev_key_count; ++i) {
        uint8_t u = st->prev_keys[i];
        int still_down = 0;
        for (uint8_t j = 0; j < cur_count; ++j) {
            if (cur_keys[j] == u) {
                still_down = 1;
                break;
            }
        }
        if (!still_down) {
            uint8_t key = hid_usage_to_key(u);
            if (key != 0U && key != KEY_CAPSLOCK && key != KEY_NUMLOCK && key != KEY_SCROLLLOCK) {
                key_event_t ev = {key, hid_usage_to_ascii(u, mods), mods, 0U};
                input_push_key(ev);
            }
        }
    }

    for (uint8_t i = 0; i < cur_count; ++i) {
        uint8_t u = cur_keys[i];
        int was_down = 0;
        for (uint8_t j = 0; j < st->prev_key_count; ++j) {
            if (st->prev_keys[j] == u) {
                was_down = 1;
                break;
            }
        }
        if (!was_down) {
            if (u == 0x39U) {
                (void)input_toggle_lock(KEY_MOD_CAPS);
                key_event_t ev = {KEY_CAPSLOCK, 0, kbd_get_modifiers(), 1U};
                input_push_key(ev);
            } else if (u == 0x53U) {
                (void)input_toggle_lock(KEY_MOD_NUM);
                key_event_t ev = {KEY_NUMLOCK, 0, kbd_get_modifiers(), 1U};
                input_push_key(ev);
            } else if (u == 0x47U) {
                (void)input_toggle_lock(KEY_MOD_SCROLL);
                key_event_t ev = {KEY_SCROLLLOCK, 0, kbd_get_modifiers(), 1U};
                input_push_key(ev);
            } else {
                uint8_t key = hid_usage_to_key(u);
                if (key != 0U) {
                    key_event_t ev = {key, hid_usage_to_ascii(u, mods), mods, 1U};
                    input_push_key(ev);
                }
            }
        }
    }

    for (uint8_t i = 0; i < cur_count; ++i) {
        st->prev_keys[i] = cur_keys[i];
    }
    st->prev_key_count = cur_count;
}

void hid_core_process_boot_kbd(hid_desc_state_t *st, const uint8_t *buf, uint16_t len) {
    if (!st || !buf || len < 8U) {
        return;
    }
    uint8_t cur_mods = buf[0];
    uint8_t cur_keys[HID_MAX_KEYS];
    uint8_t cur_count = 0U;
    for (uint32_t i = 2U; i < 8U; ++i) {
        uint8_t code = buf[i];
        if (code >= 0x04U && code != 0x01U && cur_count < HID_MAX_KEYS) {
            cur_keys[cur_count++] = code;
        }
    }
    emit_kbd_diff(st, cur_mods, cur_keys, cur_count);
}

void hid_core_process_boot_mouse(const uint8_t *buf, uint16_t len) {
    if (!buf || len < 3U) {
        return;
    }
    uint8_t buttons = (uint8_t)(buf[0] & 0x07U);
    int32_t dx = (int32_t)(int8_t)buf[1];
    int32_t dy = (int32_t)(int8_t)buf[2];
    int32_t wheel = (len >= 4U) ? (int32_t)(int8_t)buf[3] : 0;
    input_push_mouse_rel(dx, dy, wheel, buttons);
}

void hid_core_process_report(hid_desc_state_t *st, const uint8_t *buf, uint16_t len,
                             uint32_t screen_w, uint32_t screen_h) {
    if (!st || !buf || len == 0U) {
        return;
    }

    const uint8_t *payload = buf;
    uint16_t plen = len;
    uint8_t rid = 0U;
    if (st->has_report_id) {
        rid = payload[0];
        payload++;
        plen--;
    }

    if (st->role == HID_ROLE_KBD) {
        uint8_t cur_mods = 0U;
        uint8_t cur_keys[HID_MAX_KEYS];
        uint8_t cur_count = 0U;
        int matched = 0;

        for (uint32_t fi = 0; fi < st->field_count; ++fi) {
            const hid_field_t *f = &st->fields[fi];
            if (f->is_output || (st->has_report_id && f->report_id != rid)) {
                continue;
            }
            if (f->kind == HID_FK_KBD_MOD) {
                uint32_t bits = read_bits_u(payload, plen, f->bit_offset, f->count);
                uint32_t shift = (f->usage_base >= 0xE0U) ? (f->usage_base - 0xE0U) : 0U;
                cur_mods |= (uint8_t)((bits << shift) & 0xFFU);
                matched = 1;
            } else if (f->kind == HID_FK_KBD_ARRAY) {
                for (uint32_t i = 0; i < f->count; ++i) {
                    uint32_t u = read_bits_u(payload, plen,
                                             f->bit_offset + i * f->bit_size,
                                             f->bit_size);
                    if (u >= 0x04U && u <= 0xFFU && cur_count < HID_MAX_KEYS) {
                        cur_keys[cur_count++] = (uint8_t)u;
                    }
                }
                matched = 1;
            } else if (f->kind == HID_FK_KBD_BIT) {
                for (uint32_t i = 0; i < f->count; ++i) {
                    if (read_bits_u(payload, plen, f->bit_offset + i, 1U)) {
                        uint32_t u = f->usage_base + i;
                        if (u >= 0xE0U && u <= 0xE7U) {
                            cur_mods |= (uint8_t)(1U << (u - 0xE0U));
                        } else if (u >= 0x04U && u <= 0xFFU && cur_count < HID_MAX_KEYS) {
                            cur_keys[cur_count++] = (uint8_t)u;
                        }
                    }
                }
                matched = 1;
            }
        }

        if (matched) {
            emit_kbd_diff(st, cur_mods, cur_keys, cur_count);
        }
        return;
    }

    if (st->role != HID_ROLE_MOUSE && st->role != HID_ROLE_TABLET) {
        return;
    }

    uint8_t buttons = 0U;
    int32_t x = 0, y = 0, wheel = 0;
    int32_t x_min = 0, x_max = 32767;
    int32_t y_min = 0, y_max = 32767;
    int got_any = 0, got_x = 0, got_y = 0, got_wheel = 0;

    for (uint32_t fi = 0; fi < st->field_count; ++fi) {
        const hid_field_t *f = &st->fields[fi];
        if (f->is_output || (st->has_report_id && f->report_id != rid)) {
            continue;
        }
        if (f->kind == HID_FK_BTN) {
            uint32_t n = (f->count < 3U) ? f->count : 3U;
            for (uint32_t i = 0; i < n; ++i) {
                uint32_t btn_num = f->usage_base + i;
                if (btn_num >= 1U && btn_num <= 3U) {
                    if (read_bits_u(payload, plen, f->bit_offset + i * f->bit_size, f->bit_size)) {
                        buttons |= (uint8_t)(1U << (btn_num - 1U));
                    }
                }
            }
            got_any = 1;
        } else if (f->kind == HID_FK_X && !got_x) {
            x = (f->logical_min < 0)
                ? read_bits_s(payload, plen, f->bit_offset, f->bit_size)
                : (int32_t)read_bits_u(payload, plen, f->bit_offset, f->bit_size);
            x_min = f->logical_min;
            x_max = f->logical_max;
            got_x = 1;
            got_any = 1;
        } else if (f->kind == HID_FK_Y && !got_y) {
            y = (f->logical_min < 0)
                ? read_bits_s(payload, plen, f->bit_offset, f->bit_size)
                : (int32_t)read_bits_u(payload, plen, f->bit_offset, f->bit_size);
            y_min = f->logical_min;
            y_max = f->logical_max;
            got_y = 1;
            got_any = 1;
        } else if (f->kind == HID_FK_WHEEL && !got_wheel) {
            wheel = read_bits_s(payload, plen, f->bit_offset, f->bit_size);
            got_wheel = 1;
            got_any = 1;
        }
    }

    if (!got_any) {
        return;
    }

    if (st->role == HID_ROLE_TABLET) {
        int32_t sx = 0, sy = 0;
        int64_t x_span = (int64_t)x_max - (int64_t)x_min;
        int64_t y_span = (int64_t)y_max - (int64_t)y_min;
        uint32_t sw = (screen_w > 0U) ? screen_w : 1280U;
        uint32_t sh = (screen_h > 0U) ? screen_h : 800U;
        if (x_span > 0) {
            sx = (int32_t)((((int64_t)x - x_min) * (int64_t)(sw - 1U)) / x_span);
        }
        if (y_span > 0) {
            sy = (int32_t)((((int64_t)y - y_min) * (int64_t)(sh - 1U)) / y_span);
        }
        input_push_mouse_abs(sx, sy, wheel, buttons);
    } else {
        input_push_mouse_rel(x, y, wheel, buttons);
    }
}

uint16_t hid_core_pack_leds(const hid_desc_state_t *st, uint8_t led_mask,
                            uint8_t *out, uint16_t max_out, uint16_t *rid_out) {
    if (!out || max_out == 0U) {
        return 0U;
    }
    memset(out, 0, max_out);
    uint16_t rid = 0U;
    uint8_t *dst = out;
    uint16_t payload_max = max_out;
    uint16_t payload_bytes = 1U;

    if (st && st->led_has_output) {
        if (st->led_report_id != 0U && max_out >= 2U) {
            rid = st->led_report_id;
            out[0] = st->led_report_id;
            dst = out + 1;
            payload_max = (uint16_t)(max_out - 1U);
        }
        uint32_t max_bit = 0U;
        int packed = 0;
        for (uint32_t fi = 0; fi < st->field_count; ++fi) {
            const hid_field_t *f = &st->fields[fi];
            if (!f->is_output || f->kind != HID_FK_LED) continue;
            if (rid != 0U && f->report_id != rid) continue;
            for (uint32_t i = 0; i < f->count; ++i) {
                uint32_t usage = f->usage_base + i;
                int on = 0;
                if (usage == 1U && (led_mask & INPUT_LED_NUM))    on = 1;
                if (usage == 2U && (led_mask & INPUT_LED_CAPS))   on = 1;
                if (usage == 3U && (led_mask & INPUT_LED_SCROLL)) on = 1;
                uint32_t bit = f->bit_offset + i * f->bit_size;
                if (bit + 1U > max_bit) max_bit = bit + 1U;
                if (on && (bit >> 3) < payload_max) {
                    dst[bit >> 3] |= (uint8_t)(1U << (bit & 7U));
                }
                packed = 1;
            }
        }
        if (packed) {
            payload_bytes = (uint16_t)((max_bit + 7U) >> 3);
            if (payload_bytes == 0U) payload_bytes = 1U;
            if (payload_bytes > payload_max) payload_bytes = payload_max;
        } else {
            dst[0] = (uint8_t)(led_mask & 0x07U);
        }
    } else {
        dst[0] = (uint8_t)(led_mask & 0x07U);
    }

    if (rid_out) *rid_out = rid;
    return (uint16_t)(payload_bytes + (rid != 0U ? 1U : 0U));
}
