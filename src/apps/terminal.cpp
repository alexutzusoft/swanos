#include "apps/apps.h"
#include "arch/irq.h"
#include "drivers/ac97.h"
#include "drivers/rtc.h"
#include "gui/gfx.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#ifndef SWANOS_VERSION
#define SWANOS_VERSION "0.0.0"
#endif

namespace {

constexpr uint32_t kTermBg         = 0x000F131BU;
constexpr int      kWinW           = 560;
constexpr int      kWinH           = 310;
constexpr int      kScrollLines    = 64;
constexpr int      kLineCols       = 64;
constexpr int      kHistoryMax     = 16;
constexpr int      kCharAdv        = 9;   // font_8x8 scale=1 + 1px gap
constexpr int      kLineH          = 12;
constexpr int      kPadOuter       = 8;
constexpr int      kPadInner       = 8;
constexpr char     kPrompt[]       = "swanos> ";
constexpr int      kPromptLen      = 8;
constexpr int      kMaxInputLen    = 49;  // fits comfortably inside 526px inner width

enum LineKind : uint8_t {
    LINE_NORMAL = 0,
    LINE_MUTED  = 1,
    LINE_ACCENT = 2,
    LINE_PROMPT = 3,
};

struct TermState {
    char     lines[kScrollLines][kLineCols];
    uint8_t  kinds[kScrollLines];
    int      line_head;   // next write index (ring)
    int      line_count;  // valid lines stored (0..kScrollLines)

    char     input[kLineCols];
    int      input_len;

    char     history[kHistoryMax][kLineCols];
    int      hist_count;
    int      hist_pos;    // hist_count means editing new line
    char     draft[kLineCols];
};

Window    *g_term_win = nullptr;
TermState *g_term     = nullptr;

inline char to_lower_ascii(char ch) {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch + ('a' - 'A'));
    }
    return ch;
}

bool str_eq_ci(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (to_lower_ascii(*a) != to_lower_ascii(*b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

void term_clear(void) {
    if (!g_term) {
        return;
    }
    g_term->line_head = 0;
    g_term->line_count = 0;
}

void term_push_line(const char *text, LineKind kind) {
    if (!g_term) {
        return;
    }
    const int idx = g_term->line_head;
    fmt_copy(g_term->lines[idx], kLineCols, text ? text : "");
    g_term->kinds[idx] = static_cast<uint8_t>(kind);
    g_term->line_head = (idx + 1) % kScrollLines;
    if (g_term->line_count < kScrollLines) {
        ++g_term->line_count;
    }
}

void term_push_history(const char *cmd) {
    if (!g_term || !cmd || cmd[0] == '\0') {
        return;
    }
    // Avoid duplicating the immediately preceding history entry.
    if (g_term->hist_count > 0 &&
        str_eq_ci(g_term->history[g_term->hist_count - 1], cmd)) {
        g_term->hist_pos = g_term->hist_count;
        return;
    }
    if (g_term->hist_count < kHistoryMax) {
        fmt_copy(g_term->history[g_term->hist_count], kLineCols, cmd);
        ++g_term->hist_count;
    } else {
        for (int i = 0; i < kHistoryMax - 1; ++i) {
            fmt_copy(g_term->history[i], kLineCols, g_term->history[i + 1]);
        }
        fmt_copy(g_term->history[kHistoryMax - 1], kLineCols, cmd);
    }
    g_term->hist_pos = g_term->hist_count;
}

void term_set_input(const char *text) {
    if (!g_term) {
        return;
    }
    size_t n = fmt_copy(g_term->input, sizeof(g_term->input), text ? text : "");
    if (static_cast<int>(n) > kMaxInputLen) {
        n = static_cast<size_t>(kMaxInputLen);
        g_term->input[n] = '\0';
    }
    g_term->input_len = static_cast<int>(n);
}

void cmd_help(void) {
    term_push_line("help           list commands", LINE_MUTED);
    term_push_line("clear          clear screen", LINE_MUTED);
    term_push_line("ver            show SwanOS version", LINE_MUTED);
    term_push_line("mem            PMM, VMM, and heap stats", LINE_MUTED);
    term_push_line("uptime         show HH:MM:SS uptime", LINE_MUTED);
    term_push_line("date           show UTC date and time", LINE_MUTED);
    term_push_line("echo <text>    print text", LINE_MUTED);
    term_push_line("open <app>     welcome status terminal calc notes clock", LINE_MUTED);
    term_push_line("beep [hz] [ms] play sine tone", LINE_MUTED);
    term_push_line("chime          play startup chime", LINE_MUTED);
    term_push_line("vol [0-100]    get or set volume", LINE_MUTED);
    term_push_line("ping           print tick count", LINE_MUTED);
    term_push_line("about          system summary", LINE_MUTED);
}

void cmd_ver(void) {
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "SwanOS v");
    fmt_append(buf, sizeof(buf), SWANOS_VERSION);
    term_push_line(buf, LINE_ACCENT);
}

void cmd_mem(void) {
    char buf[kLineCols];

    const uint64_t pmm_free_mib  = (pmm_get_free_pages() * SWANOS_PAGE_SIZE) / (1024ULL * 1024ULL);
    const uint64_t pmm_total_mib = (pmm_get_total_pages() * SWANOS_PAGE_SIZE) / (1024ULL * 1024ULL);
    fmt_copy(buf, sizeof(buf), "PMM : ");
    fmt_append_u64_dec(buf, sizeof(buf), pmm_free_mib);
    fmt_append(buf, sizeof(buf), " / ");
    fmt_append_u64_dec(buf, sizeof(buf), pmm_total_mib);
    fmt_append(buf, sizeof(buf), " MiB free");
    term_push_line(buf, LINE_NORMAL);

    fmt_copy(buf, sizeof(buf), "VMM : ");
    fmt_append_u64_dec(buf, sizeof(buf), vmm_get_mapped_pages());
    fmt_append(buf, sizeof(buf), " mapped / ");
    fmt_append_u64_dec(buf, sizeof(buf), vmm_get_pt_pages());
    fmt_append(buf, sizeof(buf), " PT pages");
    term_push_line(buf, LINE_NORMAL);

    heap_stats_t hs = {};
    heap_get_stats(&hs);
    fmt_copy(buf, sizeof(buf), "Heap: ");
    fmt_append_u64_dec(buf, sizeof(buf), hs.used_bytes / 1024ULL);
    fmt_append(buf, sizeof(buf), " / ");
    fmt_append_u64_dec(buf, sizeof(buf), hs.mapped_bytes / 1024ULL);
    fmt_append(buf, sizeof(buf), " KiB used");
    term_push_line(buf, LINE_NORMAL);
}

void cmd_uptime(void) {
    const uint64_t total_s = pit_get_uptime_ms() / 1000ULL;
    const uint64_t hrs  = total_s / 3600ULL;
    const uint64_t mins = (total_s % 3600ULL) / 60ULL;
    const uint64_t secs = total_s % 60ULL;

    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "Uptime: ");
    fmt_append_u64_dec_pad(buf, sizeof(buf), hrs, 2, '0');
    fmt_append_char(buf, sizeof(buf), ':');
    fmt_append_u64_dec_pad(buf, sizeof(buf), mins, 2, '0');
    fmt_append_char(buf, sizeof(buf), ':');
    fmt_append_u64_dec_pad(buf, sizeof(buf), secs, 2, '0');
    term_push_line(buf, LINE_ACCENT);
}

void cmd_date(void) {
    rtc_time_t now = {};
    if (!rtc_get_time(&now)) {
        term_push_line("RTC not available.", LINE_MUTED);
        return;
    }
    char iso[24];
    rtc_format_iso(&now, iso, sizeof(iso));
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), iso);
    fmt_append(buf, sizeof(buf), " UTC");
    term_push_line(buf, LINE_ACCENT);
}

void cmd_open(const char *arg) {
    if (!arg || arg[0] == '\0') {
        term_push_line("Usage: open <welcome|status|terminal|calc|notes|clock>", LINE_MUTED);
        return;
    }
    if (str_eq_ci(arg, "welcome") || str_eq_ci(arg, "status") ||
        str_eq_ci(arg, "terminal") || str_eq_ci(arg, "calc") ||
        str_eq_ci(arg, "calculator") || str_eq_ci(arg, "notes") ||
        str_eq_ci(arg, "clock")) {
        app_open_by_name(arg);
        char buf[kLineCols];
        fmt_copy(buf, sizeof(buf), "Opened ");
        fmt_append(buf, sizeof(buf), arg);
        term_push_line(buf, LINE_MUTED);
        return;
    }
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "Unknown app: ");
    fmt_append(buf, sizeof(buf), arg);
    term_push_line(buf, LINE_MUTED);
}

void cmd_ping(void) {
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "pong (");
    fmt_append_u64_dec(buf, sizeof(buf), pit_get_ticks());
    fmt_append(buf, sizeof(buf), " ticks)");
    term_push_line(buf, LINE_ACCENT);
}

void cmd_about(void) {
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "SwanOS v");
    fmt_append(buf, sizeof(buf), SWANOS_VERSION);
    fmt_append(buf, sizeof(buf), " - freestanding x86-64 UEFI OS");
    term_push_line(buf, LINE_ACCENT);
    term_push_line("NASM + C11/C++20, zero libc, GOP GUI desktop.", LINE_MUTED);
}

bool parse_u32_token(const char **pp, uint32_t *out) {
    if (!pp || !*pp || !out) {
        return false;
    }
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p < '0' || *p > '9') {
        return false;
    }
    uint64_t val = 0;
    while (*p >= '0' && *p <= '9') {
        val = val * 10ULL + static_cast<uint64_t>(*p - '0');
        if (val > 0xFFFFFFFFULL) {
            val = 0xFFFFFFFFULL;
        }
        ++p;
    }
    *out = static_cast<uint32_t>(val);
    *pp = p;
    return true;
}

void cmd_beep(const char *arg) {
    if (!ac97_is_ready()) {
        term_push_line("Audio not available.", LINE_MUTED);
        return;
    }

    uint32_t freq = 440U;
    uint32_t ms   = 250U;
    const char *p = arg ? arg : "";
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p != '\0') {
        if (!parse_u32_token(&p, &freq)) {
            term_push_line("Usage: beep [freq] [ms]", LINE_MUTED);
            return;
        }
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p != '\0') {
            if (!parse_u32_token(&p, &ms)) {
                term_push_line("Usage: beep [freq] [ms]", LINE_MUTED);
                return;
            }
            while (*p == ' ' || *p == '\t') {
                ++p;
            }
            if (*p != '\0') {
                term_push_line("Usage: beep [freq] [ms]", LINE_MUTED);
                return;
            }
        }
    }

    if (freq < 60U)   freq = 60U;
    if (freq > 4000U) freq = 4000U;
    if (ms < 30U)     ms = 30U;
    if (ms > 650U)    ms = 650U;

    ac97_play_tone(freq, ms, 100U);

    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "Beep ");
    fmt_append_u64_dec(buf, sizeof(buf), freq);
    fmt_append(buf, sizeof(buf), " Hz (");
    fmt_append_u64_dec(buf, sizeof(buf), ms);
    fmt_append(buf, sizeof(buf), " ms)");
    term_push_line(buf, LINE_ACCENT);
}

void cmd_chime(void) {
    if (!ac97_is_ready()) {
        term_push_line("Audio not available.", LINE_MUTED);
        return;
    }
    ac97_play_chime();
    term_push_line("Playing startup chime...", LINE_ACCENT);
}

void cmd_vol(const char *arg) {
    if (!ac97_is_ready()) {
        term_push_line("Audio not available.", LINE_MUTED);
        return;
    }
    const char *p = arg ? arg : "";
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p != '\0') {
        uint32_t level = 0U;
        if (!parse_u32_token(&p, &level)) {
            term_push_line("Usage: vol [0-100]", LINE_MUTED);
            return;
        }
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (*p != '\0') {
            term_push_line("Usage: vol [0-100]", LINE_MUTED);
            return;
        }
        if (level > 100U) {
            level = 100U;
        }
        ac97_set_volume(static_cast<uint8_t>(level));
    }

    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "Volume: ");
    fmt_append_u64_dec(buf, sizeof(buf), ac97_get_volume());
    fmt_append(buf, sizeof(buf), "%");
    term_push_line(buf, LINE_ACCENT);
}

void term_exec(const char *raw) {
    if (!raw) {
        return;
    }
    // Trim leading spaces.
    const char *p = raw;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == '\0') {
        return;
    }

    // Extract command verb.
    char verb[kLineCols];
    int vi = 0;
    while (*p && *p != ' ' && *p != '\t' && vi + 1 < kLineCols) {
        verb[vi++] = *p++;
    }
    verb[vi] = '\0';

    // Skip spaces before argument.
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    char arg_buf[kLineCols];
    size_t arg_len = fmt_copy(arg_buf, sizeof(arg_buf), p);
    while (arg_len > 0 && (arg_buf[arg_len - 1] == ' ' || arg_buf[arg_len - 1] == '\t')) {
        arg_buf[--arg_len] = '\0';
    }
    const char *arg = arg_buf;

    if (str_eq_ci(verb, "help")) {
        cmd_help();
    } else if (str_eq_ci(verb, "clear")) {
        term_clear();
    } else if (str_eq_ci(verb, "ver")) {
        cmd_ver();
    } else if (str_eq_ci(verb, "mem")) {
        cmd_mem();
    } else if (str_eq_ci(verb, "uptime")) {
        cmd_uptime();
    } else if (str_eq_ci(verb, "date")) {
        cmd_date();
    } else if (str_eq_ci(verb, "echo")) {
        term_push_line(arg, LINE_NORMAL);
    } else if (str_eq_ci(verb, "open")) {
        cmd_open(arg);
    } else if (str_eq_ci(verb, "beep")) {
        cmd_beep(arg);
    } else if (str_eq_ci(verb, "chime")) {
        cmd_chime();
    } else if (str_eq_ci(verb, "vol")) {
        cmd_vol(arg);
    } else if (str_eq_ci(verb, "ping")) {
        cmd_ping();
    } else if (str_eq_ci(verb, "about")) {
        cmd_about();
    } else {
        char buf[kLineCols];
        fmt_copy(buf, sizeof(buf), "Unknown command: ");
        fmt_append(buf, sizeof(buf), verb);
        fmt_append(buf, sizeof(buf), ". Type 'help'.");
        term_push_line(buf, LINE_MUTED);
    }
}

void on_term_paint(Window *win, int cx, int cy, int cw, int ch) {
    if (!g_term) {
        return;
    }

    const int bx = cx + kPadOuter;
    const int by = cy + kPadOuter;
    const int bw = cw - kPadOuter * 2;
    const int bh = ch - kPadOuter * 2;
    if (bw <= 20 || bh <= 20) {
        return;
    }

    gfx_fill_rect(bx, by, bw, bh, kTermBg);
    gfx_draw_rect(bx, by, bw, bh, GUI_COLOR_BORDER_INACT);

    const int tx = bx + kPadInner;
    const int ty = by + kPadInner;
    const int tw = bw - kPadInner * 2;
    const int th = bh - kPadInner * 2;
    if (tw <= 0 || th <= 0) {
        return;
    }

    int max_rows = th / kLineH;
    if (max_rows < 1) {
        max_rows = 1;
    }
    // Reserve the last row for the live prompt + input line.
    const int scroll_rows = (max_rows > 1) ? (max_rows - 1) : 0;
    const int show_count = (g_term->line_count < scroll_rows) ? g_term->line_count : scroll_rows;

    const GfxRect saved = gfx_get_clip();
    gfx_intersect_clip(tx, ty, tw, th);

    // Draw trailing scrollback lines oldest-to-newest.
    const int start_idx = (g_term->line_head - show_count + kScrollLines) % kScrollLines;
    int y = ty;
    for (int i = 0; i < show_count; ++i) {
        const int idx = (start_idx + i) % kScrollLines;
        const LineKind kind = static_cast<LineKind>(g_term->kinds[idx]);
        if (kind == LINE_PROMPT) {
            gfx_draw_text_clipped(tx, y, tw, kPrompt, GUI_COLOR_ACCENT, 1);
            const int pw = kPromptLen * kCharAdv;
            gfx_draw_text_clipped(tx + pw, y, tw - pw, g_term->lines[idx], GUI_COLOR_TEXT, 1);
        } else {
            const uint32_t fg = (kind == LINE_MUTED)  ? GUI_COLOR_TEXT_MUTED
                              : (kind == LINE_ACCENT) ? GUI_COLOR_ACCENT_LIGHT
                                                      : GUI_COLOR_TEXT;
            gfx_draw_text_clipped(tx, y, tw, g_term->lines[idx], fg, 1);
        }
        y += kLineH;
    }

    // Active prompt + input line.
    gfx_draw_text_clipped(tx, y, tw, kPrompt, GUI_COLOR_ACCENT, 1);
    const int prompt_w = kPromptLen * kCharAdv;
    gfx_draw_text_clipped(tx + prompt_w, y, tw - prompt_w, g_term->input, GUI_COLOR_TEXT, 1);

    // Blinking cursor synced to PIT ticks (only when Terminal is focused).
    const bool focused = (gui_active_window() == win);
    const bool blink_on = ((pit_get_ticks() / 50ULL) & 1ULL) == 0ULL;
    if (focused && blink_on) {
        const int cur_x = tx + prompt_w + g_term->input_len * kCharAdv;
        if (cur_x + 7 <= tx + tw) {
            gfx_fill_rect(cur_x, y, 7, 9, GUI_COLOR_ACCENT);
        }
    }

    // Restore caller clip rect via reset/reapply (gfx_set_clip matches saved).
    gfx_set_clip(saved.x, saved.y, saved.w, saved.h);
}

void on_term_key(Window *, const key_event_t *ev) {
    if (!g_term || !ev || !ev->pressed) {
        return;
    }

    if (ev->key == KEY_UP) {
        if (g_term->hist_count == 0) {
            return;
        }
        if (g_term->hist_pos == g_term->hist_count) {
            fmt_copy(g_term->draft, sizeof(g_term->draft), g_term->input);
        }
        if (g_term->hist_pos > 0) {
            --g_term->hist_pos;
            term_set_input(g_term->history[g_term->hist_pos]);
            gui_mark_dirty();
        }
        return;
    }

    if (ev->key == KEY_DOWN) {
        if (g_term->hist_pos < g_term->hist_count) {
            ++g_term->hist_pos;
            if (g_term->hist_pos == g_term->hist_count) {
                term_set_input(g_term->draft);
            } else {
                term_set_input(g_term->history[g_term->hist_pos]);
            }
            gui_mark_dirty();
        }
        return;
    }

    if (ev->ascii == '\b') {
        if (g_term->input_len > 0) {
            g_term->input[--g_term->input_len] = '\0';
            gui_mark_dirty();
        }
        return;
    }

    if (ev->ascii == '\n') {
        char cmd[kLineCols];
        fmt_copy(cmd, sizeof(cmd), g_term->input);
        term_push_line(cmd, LINE_PROMPT);
        g_term->input[0] = '\0';
        g_term->input_len = 0;
        g_term->draft[0] = '\0';
        term_push_history(cmd);
        term_exec(cmd);
        g_term->hist_pos = g_term->hist_count;
        gui_mark_dirty();
        return;
    }

    if (ev->ascii >= 0x20 && ev->ascii <= 0x7E) {
        if (g_term->input_len < kMaxInputLen) {
            g_term->input[g_term->input_len++] = ev->ascii;
            g_term->input[g_term->input_len] = '\0';
            gui_mark_dirty();
        }
    }
}

} // namespace

Window *app_terminal_create(void) {
    if (g_term_win) {
        return g_term_win;
    }
    if (!g_term) {
        g_term = new TermState();
        if (!g_term) {
            return nullptr;
        }
        g_term->line_head = 0;
        g_term->line_count = 0;
        g_term->input[0] = '\0';
        g_term->input_len = 0;
        g_term->hist_count = 0;
        g_term->hist_pos = 0;
        g_term->draft[0] = '\0';

        char banner[kLineCols];
        fmt_copy(banner, sizeof(banner), "SwanOS v");
        fmt_append(banner, sizeof(banner), SWANOS_VERSION);
        fmt_append(banner, sizeof(banner), " shell");
        term_push_line(banner, LINE_ACCENT);
        term_push_line("Type 'help' for commands.", LINE_MUTED);
    }

    const int sw = gfx_width();
    const int x = (sw > kWinW) ? ((sw - kWinW) / 2) : 16;
    const int y = 392;

    g_term_win = gui_create_window("Terminal", x, y, kWinW, kWinH, true);
    if (!g_term_win) {
        return nullptr;
    }
    g_term_win->on_paint = on_term_paint;
    g_term_win->on_key = on_term_key;
    return g_term_win;
}

void apps_init(void) {
    Window *term  = app_terminal_create();
    (void)app_calculator_create();
    (void)app_notes_create();
    (void)app_clock_create();
    if (term) {
        gui_focus_window(term);
    }
}

void app_open_by_name(const char *name) {
    if (!name || name[0] == '\0') {
        return;
    }
    const char *target = nullptr;
    if (str_eq_ci(name, "welcome")) {
        target = "Welcome";
    } else if (str_eq_ci(name, "status")) {
        target = "System Status";
    } else if (str_eq_ci(name, "terminal")) {
        target = "Terminal";
    } else if (str_eq_ci(name, "calc") || str_eq_ci(name, "calculator")) {
        target = "Calculator";
    } else if (str_eq_ci(name, "notes")) {
        target = "Notes";
    } else if (str_eq_ci(name, "clock")) {
        target = "Clock";
    }
    if (!target) {
        return;
    }
    Window *win = gui_find_window(target);
    if (win) {
        gui_launch_or_focus(win);
    }
}

void apps_reset_layout(void) {
    const int sw = gfx_width();
    if (Window *term = gui_find_window("Terminal")) {
        term->w = kWinW;
        term->h = kWinH;
        term->x = (sw > kWinW) ? ((sw - kWinW) / 2) : 16;
        term->y = 392;
        gui_show_window(term);
    }
    if (Window *calc = gui_find_window("Calculator")) {
        calc->x = 954;
        calc->y = 392;
        gui_hide_window(calc);
    }
    if (Window *notes = gui_find_window("Notes")) {
        notes->x = 420;
        notes->y = 210;
        gui_hide_window(notes);
    }
    if (Window *clock = gui_find_window("Clock")) {
        clock->x = 64;
        clock->y = 392;
        gui_hide_window(clock);
    }
}
