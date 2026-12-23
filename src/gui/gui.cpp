#include "gui/gui.h"
#include "apps/apps.h"
#include "arch/irq.h"
#include "gui/gfx.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#ifndef SWANOS_VERSION
#define SWANOS_VERSION "0.0.0"
#endif

namespace {

constexpr int kBorderPx       = 1;
constexpr int kTaskbarPillGap = 6;
constexpr int kTaskbarPillMax = 148;
constexpr int kTaskbarPillMin = 72;

// Window manager state (ordered back-to-front in g_windows).
bool     g_active       = false;
bool     g_dirty        = true;
uint64_t g_last_tick    = 0;
int      g_next_id      = 1;
int      g_win_count    = 0;
Window  *g_windows[GUI_MAX_WINDOWS] = {};

// Input & interaction state.
int      g_mouse_x       = 0;
int      g_mouse_y       = 0;
uint8_t  g_mouse_buttons = 0;
Window  *g_drag_win      = nullptr;
int      g_drag_off_x    = 0;
int      g_drag_off_y    = 0;
Window  *g_press_close   = nullptr;
Window  *g_press_btn_win = nullptr;
int      g_press_btn_idx = -1;

// Last key snapshot for System Status window.
bool     g_has_last_key  = false;
key_event_t g_last_key   = {};

// Built-in desktop windows.
Window  *g_welcome_win   = nullptr;
Window  *g_status_win    = nullptr;

struct ClientRect {
    int x;
    int y;
    int w;
    int h;
};

inline bool point_in_rect(int px, int py, int rx, int ry, int rw, int rh) {
    return px >= rx && px < rx + rw && py >= ry && py < ry + rh;
}

inline int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

inline ClientRect window_client_rect(const Window *win) {
    const int x = win->x + kBorderPx;
    const int y = win->y + GUI_TITLE_H;
    const int w = win->w - kBorderPx * 2;
    const int h = win->h - GUI_TITLE_H - kBorderPx;
    return {x, y, (w > 0) ? w : 0, (h > 0) ? h : 0};
}

inline void close_btn_rect(const Window *win, int *rx, int *ry, int *rw, int *rh) {
    *rw = GUI_CLOSE_W;
    *rh = GUI_TITLE_H - 2;
    *rx = win->x + win->w - kBorderPx - GUI_CLOSE_W;
    *ry = win->y + kBorderPx;
}

void clamp_window_pos(Window *win) {
    const int sw = gfx_width();
    const int sh = gfx_height();
    const int max_x = (sw > win->w) ? (sw - win->w) : 0;
    const int max_y = (sh > GUI_TASKBAR_H + GUI_TITLE_H)
                          ? (sh - GUI_TASKBAR_H - GUI_TITLE_H)
                          : 0;
    win->x = clamp_int(win->x, 0, max_x);
    win->y = clamp_int(win->y, 0, max_y);
}

int find_window_index(const Window *win) {
    for (int i = 0; i < g_win_count; ++i) {
        if (g_windows[i] == win) {
            return i;
        }
    }
    return -1;
}

int taskbar_pill_width(void) {
    if (g_win_count <= 0) {
        return kTaskbarPillMax;
    }
    const int sw = gfx_width();
    const int start_x = 96;
    const int right_reserve = 176;
    const int avail = sw - start_x - right_reserve - g_win_count * kTaskbarPillGap;
    if (avail <= 0) {
        return kTaskbarPillMin;
    }
    int pw = avail / g_win_count;
    if (pw > kTaskbarPillMax) pw = kTaskbarPillMax;
    if (pw < kTaskbarPillMin) pw = kTaskbarPillMin;
    return pw;
}

void compute_default_layout(int *wx, int *wy, int *ww, int *wh,
                            int *sx, int *sy, int *sw, int *sh) {
    const int scr_w = gfx_width();

    *ww = 420;
    *wh = 238;
    *sw = 420;
    *sh = 238;
    constexpr int kGap = 28;
    const int total_w = *ww + kGap + *sw;

    int start_x = (scr_w - total_w) / 2;
    if (start_x < 16) {
        start_x = 16;
    }
    const int start_y = 126;

    *wx = start_x;
    *wy = start_y;
    *sx = start_x + *ww + kGap;
    *sy = start_y;
}

/* -------------------------------------------------------------------------
 * Built-in window callbacks
 * ------------------------------------------------------------------------- */

void on_welcome_launch(Window *, void *user_data) {
    const char *name = static_cast<const char *>(user_data);
    if (name) {
        app_open_by_name(name);
    }
}

void on_welcome_reset(Window *, void *) {
    int wx, wy, ww, wh, sx, sy, sw, sh;
    compute_default_layout(&wx, &wy, &ww, &wh, &sx, &sy, &sw, &sh);
    if (g_welcome_win) {
        g_welcome_win->x = wx;
        g_welcome_win->y = wy;
        g_welcome_win->w = ww;
        g_welcome_win->h = wh;
        clamp_window_pos(g_welcome_win);
        g_welcome_win->visible = true;
        g_welcome_win->minimized = false;
    }
    if (g_status_win) {
        g_status_win->x = sx;
        g_status_win->y = sy;
        g_status_win->w = sw;
        g_status_win->h = sh;
        clamp_window_pos(g_status_win);
        g_status_win->visible = true;
        g_status_win->minimized = false;
    }
    apps_reset_layout();
    if (Window *term = gui_find_window("Terminal")) {
        clamp_window_pos(term);
        gui_focus_window(term);
    } else if (g_welcome_win) {
        gui_focus_window(g_welcome_win);
    }
    gui_mark_dirty();
}

void on_welcome_paint(Window *, int cx, int cy, int cw, int) {
    // Crisp hairline divider separating intro from launcher buttons.
    gfx_draw_hline(cx + 18, cy + 98, cw - 36, GUI_COLOR_BORDER_INACT);
}

void on_status_paint(Window *, int cx, int cy, int cw, int ch) {
    const int label_x = cx + 18;
    const int val_x   = cx + 112;
    const int val_w   = cw - (val_x - cx) - 18;
    const int row_h   = 24;
    int y = cy + 18;

    char buf[96];

    // PMM: free / total MiB
    const uint64_t pmm_free_mib  = (pmm_get_free_pages() * SWANOS_PAGE_SIZE) / (1024ULL * 1024ULL);
    const uint64_t pmm_total_mib = (pmm_get_total_pages() * SWANOS_PAGE_SIZE) / (1024ULL * 1024ULL);
    fmt_copy(buf, sizeof(buf), "");
    fmt_append_u64_dec(buf, sizeof(buf), pmm_free_mib);
    fmt_append(buf, sizeof(buf), " / ");
    fmt_append_u64_dec(buf, sizeof(buf), pmm_total_mib);
    fmt_append(buf, sizeof(buf), " MiB free");
    gfx_draw_text(label_x, y, "PMM", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text_clipped(val_x, y, val_w, buf, GUI_COLOR_TEXT, 1);
    y += row_h;

    // VMM: mapped pages / PT pages
    fmt_copy(buf, sizeof(buf), "");
    fmt_append_u64_dec(buf, sizeof(buf), vmm_get_mapped_pages());
    fmt_append(buf, sizeof(buf), " mapped / ");
    fmt_append_u64_dec(buf, sizeof(buf), vmm_get_pt_pages());
    fmt_append(buf, sizeof(buf), " PT");
    gfx_draw_text(label_x, y, "VMM", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text_clipped(val_x, y, val_w, buf, GUI_COLOR_TEXT, 1);
    y += row_h;

    // Heap: used / mapped KiB
    heap_stats_t hs = {};
    heap_get_stats(&hs);
    const uint64_t heap_used_kib   = hs.used_bytes / 1024ULL;
    const uint64_t heap_mapped_kib = hs.mapped_bytes / 1024ULL;
    fmt_copy(buf, sizeof(buf), "");
    fmt_append_u64_dec(buf, sizeof(buf), heap_used_kib);
    fmt_append(buf, sizeof(buf), " / ");
    fmt_append_u64_dec(buf, sizeof(buf), heap_mapped_kib);
    fmt_append(buf, sizeof(buf), " KiB used");
    gfx_draw_text(label_x, y, "Heap", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text_clipped(val_x, y, val_w, buf, GUI_COLOR_TEXT, 1);
    y += row_h;

    // Uptime: MM:SS.t
    const uint64_t up_ms  = pit_get_uptime_ms();
    const uint64_t total_s = up_ms / 1000ULL;
    const uint64_t mins   = total_s / 60ULL;
    const uint64_t secs   = total_s % 60ULL;
    const uint64_t tenths = (up_ms % 1000ULL) / 100ULL;
    fmt_copy(buf, sizeof(buf), "");
    fmt_append_u64_dec_pad(buf, sizeof(buf), mins, 2, '0');
    fmt_append_char(buf, sizeof(buf), ':');
    fmt_append_u64_dec_pad(buf, sizeof(buf), secs, 2, '0');
    fmt_append_char(buf, sizeof(buf), '.');
    fmt_append_u64_dec(buf, sizeof(buf), tenths);
    gfx_draw_text(label_x, y, "Uptime", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text_clipped(val_x, y, val_w, buf, GUI_COLOR_ACCENT_LIGHT, 1);
    y += row_h;

    // Mouse: (x, y) + L R M indicators
    fmt_copy(buf, sizeof(buf), "(");
    fmt_append_i64_dec(buf, sizeof(buf), g_mouse_x);
    fmt_append(buf, sizeof(buf), ", ");
    fmt_append_i64_dec(buf, sizeof(buf), g_mouse_y);
    fmt_append_char(buf, sizeof(buf), ')');
    gfx_draw_text(label_x, y, "Mouse", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text_clipped(val_x, y, val_w - 74, buf, GUI_COLOR_TEXT, 1);

    // Compact L / R / M button state chips aligned on the right.
    static constexpr struct { uint8_t mask; char ch; } kBtns[3] = {
        {MOUSE_BTN_LEFT,   'L'},
        {MOUSE_BTN_RIGHT,  'R'},
        {MOUSE_BTN_MIDDLE, 'M'},
    };
    int chip_x = cx + cw - 18 - 3 * 22 + 4;
    for (int i = 0; i < 3; ++i) {
        const bool down = (g_mouse_buttons & kBtns[i].mask) != 0;
        const uint32_t bg = down ? GUI_COLOR_ACCENT : GUI_COLOR_SURFACE_ALT;
        const uint32_t bd = down ? GUI_COLOR_ACCENT_LIGHT : GUI_COLOR_BORDER_INACT;
        const uint32_t fg = down ? GUI_COLOR_BG : GUI_COLOR_TEXT_DIM;
        gfx_fill_rect(chip_x, y - 4, 18, 16, bg);
        gfx_draw_rect(chip_x, y - 4, 18, 16, bd);
        gfx_draw_char(chip_x + 5, y, kBtns[i].ch, fg, 1);
        chip_x += 22;
    }
    y += row_h;

    // Last Key
    if (!g_has_last_key) {
        fmt_copy(buf, sizeof(buf), "-");
    } else if (g_last_key.ascii >= 0x20 && g_last_key.ascii <= 0x7E) {
        fmt_copy(buf, sizeof(buf), "'");
        fmt_append_char(buf, sizeof(buf), g_last_key.ascii);
        fmt_append(buf, sizeof(buf), "' (");
        fmt_append_u64_hex(buf, sizeof(buf), g_last_key.key);
        fmt_append_char(buf, sizeof(buf), ')');
    } else {
        fmt_copy(buf, sizeof(buf), "key ");
        fmt_append_u64_hex(buf, sizeof(buf), g_last_key.key);
    }
    gfx_draw_text(label_x, y, "Last Key", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text_clipped(val_x, y, val_w, buf, GUI_COLOR_TEXT, 1);

    // Subtle divider + live horizontal activity bar driven by PIT ticks.
    const int bar_x = cx + 18;
    const int bar_w = cw - 36;
    const int bar_h = 8;
    const int bar_y = cy + ch - 28;
    gfx_draw_hline(bar_x, bar_y - 16, bar_w, GUI_COLOR_BORDER_INACT);
    gfx_draw_text(bar_x, bar_y - 11, "Activity", GUI_COLOR_TEXT_DIM, 1);

    const int track_y = bar_y + 2;
    gfx_fill_rect(bar_x, track_y, bar_w, bar_h, GUI_COLOR_SURFACE_ALT);
    gfx_draw_rect(bar_x, track_y, bar_w, bar_h, GUI_COLOR_BORDER_INACT);

    const int inner_w = bar_w - 2;
    if (inner_w > 24) {
        const int seg_w = 56;
        const int travel = inner_w - seg_w;
        const uint64_t ticks = pit_get_ticks();
        // Smooth ping-pong glide across the track (1px per 10ms tick).
        const uint64_t period = static_cast<uint64_t>(travel) * 2ULL;
        const uint64_t phase = (period > 0) ? ((ticks * 2ULL) % period) : 0;
        const int offset = (phase < static_cast<uint64_t>(travel))
                               ? static_cast<int>(phase)
                               : static_cast<int>(period - phase);
        const int sx = bar_x + 1 + offset;
        gfx_fill_rect(sx, track_y + 1, seg_w, bar_h - 2, GUI_COLOR_ACCENT);
        gfx_draw_hline(sx, track_y + 1, seg_w, GUI_COLOR_ACCENT_LIGHT);
    }
}

/* -------------------------------------------------------------------------
 * Rendering helpers
 * ------------------------------------------------------------------------- */

void draw_desktop(void) {
    const int sw = gfx_width();

    gfx_reset_clip();
    gfx_clear(GUI_COLOR_BG);

    // Subtle centered watermark in the open sky band above the default windows.
    static constexpr char kWatermark[] = "SwanOS";
    const int wm_scale = 4;
    const int wm_w = gfx_text_width(kWatermark, wm_scale);
    const int wm_h = gfx_text_height(wm_scale);
    const int wm_x = (sw - wm_w) / 2;
    const int wm_y = (126 - wm_h) / 2;
    gfx_draw_text(wm_x, (wm_y >= 16) ? wm_y : 16, kWatermark, GUI_COLOR_WATERMARK, wm_scale);
}

void draw_window(Window *win, bool is_active) {
    const int x = win->x;
    const int y = win->y;
    const int w = win->w;
    const int h = win->h;

    gfx_reset_clip();

    // Subtle hard offset shadow (flat, clean, zero blur/glow slop).
    gfx_fill_rect(x + 4, y + 4, w, h, GUI_COLOR_SHADOW);

    // Window outer surface & border hairline.
    const uint32_t border_col = is_active ? GUI_COLOR_BORDER_ACT : GUI_COLOR_BORDER_INACT;
    const uint32_t title_col  = is_active ? GUI_COLOR_TITLE_ACTIVE : GUI_COLOR_TITLE_INACT;

    gfx_fill_rect(x, y, w, h, GUI_COLOR_SURFACE);
    gfx_fill_rect(x + 1, y + 1, w - 2, GUI_TITLE_H - 1, title_col);
    gfx_draw_rect(x, y, w, h, border_col);
    gfx_draw_hline(x + 1, y + GUI_TITLE_H - 1, w - 2, GUI_COLOR_BORDER_INACT);

    // Active focus indicator dot on the left of the title bar.
    const uint32_t dot_col = is_active ? GUI_COLOR_ACCENT : GUI_COLOR_BORDER_ACT;
    gfx_fill_rect(x + 10, y + (GUI_TITLE_H - 6) / 2, 6, 6, dot_col);
    if (is_active) {
        gfx_draw_hline(x + 10, y + (GUI_TITLE_H - 6) / 2, 6, GUI_COLOR_ACCENT_LIGHT);
    }

    // Window title text.
    const int title_x = x + 24;
    const int title_y = y + (GUI_TITLE_H - gfx_text_height(1)) / 2;
    const int title_max_w = w - 24 - (win->closable ? (GUI_CLOSE_W + 6) : 10);
    const uint32_t title_fg = is_active ? GUI_COLOR_TEXT : GUI_COLOR_TEXT_MUTED;
    gfx_draw_text_clipped(title_x, title_y, title_max_w, win->title, title_fg, 1);

    // Close button ('x') on right side of title bar.
    if (win->closable) {
        int bx, by, bw, bh;
        close_btn_rect(win, &bx, &by, &bw, &bh);
        const bool hover = point_in_rect(g_mouse_x, g_mouse_y, bx, by, bw, bh);
        const bool press = (g_press_close == win) && hover;
        if (hover || press) {
            gfx_fill_rect(bx, by, bw, bh, press ? 0x00A83A3AU : GUI_COLOR_CLOSE_HOVER);
        }
        const uint32_t x_fg = (hover || press) ? GUI_COLOR_TEXT : GUI_COLOR_TEXT_MUTED;
        const int cx = bx + bw / 2;
        const int cy = by + bh / 2;
        gfx_draw_line(cx - 4, cy - 4, cx + 4, cy + 4, x_fg);
        gfx_draw_line(cx - 4, cy + 4, cx + 4, cy - 4, x_fg);
    }

    // Clip client area so widgets and custom on_paint can never overflow.
    const ClientRect cr = window_client_rect(win);
    if (cr.w <= 0 || cr.h <= 0) {
        return;
    }
    gfx_set_clip(cr.x, cr.y, cr.w, cr.h);

    if (win->on_paint) {
        win->on_paint(win, cr.x, cr.y, cr.w, cr.h);
    }

    // Render child widgets (labels & buttons).
    for (int i = 0; i < win->widget_count; ++i) {
        const Widget &wd = win->widgets[i];
        const int wx = cr.x + wd.x;
        const int wy = cr.y + wd.y;

        if (wd.kind == WIDGET_LABEL) {
            gfx_draw_text_clipped(wx, wy, cr.x + cr.w - wx, wd.text, wd.color, wd.scale);
        } else if (wd.kind == WIDGET_BUTTON) {
            const bool inside = wd.enabled &&
                                point_in_rect(g_mouse_x, g_mouse_y, wx, wy, wd.w, wd.h) &&
                                point_in_rect(g_mouse_x, g_mouse_y, cr.x, cr.y, cr.w, cr.h) &&
                                is_active;
            const bool pressed = (g_press_btn_win == win && g_press_btn_idx == i) &&
                                 point_in_rect(g_mouse_x, g_mouse_y, wx, wy, wd.w, wd.h);

            const uint32_t bg = pressed ? GUI_COLOR_BTN_PRESS
                              : inside  ? GUI_COLOR_BTN_HOVER
                                        : GUI_COLOR_BTN_BG;
            const uint32_t bd = pressed ? GUI_COLOR_ACCENT
                              : inside  ? GUI_COLOR_ACCENT
                                        : GUI_COLOR_BORDER_ACT;
            const uint32_t fg = wd.enabled ? (inside ? GUI_COLOR_ACCENT_LIGHT : GUI_COLOR_TEXT)
                                           : GUI_COLOR_TEXT_DIM;

            gfx_fill_rect(wx, wy, wd.w, wd.h, bg);
            gfx_draw_rect(wx, wy, wd.w, wd.h, bd);
            if (inside && !pressed) {
                gfx_draw_hline(wx + 1, wy + 1, wd.w - 2, GUI_COLOR_ACCENT_DIM);
            }

            const int tw = gfx_text_width(wd.text, wd.scale);
            const int th = gfx_text_height(wd.scale);
            const int tx = wx + (wd.w - tw) / 2;
            const int ty = wy + (wd.h - th) / 2 + (pressed ? 1 : 0);
            gfx_draw_text_clipped(tx, ty, wd.w - 8, wd.text, fg, wd.scale);
        }
    }

    gfx_reset_clip();
}

void draw_taskbar(void) {
    const int sw = gfx_width();
    const int sh = gfx_height();
    const int ty = sh - GUI_TASKBAR_H;
    const Window *active = gui_active_window();

    gfx_reset_clip();
    gfx_fill_rect(0, ty, sw, GUI_TASKBAR_H, GUI_COLOR_TASKBAR);
    gfx_draw_hline(0, ty, sw, GUI_COLOR_BORDER_INACT);

    // Left brand badge: crisp 2px accent bar + "SwanOS".
    gfx_fill_rect(12, ty + 10, 3, 14, GUI_COLOR_ACCENT);
    gfx_draw_text(22, ty + (GUI_TASKBAR_H - 8) / 2, "SwanOS", GUI_COLOR_TEXT, 1);
    gfx_draw_vline(86, ty + 7, GUI_TASKBAR_H - 14, GUI_COLOR_BORDER_INACT);

    // Clickable window pills.
    const int pill_w = taskbar_pill_width();
    const int pill_h = 22;
    const int pill_y = ty + (GUI_TASKBAR_H - pill_h) / 2;
    int px = 96;
    const int right_edge = sw - 176;

    for (int i = 0; i < g_win_count; ++i) {
        Window *w = g_windows[i];
        if (!w || px + pill_w > right_edge) {
            break;
        }
        const bool is_vis = w->visible && !w->minimized;
        const bool is_act = is_vis && (w == active);
        const bool hover  = point_in_rect(g_mouse_x, g_mouse_y, px, pill_y, pill_w, pill_h);

        const uint32_t bg = is_act ? GUI_COLOR_TITLE_ACTIVE
                          : hover  ? GUI_COLOR_BTN_HOVER
                          : is_vis ? GUI_COLOR_SURFACE
                                   : GUI_COLOR_TASKBAR;
        const uint32_t bd = is_act ? GUI_COLOR_BORDER_ACT
                          : is_vis ? GUI_COLOR_BORDER_INACT
                                   : 0x001D2433U;
        const uint32_t fg = is_act ? GUI_COLOR_TEXT
                          : is_vis ? GUI_COLOR_TEXT_MUTED
                                   : GUI_COLOR_TEXT_DIM;

        gfx_fill_rect(px, pill_y, pill_w, pill_h, bg);
        gfx_draw_rect(px, pill_y, pill_w, pill_h, bd);
        if (is_act) {
            gfx_draw_hline(px, pill_y, pill_w, GUI_COLOR_ACCENT);
            gfx_draw_hline(px, pill_y + pill_h - 1, pill_w, GUI_COLOR_ACCENT);
        }

        // Small status dot inside pill.
        const uint32_t dot = is_act ? GUI_COLOR_ACCENT
                           : is_vis ? GUI_COLOR_BORDER_ACT
                                    : GUI_COLOR_TEXT_DIM;
        if (is_vis) {
            gfx_fill_rect(px + 8, pill_y + (pill_h - 4) / 2, 4, 4, dot);
        } else {
            gfx_draw_rect(px + 8, pill_y + (pill_h - 4) / 2, 4, 4, dot);
        }

        gfx_draw_text_clipped(px + 18, pill_y + (pill_h - 8) / 2, pill_w - 24, w->title, fg, 1);
        px += pill_w + kTaskbarPillGap;
    }

    // Right status area: version + live HH:MM:SS uptime.
    const uint64_t total_s = pit_get_uptime_ms() / 1000ULL;
    const uint64_t hrs  = total_s / 3600ULL;
    const uint64_t mins = (total_s % 3600ULL) / 60ULL;
    const uint64_t secs = total_s % 60ULL;

    char clock_buf[24];
    fmt_copy(clock_buf, sizeof(clock_buf), "");
    fmt_append_u64_dec_pad(clock_buf, sizeof(clock_buf), hrs, 2, '0');
    fmt_append_char(clock_buf, sizeof(clock_buf), ':');
    fmt_append_u64_dec_pad(clock_buf, sizeof(clock_buf), mins, 2, '0');
    fmt_append_char(clock_buf, sizeof(clock_buf), ':');
    fmt_append_u64_dec_pad(clock_buf, sizeof(clock_buf), secs, 2, '0');

    const int clock_w = gfx_text_width(clock_buf, 1);
    const int clock_x = sw - 14 - clock_w;
    gfx_draw_text(clock_x, ty + (GUI_TASKBAR_H - 8) / 2, clock_buf, GUI_COLOR_TEXT, 1);

    const int sep_x = clock_x - 12;
    gfx_draw_vline(sep_x, ty + 8, GUI_TASKBAR_H - 16, GUI_COLOR_BORDER_INACT);

    char ver_buf[24];
    fmt_copy(ver_buf, sizeof(ver_buf), "v");
    fmt_append(ver_buf, sizeof(ver_buf), SWANOS_VERSION);
    const int ver_w = gfx_text_width(ver_buf, 1);
    gfx_draw_text(sep_x - 12 - ver_w, ty + (GUI_TASKBAR_H - 8) / 2, ver_buf, GUI_COLOR_TEXT_MUTED, 1);
}

Window *hit_test_window(int px, int py) {
    for (int i = g_win_count - 1; i >= 0; --i) {
        Window *w = g_windows[i];
        if (w && w->visible && !w->minimized &&
            point_in_rect(px, py, w->x, w->y, w->w, w->h)) {
            return w;
        }
    }
    return nullptr;
}

bool handle_taskbar_click(int px, int py) {
    const int sh = gfx_height();
    const int ty = sh - GUI_TASKBAR_H;
    if (py < ty) {
        return false;
    }
    const int pill_w = taskbar_pill_width();
    const int pill_h = 22;
    const int pill_y = ty + (GUI_TASKBAR_H - pill_h) / 2;
    int x = 96;
    const int right_edge = gfx_width() - 176;

    for (int i = 0; i < g_win_count; ++i) {
        Window *w = g_windows[i];
        if (!w || x + pill_w > right_edge) {
            break;
        }
        if (point_in_rect(px, py, x, pill_y, pill_w, pill_h)) {
            w->visible = true;
            w->minimized = false;
            gui_focus_window(w);
            gui_mark_dirty();
            return true;
        }
        x += pill_w + kTaskbarPillGap;
    }
    return true;
}

} // namespace

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

bool gui_init(void) {
    if (!gfx_init()) {
        g_active = false;
        return false;
    }

    g_win_count = 0;
    g_next_id = 1;
    g_drag_win = nullptr;
    g_press_close = nullptr;
    g_press_btn_win = nullptr;
    g_press_btn_idx = -1;
    g_has_last_key = false;

    mouse_state_t ms = {};
    mouse_get_state(&ms);
    g_mouse_x = clamp_int(ms.x, 0, gfx_width() - 1);
    g_mouse_y = clamp_int(ms.y, 0, gfx_height() - 1);
    g_mouse_buttons = ms.buttons;

    int wx, wy, ww, wh, sx, sy, sw, sh;
    compute_default_layout(&wx, &wy, &ww, &wh, &sx, &sy, &sw, &sh);

    g_status_win = gui_create_window("System Status", sx, sy, sw, sh, true);
    if (!g_status_win) {
        g_active = false;
        return false;
    }
    g_status_win->on_paint = on_status_paint;

    g_welcome_win = gui_create_window("Welcome", wx, wy, ww, wh, true);
    if (!g_welcome_win) {
        g_active = false;
        return false;
    }
    g_welcome_win->on_paint = on_welcome_paint;

    gui_add_label(g_welcome_win, 18, 14, "SwanOS Desktop", GUI_COLOR_TEXT, 2);
    gui_add_label(g_welcome_win, 18, 40, "Freestanding x86-64 window manager", GUI_COLOR_ACCENT_LIGHT, 1);
    gui_add_label(g_welcome_win, 18, 58, "Drag title bars. Type in Terminal.", GUI_COLOR_TEXT_MUTED, 1);
    gui_add_label(g_welcome_win, 18, 74, "Click taskbar pills or buttons below.", GUI_COLOR_TEXT_MUTED, 1);

    gui_add_button(g_welcome_win, 18,  114, 118, 32, "Terminal", on_welcome_launch,
                   const_cast<char *>("terminal"));
    gui_add_button(g_welcome_win, 150, 114, 118, 32, "Calc",     on_welcome_launch,
                   const_cast<char *>("calc"));
    gui_add_button(g_welcome_win, 282, 114, 118, 32, "Notes",    on_welcome_launch,
                   const_cast<char *>("notes"));

    gui_add_button(g_welcome_win, 18,  158, 118, 32, "Clock",    on_welcome_launch,
                   const_cast<char *>("clock"));
    gui_add_button(g_welcome_win, 150, 158, 118, 32, "Status",   on_welcome_launch,
                   const_cast<char *>("status"));
    gui_add_button(g_welcome_win, 282, 158, 118, 32, "Reset",    on_welcome_reset);

    apps_init();
    g_active = true;
    g_dirty = true;
    g_last_tick = pit_get_ticks();
    return true;
}

extern "C" int gui_is_active(void) {
    return g_active ? 1 : 0;
}

void gui_mark_dirty(void) {
    g_dirty = true;
}

Window *gui_create_window(const char *title, int x, int y, int w, int h, bool closable) {
    if (g_win_count >= GUI_MAX_WINDOWS) {
        return nullptr;
    }
    if (w < 80) w = 80;
    if (h < GUI_TITLE_H + 24) h = GUI_TITLE_H + 24;

    Window *win = new Window();
    if (!win) {
        return nullptr;
    }
    win->id = g_next_id++;
    win->x = x;
    win->y = y;
    win->w = w;
    win->h = h;
    fmt_copy(win->title, sizeof(win->title), title ? title : "Window");
    win->visible = true;
    win->closable = closable;
    win->minimized = false;
    win->widget_count = 0;
    for (int i = 0; i < GUI_MAX_WIDGETS; ++i) {
        win->widgets[i].kind = WIDGET_NONE;
        win->widgets[i].on_click = nullptr;
        win->widgets[i].user_data = nullptr;
        win->widgets[i].enabled = false;
    }
    win->on_paint = nullptr;
    win->on_key = nullptr;
    win->on_mouse = nullptr;
    win->user_data = nullptr;

    clamp_window_pos(win);
    g_windows[g_win_count++] = win;
    g_dirty = true;
    return win;
}

void gui_focus_window(Window *win) {
    if (!win) {
        return;
    }
    const int idx = find_window_index(win);
    if (idx < 0 || idx == g_win_count - 1) {
        return;
    }
    for (int i = idx; i < g_win_count - 1; ++i) {
        g_windows[i] = g_windows[i + 1];
    }
    g_windows[g_win_count - 1] = win;
    g_dirty = true;
}

void gui_show_window(Window *win) {
    if (!win) {
        return;
    }
    win->visible = true;
    win->minimized = false;
    g_dirty = true;
}

void gui_hide_window(Window *win) {
    if (!win) {
        return;
    }
    win->visible = false;
    if (g_drag_win == win) {
        g_drag_win = nullptr;
    }
    if (g_press_close == win) {
        g_press_close = nullptr;
    }
    if (g_press_btn_win == win) {
        g_press_btn_win = nullptr;
        g_press_btn_idx = -1;
    }
    g_dirty = true;
}

void gui_launch_or_focus(Window *win) {
    if (!win) {
        return;
    }
    gui_show_window(win);
    gui_focus_window(win);
}

Window *gui_find_window(const char *title) {
    if (!title) {
        return nullptr;
    }
    for (int i = 0; i < g_win_count; ++i) {
        Window *w = g_windows[i];
        if (!w) {
            continue;
        }
        const char *a = w->title;
        const char *b = title;
        while (*a && *b && *a == *b) {
            ++a;
            ++b;
        }
        if (*a == '\0' && *b == '\0') {
            return w;
        }
    }
    return nullptr;
}

Window *gui_active_window(void) {
    for (int i = g_win_count - 1; i >= 0; --i) {
        Window *w = g_windows[i];
        if (w && w->visible && !w->minimized) {
            return w;
        }
    }
    return nullptr;
}

Widget *gui_add_label(Window *win, int x, int y, const char *text, uint32_t color, int scale) {
    if (!win || win->widget_count >= GUI_MAX_WIDGETS) {
        return nullptr;
    }
    Widget &wd = win->widgets[win->widget_count++];
    wd.kind = WIDGET_LABEL;
    wd.x = x;
    wd.y = y;
    wd.w = 0;
    wd.h = 0;
    fmt_copy(wd.text, sizeof(wd.text), text ? text : "");
    wd.color = color;
    wd.scale = (scale >= 1) ? scale : 1;
    wd.on_click = nullptr;
    wd.user_data = nullptr;
    wd.enabled = true;
    g_dirty = true;
    return &wd;
}

Widget *gui_add_button(Window *win, int x, int y, int w, int h, const char *label,
                       void (*on_click)(Window *win, void *user_data),
                       void *user_data) {
    if (!win || win->widget_count >= GUI_MAX_WIDGETS) {
        return nullptr;
    }
    Widget &wd = win->widgets[win->widget_count++];
    wd.kind = WIDGET_BUTTON;
    wd.x = x;
    wd.y = y;
    wd.w = (w > 16) ? w : 16;
    wd.h = (h > 16) ? h : 16;
    fmt_copy(wd.text, sizeof(wd.text), label ? label : "");
    wd.color = GUI_COLOR_TEXT;
    wd.scale = 1;
    wd.on_click = on_click;
    wd.user_data = user_data;
    wd.enabled = true;
    g_dirty = true;
    return &wd;
}

void gui_set_widget_text(Widget *widget, const char *text) {
    if (!widget) {
        return;
    }
    fmt_copy(widget->text, sizeof(widget->text), text ? text : "");
    g_dirty = true;
}

void gui_on_key(const key_event_t *ev) {
    if (!g_active || !ev) {
        return;
    }
    if (ev->pressed) {
        g_has_last_key = true;
        g_last_key = *ev;
        g_dirty = true;
    }
    Window *active = gui_active_window();
    if (active && active->on_key) {
        active->on_key(active, ev);
    }
}

void gui_on_mouse(int x, int y, uint8_t buttons) {
    if (!g_active) {
        return;
    }
    const uint8_t prev = g_mouse_buttons;
    g_mouse_x = clamp_int(x, 0, gfx_width() - 1);
    g_mouse_y = clamp_int(y, 0, gfx_height() - 1);
    g_mouse_buttons = buttons;
    g_dirty = true;

    const bool left_down = (buttons & MOUSE_BTN_LEFT) != 0;
    const bool prev_left = (prev & MOUSE_BTN_LEFT) != 0;
    const bool pressed   = left_down && !prev_left;
    const bool released  = !left_down && prev_left;

    // Continue dragging title bar if active.
    if (g_drag_win && left_down) {
        g_drag_win->x = g_mouse_x - g_drag_off_x;
        g_drag_win->y = g_mouse_y - g_drag_off_y;
        clamp_window_pos(g_drag_win);
        return;
    }

    if (pressed) {
        // 1. Taskbar pill hit test first.
        if (handle_taskbar_click(g_mouse_x, g_mouse_y)) {
            return;
        }

        // 2. Hit test windows top-to-bottom.
        Window *hit = hit_test_window(g_mouse_x, g_mouse_y);
        if (!hit) {
            return;
        }
        gui_focus_window(hit);

        // Close button hit test.
        if (hit->closable) {
            int bx, by, bw, bh;
            close_btn_rect(hit, &bx, &by, &bw, &bh);
            if (point_in_rect(g_mouse_x, g_mouse_y, bx, by, bw, bh)) {
                g_press_close = hit;
                return;
            }
        }

        // Title bar drag hit test.
        if (g_mouse_y < hit->y + GUI_TITLE_H) {
            g_drag_win = hit;
            g_drag_off_x = g_mouse_x - hit->x;
            g_drag_off_y = g_mouse_y - hit->y;
            return;
        }

        // Client area: check child buttons and forward to on_mouse.
        const ClientRect cr = window_client_rect(hit);
        const int lx = g_mouse_x - cr.x;
        const int ly = g_mouse_y - cr.y;
        if (point_in_rect(lx, ly, 0, 0, cr.w, cr.h)) {
            for (int i = 0; i < hit->widget_count; ++i) {
                const Widget &wd = hit->widgets[i];
                if (wd.kind == WIDGET_BUTTON && wd.enabled &&
                    point_in_rect(lx, ly, wd.x, wd.y, wd.w, wd.h)) {
                    g_press_btn_win = hit;
                    g_press_btn_idx = i;
                    break;
                }
            }
            if (hit->on_mouse) {
                hit->on_mouse(hit, lx, ly, buttons, prev);
            }
        }
        return;
    }

    if (released) {
        g_drag_win = nullptr;

        if (g_press_close) {
            Window *cw = g_press_close;
            g_press_close = nullptr;
            int bx, by, bw, bh;
            close_btn_rect(cw, &bx, &by, &bw, &bh);
            if (point_in_rect(g_mouse_x, g_mouse_y, bx, by, bw, bh)) {
                gui_hide_window(cw);
            }
            return;
        }

        if (g_press_btn_win && g_press_btn_idx >= 0) {
            Window *bw = g_press_btn_win;
            const int bi = g_press_btn_idx;
            g_press_btn_win = nullptr;
            g_press_btn_idx = -1;
            const ClientRect cr = window_client_rect(bw);
            const int lx = g_mouse_x - cr.x;
            const int ly = g_mouse_y - cr.y;
            if (bi < bw->widget_count) {
                const Widget &wd = bw->widgets[bi];
                if (wd.kind == WIDGET_BUTTON && wd.enabled && wd.on_click &&
                    point_in_rect(lx, ly, wd.x, wd.y, wd.w, wd.h)) {
                    wd.on_click(bw, wd.user_data);
                }
            }
            if (bw->on_mouse && point_in_rect(lx, ly, 0, 0, cr.w, cr.h)) {
                bw->on_mouse(bw, lx, ly, buttons, prev);
            }
            return;
        }
    }

    // Forward general mouse move / other buttons to topmost hit window client area.
    Window *hit = hit_test_window(g_mouse_x, g_mouse_y);
    if (hit && hit->on_mouse) {
        const ClientRect cr = window_client_rect(hit);
        const int lx = g_mouse_x - cr.x;
        const int ly = g_mouse_y - cr.y;
        if (point_in_rect(lx, ly, 0, 0, cr.w, cr.h)) {
            hit->on_mouse(hit, lx, ly, buttons, prev);
        }
    }
}

void gui_render(void) {
    if (!g_active) {
        return;
    }
    const uint64_t ticks = pit_get_ticks();
    if (!g_dirty && ticks == g_last_tick) {
        return;
    }
    g_last_tick = ticks;
    g_dirty = false;

    draw_desktop();

    const Window *active = gui_active_window();
    for (int i = 0; i < g_win_count; ++i) {
        Window *w = g_windows[i];
        if (w && w->visible && !w->minimized) {
            draw_window(w, w == active);
        }
    }

    draw_taskbar();
    gfx_draw_cursor(g_mouse_x, g_mouse_y);
    gfx_present();
}
