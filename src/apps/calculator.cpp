#include "apps/apps.h"
#include "gui/gfx.h"

namespace {

constexpr uint32_t kCalcBg      = 0x000F131BU;
constexpr uint32_t kCalcErrCol  = 0x00E07070U;
constexpr int      kWinW        = 256;
constexpr int      kWinH        = 318;
constexpr int      kMaxDigits   = 18;
constexpr int64_t  kInt64Min    = (-9223372036854775807LL - 1LL);
constexpr int64_t  kInt64Max    = 9223372036854775807LL;

enum BtnId : int {
    BTN_C = 0, BTN_CE, BTN_BS, BTN_DIV,
    BTN_7,     BTN_8,  BTN_9,  BTN_MUL,
    BTN_4,     BTN_5,  BTN_6,  BTN_SUB,
    BTN_1,     BTN_2,  BTN_3,  BTN_ADD,
    BTN_NEG,   BTN_0,  BTN_MOD, BTN_EQ,
    BTN_COUNT
};

struct CalcState {
    int64_t acc;
    int64_t current;
    char    op;           // 0, '+', '-', '*', '/', '%'
    bool    has_acc;
    bool    new_entry;
    bool    error;
    bool    after_eq;
    char    hint[48];
    char    entry[24];
};

Window    *g_calc_win = nullptr;
CalcState  g_calc     = {};

void calc_sync_entry_from_current(void) {
    fmt_i64_dec(g_calc.entry, sizeof(g_calc.entry), g_calc.current);
}

void calc_clear_all(void) {
    g_calc.acc = 0;
    g_calc.current = 0;
    g_calc.op = 0;
    g_calc.has_acc = false;
    g_calc.new_entry = true;
    g_calc.error = false;
    g_calc.after_eq = false;
    g_calc.hint[0] = '\0';
    fmt_copy(g_calc.entry, sizeof(g_calc.entry), "0");
    gui_mark_dirty();
}

void calc_clear_entry(void) {
    if (g_calc.error) {
        calc_clear_all();
        return;
    }
    g_calc.current = 0;
    g_calc.new_entry = true;
    g_calc.after_eq = false;
    fmt_copy(g_calc.entry, sizeof(g_calc.entry), "0");
    gui_mark_dirty();
}

void calc_set_error(const char *msg) {
    g_calc.error = true;
    g_calc.acc = 0;
    g_calc.current = 0;
    g_calc.op = 0;
    g_calc.has_acc = false;
    g_calc.new_entry = true;
    g_calc.after_eq = false;
    fmt_copy(g_calc.entry, sizeof(g_calc.entry), msg);
    gui_mark_dirty();
}

int64_t parse_entry(const char *s) {
    if (!s || s[0] == '\0') {
        return 0;
    }
    bool neg = false;
    const char *p = s;
    if (*p == '-') {
        neg = true;
        ++p;
    }
    uint64_t mag = 0;
    while (*p >= '0' && *p <= '9') {
        mag = mag * 10ULL + static_cast<uint64_t>(*p - '0');
        ++p;
    }
    if (neg) {
        if (mag >= static_cast<uint64_t>(kInt64Max) + 1ULL) {
            return kInt64Min;
        }
        return -static_cast<int64_t>(mag);
    }
    if (mag > static_cast<uint64_t>(kInt64Max)) {
        return kInt64Max;
    }
    return static_cast<int64_t>(mag);
}

void calc_update_hint_op(void) {
    fmt_i64_dec(g_calc.hint, sizeof(g_calc.hint), g_calc.acc);
    fmt_append_char(g_calc.hint, sizeof(g_calc.hint), ' ');
    fmt_append_char(g_calc.hint, sizeof(g_calc.hint), g_calc.op);
}

bool calc_apply_op(int64_t a, int64_t b, char op, int64_t *out) {
    if (op == '+') {
        *out = static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
        return true;
    }
    if (op == '-') {
        *out = static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
        return true;
    }
    if (op == '*') {
        *out = static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
        return true;
    }
    if (op == '/') {
        if (b == 0) {
            calc_set_error("Err: /0");
            return false;
        }
        if (a == kInt64Min && b == -1) {
            calc_set_error("Err: ovf");
            return false;
        }
        *out = a / b;
        return true;
    }
    if (op == '%') {
        if (b == 0) {
            calc_set_error("Err: /0");
            return false;
        }
        if (a == kInt64Min && b == -1) {
            *out = 0;
            return true;
        }
        *out = a % b;
        return true;
    }
    *out = b;
    return true;
}

void calc_digit(char d) {
    if (g_calc.error) {
        calc_clear_all();
    }
    if (g_calc.new_entry || g_calc.after_eq) {
        g_calc.entry[0] = d;
        g_calc.entry[1] = '\0';
        g_calc.new_entry = false;
        if (g_calc.after_eq) {
            g_calc.hint[0] = '\0';
            g_calc.after_eq = false;
        }
        g_calc.current = static_cast<int64_t>(d - '0');
        gui_mark_dirty();
        return;
    }
    // Replace single leading zero.
    if (g_calc.entry[0] == '0' && g_calc.entry[1] == '\0') {
        g_calc.entry[0] = d;
        g_calc.current = static_cast<int64_t>(d - '0');
        gui_mark_dirty();
        return;
    }
    const int digit_count = static_cast<int>(fmt_len(g_calc.entry)) -
                            ((g_calc.entry[0] == '-') ? 1 : 0);
    if (digit_count >= kMaxDigits) {
        return;
    }
    fmt_append_char(g_calc.entry, sizeof(g_calc.entry), d);
    g_calc.current = parse_entry(g_calc.entry);
    gui_mark_dirty();
}

void calc_backspace(void) {
    if (g_calc.error) {
        calc_clear_all();
        return;
    }
    if (g_calc.new_entry) {
        return;
    }
    size_t len = fmt_len(g_calc.entry);
    if (len <= 1 || (len == 2 && g_calc.entry[0] == '-')) {
        fmt_copy(g_calc.entry, sizeof(g_calc.entry), "0");
        g_calc.current = 0;
        g_calc.new_entry = true;
    } else {
        g_calc.entry[len - 1] = '\0';
        g_calc.current = parse_entry(g_calc.entry);
    }
    gui_mark_dirty();
}

void calc_negate(void) {
    if (g_calc.error) {
        calc_clear_all();
        return;
    }
    if (g_calc.current == 0) {
        return;
    }
    if (g_calc.current == kInt64Min) {
        calc_set_error("Err: ovf");
        return;
    }
    g_calc.current = -g_calc.current;
    calc_sync_entry_from_current();
    g_calc.new_entry = false;
    g_calc.after_eq = false;
    gui_mark_dirty();
}

void calc_operator(char op) {
    if (g_calc.error) {
        return;
    }
    if (g_calc.has_acc && g_calc.op != 0 && !g_calc.new_entry) {
        int64_t result = 0;
        if (!calc_apply_op(g_calc.acc, g_calc.current, g_calc.op, &result)) {
            return;
        }
        g_calc.acc = result;
        g_calc.current = result;
        calc_sync_entry_from_current();
    } else {
        g_calc.acc = g_calc.current;
        g_calc.has_acc = true;
    }
    g_calc.op = op;
    g_calc.new_entry = true;
    g_calc.after_eq = false;
    calc_update_hint_op();
    gui_mark_dirty();
}

void calc_equals(void) {
    if (g_calc.error) {
        return;
    }
    if (!g_calc.has_acc || g_calc.op == 0) {
        g_calc.after_eq = true;
        g_calc.new_entry = true;
        gui_mark_dirty();
        return;
    }
    const int64_t lhs = g_calc.acc;
    const int64_t rhs = g_calc.current;
    const char op = g_calc.op;

    int64_t result = 0;
    if (!calc_apply_op(lhs, rhs, op, &result)) {
        return;
    }

    fmt_i64_dec(g_calc.hint, sizeof(g_calc.hint), lhs);
    fmt_append_char(g_calc.hint, sizeof(g_calc.hint), ' ');
    fmt_append_char(g_calc.hint, sizeof(g_calc.hint), op);
    fmt_append_char(g_calc.hint, sizeof(g_calc.hint), ' ');
    fmt_append_i64_dec(g_calc.hint, sizeof(g_calc.hint), rhs);
    fmt_append(g_calc.hint, sizeof(g_calc.hint), " =");

    g_calc.acc = result;
    g_calc.current = result;
    g_calc.op = 0;
    g_calc.has_acc = false;
    g_calc.new_entry = true;
    g_calc.after_eq = true;
    calc_sync_entry_from_current();
    gui_mark_dirty();
}

void on_calc_button(Window *, void *user_data) {
    const int id = static_cast<int>(reinterpret_cast<uintptr_t>(user_data));
    switch (id) {
    case BTN_C:   calc_clear_all();   break;
    case BTN_CE:  calc_clear_entry(); break;
    case BTN_BS:  calc_backspace();   break;
    case BTN_DIV: calc_operator('/'); break;
    case BTN_MUL: calc_operator('*'); break;
    case BTN_SUB: calc_operator('-'); break;
    case BTN_ADD: calc_operator('+'); break;
    case BTN_MOD: calc_operator('%'); break;
    case BTN_NEG: calc_negate();      break;
    case BTN_EQ:  calc_equals();      break;
    case BTN_0:   calc_digit('0');    break;
    case BTN_1:   calc_digit('1');    break;
    case BTN_2:   calc_digit('2');    break;
    case BTN_3:   calc_digit('3');    break;
    case BTN_4:   calc_digit('4');    break;
    case BTN_5:   calc_digit('5');    break;
    case BTN_6:   calc_digit('6');    break;
    case BTN_7:   calc_digit('7');    break;
    case BTN_8:   calc_digit('8');    break;
    case BTN_9:   calc_digit('9');    break;
    default: break;
    }
}

void on_calc_paint(Window *, int cx, int cy, int cw, int) {
    const int dx = cx + 12;
    const int dy = cy + 12;
    const int dw = cw - 24;
    const int dh = 54;

    gfx_fill_rect(dx, dy, dw, dh, kCalcBg);
    gfx_draw_rect(dx, dy, dw, dh, GUI_COLOR_BORDER_INACT);

    // Expression hint (right-aligned, muted).
    if (g_calc.hint[0] != '\0') {
        const int hw = gfx_text_width(g_calc.hint, 1);
        int hx = dx + dw - 8 - hw;
        if (hx < dx + 8) {
            hx = dx + 8;
        }
        gfx_draw_text_clipped(hx, dy + 8, dw - 16, g_calc.hint, GUI_COLOR_TEXT_MUTED, 1);
    }

    // Current readout (right-aligned, crisp scale=2 or auto-fit scale=1).
    const char *text = g_calc.entry;
    int scale = 2;
    int tw = gfx_text_width(text, scale);
    if (tw > dw - 16) {
        scale = 1;
        tw = gfx_text_width(text, scale);
    }
    int vx = dx + dw - 8 - tw;
    if (vx < dx + 8) {
        vx = dx + 8;
    }
    const int vy = (scale == 2) ? (dy + 27) : (dy + 31);
    const uint32_t fg = g_calc.error ? kCalcErrCol : GUI_COLOR_TEXT;
    gfx_draw_text_clipped(vx, vy, dw - 16, text, fg, scale);
}

void on_calc_key(Window *, const key_event_t *ev) {
    if (!ev || !ev->pressed) {
        return;
    }
    const char ch = ev->ascii;
    if (ch >= '0' && ch <= '9') {
        calc_digit(ch);
    } else if (ch == '+' || ch == '-' || ch == '*' || ch == '/' || ch == '%') {
        calc_operator(ch);
    } else if (ch == '=' || ch == '\n') {
        calc_equals();
    } else if (ch == '\b') {
        calc_backspace();
    } else if (ch == 'c' || ch == 'C' || ch == 0x1B) {
        calc_clear_all();
    }
}

} // namespace

Window *app_calculator_create(void) {
    if (g_calc_win) {
        return g_calc_win;
    }

    calc_clear_all();

    g_calc_win = gui_create_window("Calculator", 954, 392, kWinW, kWinH, true);
    if (!g_calc_win) {
        return nullptr;
    }
    g_calc_win->on_paint = on_calc_paint;
    g_calc_win->on_key = on_calc_key;
    gui_hide_window(g_calc_win);

    static const char *const kLabels[BTN_COUNT] = {
        "C",   "CE", "<-", "/",
        "7",   "8",  "9",  "*",
        "4",   "5",  "6",  "-",
        "1",   "2",  "3",  "+",
        "+/-", "0",  "%",  "=",
    };

    constexpr int kStartX = 12;
    constexpr int kStartY = 78;
    constexpr int kBtnW   = 53;
    constexpr int kBtnH   = 35;
    constexpr int kGapX   = 6;
    constexpr int kGapY   = 6;

    for (int i = 0; i < BTN_COUNT; ++i) {
        const int row = i / 4;
        const int col = i % 4;
        const int bx = kStartX + col * (kBtnW + kGapX);
        const int by = kStartY + row * (kBtnH + kGapY);
        gui_add_button(g_calc_win, bx, by, kBtnW, kBtnH, kLabels[i],
                       on_calc_button,
                       reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    }

    return g_calc_win;
}
