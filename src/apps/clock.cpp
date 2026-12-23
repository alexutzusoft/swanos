#include "apps/apps.h"
#include "arch/irq.h"
#include "drivers/rtc.h"
#include "gui/gfx.h"

namespace {

constexpr uint32_t kClockBg = 0x000F131BU;
constexpr int      kWinW    = 270;
constexpr int      kWinH    = 224;

struct ClockState {
    bool     running;
    uint64_t elapsed_ms;
    uint64_t start_ms;
};

Window     *g_clock_win    = nullptr;
Widget     *g_btn_toggle   = nullptr;
ClockState  g_sw           = {};

uint64_t stopwatch_ms(void) {
    if (!g_sw.running) {
        return g_sw.elapsed_ms;
    }
    const uint64_t now = pit_get_uptime_ms();
    return g_sw.elapsed_ms + ((now >= g_sw.start_ms) ? (now - g_sw.start_ms) : 0ULL);
}

void on_clock_toggle(Window *, void *) {
    const uint64_t now = pit_get_uptime_ms();
    if (g_sw.running) {
        g_sw.elapsed_ms += (now >= g_sw.start_ms) ? (now - g_sw.start_ms) : 0ULL;
        g_sw.running = false;
        gui_set_widget_text(g_btn_toggle, "Start");
    } else {
        g_sw.start_ms = now;
        g_sw.running = true;
        gui_set_widget_text(g_btn_toggle, "Pause");
    }
    gui_mark_dirty();
}

void on_clock_reset(Window *, void *) {
    g_sw.running = false;
    g_sw.elapsed_ms = 0;
    g_sw.start_ms = pit_get_uptime_ms();
    gui_set_widget_text(g_btn_toggle, "Start");
    gui_mark_dirty();
}

void on_clock_paint(Window *, int cx, int cy, int cw, int) {
    const int dx = cx + 14;
    const int dy = cy + 12;
    const int dw = cw - 28;
    const int dh = 130;

    gfx_fill_rect(dx, dy, dw, dh, kClockBg);
    gfx_draw_rect(dx, dy, dw, dh, GUI_COLOR_BORDER_INACT);

    // Row 1: live RTC UTC date and wall-clock time.
    rtc_time_t now = {};
    char date_buf[16];
    char time_buf[16];
    if (rtc_get_time(&now)) {
        rtc_format_date(&now, date_buf, sizeof(date_buf));
        rtc_format_time(&now, time_buf, sizeof(time_buf));
    } else {
        fmt_copy(date_buf, sizeof(date_buf), "---- -- --");
        fmt_copy(time_buf, sizeof(time_buf), "--:--:--");
    }

    gfx_draw_text(dx + 12, dy + 10, "UTC", GUI_COLOR_TEXT_DIM, 1);
    const int date_w = gfx_text_width(date_buf, 1);
    gfx_draw_text(dx + dw - 12 - date_w, dy + 10, date_buf, GUI_COLOR_TEXT_MUTED, 1);
    const int time_w = gfx_text_width(time_buf, 2);
    gfx_draw_text(dx + dw - 12 - time_w, dy + 26, time_buf, GUI_COLOR_ACCENT_LIGHT, 2);

    gfx_draw_hline(dx + 10, dy + 52, dw - 20, GUI_COLOR_BORDER_INACT);

    // Row 2: system uptime HH:MM:SS.
    const uint64_t up_s = pit_get_uptime_ms() / 1000ULL;
    const uint64_t hrs  = up_s / 3600ULL;
    const uint64_t mins = (up_s % 3600ULL) / 60ULL;
    const uint64_t secs = up_s % 60ULL;

    char up_buf[16];
    fmt_copy(up_buf, sizeof(up_buf), "");
    fmt_append_u64_dec_pad(up_buf, sizeof(up_buf), hrs, 2, '0');
    fmt_append_char(up_buf, sizeof(up_buf), ':');
    fmt_append_u64_dec_pad(up_buf, sizeof(up_buf), mins, 2, '0');
    fmt_append_char(up_buf, sizeof(up_buf), ':');
    fmt_append_u64_dec_pad(up_buf, sizeof(up_buf), secs, 2, '0');

    gfx_draw_text(dx + 12, dy + 68, "UPTIME", GUI_COLOR_TEXT_DIM, 1);
    const int up_w = gfx_text_width(up_buf, 2);
    gfx_draw_text(dx + dw - 12 - up_w, dy + 64, up_buf, GUI_COLOR_TEXT, 2);

    gfx_draw_hline(dx + 10, dy + 90, dw - 20, GUI_COLOR_BORDER_INACT);

    // Row 3: stopwatch MM:SS.t.
    const uint64_t sw_ms     = stopwatch_ms();
    const uint64_t sw_s      = sw_ms / 1000ULL;
    const uint64_t sw_mins   = (sw_s / 60ULL) % 100ULL;
    const uint64_t sw_secs   = sw_s % 60ULL;
    const uint64_t sw_tenths = (sw_ms % 1000ULL) / 100ULL;

    char sw_buf[16];
    fmt_copy(sw_buf, sizeof(sw_buf), "");
    fmt_append_u64_dec_pad(sw_buf, sizeof(sw_buf), sw_mins, 2, '0');
    fmt_append_char(sw_buf, sizeof(sw_buf), ':');
    fmt_append_u64_dec_pad(sw_buf, sizeof(sw_buf), sw_secs, 2, '0');
    fmt_append_char(sw_buf, sizeof(sw_buf), '.');
    fmt_append_u64_dec(sw_buf, sizeof(sw_buf), sw_tenths);

    gfx_draw_text(dx + 12, dy + 106, "TIMER", GUI_COLOR_TEXT_DIM, 1);
    const int sw_w = gfx_text_width(sw_buf, 2);
    gfx_draw_text(dx + dw - 12 - sw_w, dy + 102, sw_buf, GUI_COLOR_ACCENT, 2);
}

} // namespace

Window *app_clock_create(void) {
    if (g_clock_win) {
        return g_clock_win;
    }

    g_sw.running = false;
    g_sw.elapsed_ms = 0;
    g_sw.start_ms = 0;

    g_clock_win = gui_create_window("Clock", 64, 392, kWinW, kWinH, true);
    if (!g_clock_win) {
        return nullptr;
    }
    g_clock_win->on_paint = on_clock_paint;
    gui_hide_window(g_clock_win);

    g_btn_toggle = gui_add_button(g_clock_win, 14,  152, 114, 30, "Start", on_clock_toggle);
    gui_add_button(g_clock_win, 140, 152, 114, 30, "Reset", on_clock_reset);
    return g_clock_win;
}
