#include "apps/apps.h"
#include "arch/irq.h"
#include "gui/gfx.h"
#include "mm/heap.h"

namespace {

constexpr uint32_t kNotesBg     = 0x000F131BU;
constexpr int      kWinW        = 440;
constexpr int      kWinH        = 286;
constexpr int      kMaxChars    = 2048;
constexpr int      kCharAdv     = 9;   // font_8x8 scale=1 + 1px gap
constexpr int      kLineH       = 12;
constexpr int      kStatusH     = 26;
constexpr int      kPadOuter    = 8;
constexpr int      kPadInner    = 6;

struct NotesState {
    char buf[kMaxChars + 1];
    int  len;
    int  cursor;
    int  scroll_row;
    int  scroll_col;
};

Window     *g_notes_win = nullptr;
NotesState *g_notes     = nullptr;

void notes_cursor_line_col(int pos, int *out_line, int *out_col) {
    int line = 0;
    int col = 0;
    for (int i = 0; i < pos && i < g_notes->len; ++i) {
        if (g_notes->buf[i] == '\n') {
            ++line;
            col = 0;
        } else {
            ++col;
        }
    }
    *out_line = line;
    *out_col = col;
}

int notes_line_start(int pos) {
    while (pos > 0 && g_notes->buf[pos - 1] != '\n') {
        --pos;
    }
    return pos;
}

int notes_line_end(int pos) {
    while (pos < g_notes->len && g_notes->buf[pos] != '\n') {
        ++pos;
    }
    return pos;
}

void notes_ensure_visible(int vis_rows, int vis_cols) {
    if (vis_rows < 1) vis_rows = 1;
    if (vis_cols < 1) vis_cols = 1;

    int line = 0;
    int col = 0;
    notes_cursor_line_col(g_notes->cursor, &line, &col);

    if (line < g_notes->scroll_row) {
        g_notes->scroll_row = line;
    } else if (line >= g_notes->scroll_row + vis_rows) {
        g_notes->scroll_row = line - vis_rows + 1;
    }

    if (col < g_notes->scroll_col) {
        g_notes->scroll_col = col;
    } else if (col >= g_notes->scroll_col + vis_cols) {
        g_notes->scroll_col = col - vis_cols + 1;
    }
}

void notes_insert_char(char ch) {
    if (!g_notes || g_notes->len >= kMaxChars) {
        return;
    }
    for (int i = g_notes->len; i > g_notes->cursor; --i) {
        g_notes->buf[i] = g_notes->buf[i - 1];
    }
    g_notes->buf[g_notes->cursor++] = ch;
    g_notes->buf[++g_notes->len] = '\0';
}

void notes_delete_at(int idx) {
    if (!g_notes || idx < 0 || idx >= g_notes->len) {
        return;
    }
    for (int i = idx; i < g_notes->len - 1; ++i) {
        g_notes->buf[i] = g_notes->buf[i + 1];
    }
    g_notes->buf[--g_notes->len] = '\0';
}

void notes_move_vertical(int delta) {
    int cur_line = 0;
    int cur_col = 0;
    notes_cursor_line_col(g_notes->cursor, &cur_line, &cur_col);

    if (delta < 0) {
        if (cur_line == 0) {
            return;
        }
        const int ls = notes_line_start(g_notes->cursor);
        const int prev_end = ls - 1;
        const int prev_start = notes_line_start(prev_end);
        const int prev_len = prev_end - prev_start;
        g_notes->cursor = prev_start + ((cur_col < prev_len) ? cur_col : prev_len);
    } else {
        const int le = notes_line_end(g_notes->cursor);
        if (le >= g_notes->len) {
            return;
        }
        const int next_start = le + 1;
        const int next_end = notes_line_end(next_start);
        const int next_len = next_end - next_start;
        g_notes->cursor = next_start + ((cur_col < next_len) ? cur_col : next_len);
    }
}

void notes_view_metrics(int cw, int ch, int *vis_rows, int *vis_cols) {
    const int edit_w = cw - kPadOuter * 2 - kPadInner * 2;
    const int edit_h = ch - kPadOuter - kStatusH - kPadInner * 2;
    *vis_cols = (edit_w > 0) ? (edit_w / kCharAdv) : 1;
    *vis_rows = (edit_h > 0) ? (edit_h / kLineH) : 1;
    if (*vis_cols < 1) *vis_cols = 1;
    if (*vis_rows < 1) *vis_rows = 1;
}

void on_notes_paint(Window *win, int cx, int cy, int cw, int ch) {
    if (!g_notes) {
        return;
    }

    const int bx = cx + kPadOuter;
    const int by = cy + kPadOuter;
    const int bw = cw - kPadOuter * 2;
    const int bh = ch - kPadOuter - kStatusH;
    if (bw <= 16 || bh <= 16) {
        return;
    }

    gfx_fill_rect(bx, by, bw, bh, kNotesBg);
    gfx_draw_rect(bx, by, bw, bh, GUI_COLOR_BORDER_INACT);

    const int tx = bx + kPadInner;
    const int ty = by + kPadInner;
    const int tw = bw - kPadInner * 2;
    const int th = bh - kPadInner * 2;
    int vis_rows = 1;
    int vis_cols = 1;
    notes_view_metrics(cw, ch, &vis_rows, &vis_cols);
    notes_ensure_visible(vis_rows, vis_cols);

    const GfxRect saved = gfx_get_clip();
    gfx_intersect_clip(tx, ty, tw, th);

    int row = 0;
    int col = 0;
    int cur_line = 0;
    int cur_col = 0;
    notes_cursor_line_col(g_notes->cursor, &cur_line, &cur_col);

    for (int i = 0; i < g_notes->len; ++i) {
        const char ch_val = g_notes->buf[i];
        if (ch_val == '\n') {
            ++row;
            col = 0;
            if (row >= g_notes->scroll_row + vis_rows) {
                break;
            }
            continue;
        }
        if (row >= g_notes->scroll_row && row < g_notes->scroll_row + vis_rows &&
            col >= g_notes->scroll_col && col < g_notes->scroll_col + vis_cols) {
            const int px = tx + (col - g_notes->scroll_col) * kCharAdv;
            const int py = ty + (row - g_notes->scroll_row) * kLineH;
            gfx_draw_char(px, py, ch_val, GUI_COLOR_TEXT, 1);
        }
        ++col;
    }

    // Blinking vertical caret when focused.
    const bool focused = (gui_active_window() == win);
    const bool blink_on = ((pit_get_ticks() / 50ULL) & 1ULL) == 0ULL;
    if (focused && blink_on &&
        cur_line >= g_notes->scroll_row && cur_line < g_notes->scroll_row + vis_rows &&
        cur_col >= g_notes->scroll_col && cur_col <= g_notes->scroll_col + vis_cols) {
        const int px = tx + (cur_col - g_notes->scroll_col) * kCharAdv;
        const int py = ty + (cur_line - g_notes->scroll_row) * kLineH;
        gfx_fill_rect(px, py, 2, 10, GUI_COLOR_ACCENT);
    }

    gfx_set_clip(saved.x, saved.y, saved.w, saved.h);

    // Compact bottom status strip.
    const int sy = cy + ch - kStatusH;
    gfx_fill_rect(cx, sy, cw, kStatusH, GUI_COLOR_SURFACE_ALT);
    gfx_draw_hline(cx, sy, cw, GUI_COLOR_BORDER_INACT);

    char left_buf[48];
    fmt_copy(left_buf, sizeof(left_buf), "Ln ");
    fmt_append_u64_dec(left_buf, sizeof(left_buf), static_cast<uint64_t>(cur_line + 1));
    fmt_append(left_buf, sizeof(left_buf), "  Col ");
    fmt_append_u64_dec(left_buf, sizeof(left_buf), static_cast<uint64_t>(cur_col + 1));
    gfx_draw_text(cx + 12, sy + (kStatusH - 8) / 2, left_buf, GUI_COLOR_TEXT_MUTED, 1);

    char right_buf[32];
    fmt_u64_dec(right_buf, sizeof(right_buf), static_cast<uint64_t>(g_notes->len));
    fmt_append(right_buf, sizeof(right_buf), " / ");
    fmt_append_u64_dec(right_buf, sizeof(right_buf), static_cast<uint64_t>(kMaxChars));
    const int rw = gfx_text_width(right_buf, 1);
    gfx_draw_text(cx + cw - 12 - rw, sy + (kStatusH - 8) / 2, right_buf, GUI_COLOR_TEXT_DIM, 1);
}

void on_notes_key(Window *win, const key_event_t *ev) {
    if (!g_notes || !ev || !ev->pressed) {
        return;
    }

    switch (ev->key) {
    case KEY_LEFT:
        if (g_notes->cursor > 0) --g_notes->cursor;
        break;
    case KEY_RIGHT:
        if (g_notes->cursor < g_notes->len) ++g_notes->cursor;
        break;
    case KEY_UP:
        notes_move_vertical(-1);
        break;
    case KEY_DOWN:
        notes_move_vertical(1);
        break;
    case KEY_HOME:
        g_notes->cursor = notes_line_start(g_notes->cursor);
        break;
    case KEY_END:
        g_notes->cursor = notes_line_end(g_notes->cursor);
        break;
    case KEY_DELETE:
        if (g_notes->cursor < g_notes->len) {
            notes_delete_at(g_notes->cursor);
        }
        break;
    default:
        if (ev->ascii == '\b') {
            if (g_notes->cursor > 0) {
                notes_delete_at(--g_notes->cursor);
            }
        } else if (ev->ascii == '\n') {
            notes_insert_char('\n');
        } else if (ev->ascii == '\t') {
            notes_insert_char(' ');
            notes_insert_char(' ');
        } else if (ev->ascii >= 0x20 && ev->ascii <= 0x7E) {
            notes_insert_char(ev->ascii);
        } else {
            return;
        }
        break;
    }

    int vis_rows = 1;
    int vis_cols = 1;
    notes_view_metrics(win->w - 2, win->h - GUI_TITLE_H - 1, &vis_rows, &vis_cols);
    notes_ensure_visible(vis_rows, vis_cols);
    gui_mark_dirty();
}

} // namespace

Window *app_notes_create(void) {
    if (g_notes_win) {
        return g_notes_win;
    }
    if (!g_notes) {
        g_notes = new NotesState();
        if (!g_notes) {
            return nullptr;
        }
        static constexpr char kSeed[] = "SwanOS Notes\nIn-memory scratchpad.";
        g_notes->len = static_cast<int>(fmt_copy(g_notes->buf, sizeof(g_notes->buf), kSeed));
        g_notes->cursor = g_notes->len;
        g_notes->scroll_row = 0;
        g_notes->scroll_col = 0;
    }

    g_notes_win = gui_create_window("Notes", 420, 210, kWinW, kWinH, true);
    if (!g_notes_win) {
        return nullptr;
    }
    g_notes_win->on_paint = on_notes_paint;
    g_notes_win->on_key = on_notes_key;
    gui_hide_window(g_notes_win);
    return g_notes_win;
}
