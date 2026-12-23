#include "apps/apps.h"
#include "arch/irq.h"
#include "fs/vfs.h"
#include "gui/gfx.h"
#include "mm/heap.h"

extern "C" void *memcpy(void *dst, const void *src, size_t count);
extern "C" void *memset(void *dst, int value, size_t count);

namespace {

constexpr uint32_t kNotesBg     = 0x000F131BU;
constexpr int      kWinW        = 480;
constexpr int      kWinH        = 320;
constexpr int      kMaxChars    = 4096;
constexpr int      kCharAdv     = 9;
constexpr int      kLineH       = 12;
constexpr int      kToolbarH    = 30;
constexpr int      kStatusH     = 26;
constexpr int      kPadOuter    = 8;
constexpr int      kPadInner    = 6;

enum PromptMode : uint8_t {
    PROMPT_NONE = 0,
    PROMPT_OPEN = 1,
    PROMPT_SAVE = 2,
};

struct NotesState {
    char       buf[kMaxChars + 1];
    int        len;
    int        cursor;
    int        scroll_row;
    int        scroll_col;
    bool       dirty;
    char       path[VFS_PATH_MAX];
    char       status[48];
    PromptMode prompt_mode;
    char       prompt_buf[VFS_PATH_MAX];
    int        prompt_len;
};

Window     *g_notes_win = nullptr;
NotesState *g_notes     = nullptr;

void notes_update_title(void) {
    if (!g_notes_win || !g_notes) return;
    if (g_notes->path[0]) {
        fmt_copy(g_notes_win->title, sizeof(g_notes_win->title), "Notes - ");
        fmt_append(g_notes_win->title, sizeof(g_notes_win->title), g_notes->path);
    } else {
        fmt_copy(g_notes_win->title, sizeof(g_notes_win->title), "Notes");
    }
    if (g_notes->dirty) {
        fmt_append(g_notes_win->title, sizeof(g_notes_win->title), " *");
    }
}

void notes_load_path(const char *path) {
    if (!g_notes || !path || path[0] == '\0') return;
    void *data = nullptr;
    uint64_t size = 0ULL;
    int rc = vfs_read_all(path, &data, &size, static_cast<uint64_t>(kMaxChars));
    if (rc != VFS_OK) {
        fmt_copy(g_notes->status, sizeof(g_notes->status), "Open failed: ");
        fmt_append(g_notes->status, sizeof(g_notes->status), vfs_strerror(rc));
        gui_mark_dirty();
        return;
    }
    char norm[VFS_PATH_MAX];
    if (vfs_format_full_path(path, norm, sizeof(norm)) == VFS_OK) {
        fmt_copy(g_notes->path, sizeof(g_notes->path), norm);
    } else {
        fmt_copy(g_notes->path, sizeof(g_notes->path), path);
    }
    size_t copy_n = (size <= static_cast<uint64_t>(kMaxChars))
                        ? static_cast<size_t>(size) : static_cast<size_t>(kMaxChars);
    memcpy(g_notes->buf, data, copy_n);
    g_notes->buf[copy_n] = '\0';
    kfree(data);

    g_notes->len = static_cast<int>(copy_n);
    g_notes->cursor = 0;
    g_notes->scroll_row = 0;
    g_notes->scroll_col = 0;
    g_notes->dirty = false;
    fmt_copy(g_notes->status, sizeof(g_notes->status), "Loaded");
    notes_update_title();
    gui_mark_dirty();
}

void notes_save_path(const char *path) {
    if (!g_notes || !path || path[0] == '\0') return;
    int rc = vfs_write_all(path, g_notes->buf, static_cast<uint64_t>(g_notes->len));
    if (rc != VFS_OK) {
        fmt_copy(g_notes->status, sizeof(g_notes->status), "Save failed: ");
        fmt_append(g_notes->status, sizeof(g_notes->status), vfs_strerror(rc));
        gui_mark_dirty();
        return;
    }
    char norm[VFS_PATH_MAX];
    if (vfs_format_full_path(path, norm, sizeof(norm)) == VFS_OK) {
        fmt_copy(g_notes->path, sizeof(g_notes->path), norm);
    } else {
        fmt_copy(g_notes->path, sizeof(g_notes->path), path);
    }
    g_notes->dirty = false;
    fmt_copy(g_notes->status, sizeof(g_notes->status), "Saved OK");
    notes_update_title();
    gui_mark_dirty();
}

void notes_new_doc(void) {
    if (!g_notes) return;
    g_notes->buf[0] = '\0';
    g_notes->len = 0;
    g_notes->cursor = 0;
    g_notes->scroll_row = 0;
    g_notes->scroll_col = 0;
    g_notes->path[0] = '\0';
    g_notes->dirty = false;
    g_notes->prompt_mode = PROMPT_NONE;
    fmt_copy(g_notes->status, sizeof(g_notes->status), "New document");
    notes_update_title();
    gui_mark_dirty();
}

void notes_start_prompt(PromptMode mode) {
    if (!g_notes) return;
    g_notes->prompt_mode = mode;
    if (g_notes->path[0]) {
        fmt_copy(g_notes->prompt_buf, sizeof(g_notes->prompt_buf), g_notes->path);
    } else {
        fmt_copy(g_notes->prompt_buf, sizeof(g_notes->prompt_buf), "C:\\NOTES.TXT");
    }
    g_notes->prompt_len = static_cast<int>(fmt_len(g_notes->prompt_buf));
    gui_mark_dirty();
}

void notes_cursor_line_col(int pos, int *out_line, int *out_col) {
    int line = 0, col = 0;
    for (int i = 0; i < pos && i < g_notes->len; ++i) {
        if (g_notes->buf[i] == '\n') { ++line; col = 0; }
        else ++col;
    }
    *out_line = line;
    *out_col = col;
}

int notes_line_start(int pos) {
    while (pos > 0 && g_notes->buf[pos - 1] != '\n') --pos;
    return pos;
}

int notes_line_end(int pos) {
    while (pos < g_notes->len && g_notes->buf[pos] != '\n') ++pos;
    return pos;
}

void notes_ensure_visible(int vis_rows, int vis_cols) {
    if (vis_rows < 1) vis_rows = 1;
    if (vis_cols < 1) vis_cols = 1;
    int line = 0, col = 0;
    notes_cursor_line_col(g_notes->cursor, &line, &col);
    if (line < g_notes->scroll_row) g_notes->scroll_row = line;
    else if (line >= g_notes->scroll_row + vis_rows) g_notes->scroll_row = line - vis_rows + 1;
    if (col < g_notes->scroll_col) g_notes->scroll_col = col;
    else if (col >= g_notes->scroll_col + vis_cols) g_notes->scroll_col = col - vis_cols + 1;
}

void notes_insert_char(char ch) {
    if (!g_notes || g_notes->len >= kMaxChars) return;
    for (int i = g_notes->len; i > g_notes->cursor; --i) g_notes->buf[i] = g_notes->buf[i - 1];
    g_notes->buf[g_notes->cursor++] = ch;
    g_notes->buf[++g_notes->len] = '\0';
    g_notes->dirty = true;
    notes_update_title();
}

void notes_delete_at(int idx) {
    if (!g_notes || idx < 0 || idx >= g_notes->len) return;
    for (int i = idx; i < g_notes->len - 1; ++i) g_notes->buf[i] = g_notes->buf[i + 1];
    g_notes->buf[--g_notes->len] = '\0';
    g_notes->dirty = true;
    notes_update_title();
}

void notes_move_vertical(int delta) {
    int cur_line = 0, cur_col = 0;
    notes_cursor_line_col(g_notes->cursor, &cur_line, &cur_col);
    if (delta < 0) {
        if (cur_line == 0) return;
        int ls = notes_line_start(g_notes->cursor);
        int pe = ls - 1;
        int ps = notes_line_start(pe);
        int plen = pe - ps;
        g_notes->cursor = ps + ((cur_col < plen) ? cur_col : plen);
    } else {
        int le = notes_line_end(g_notes->cursor);
        if (le >= g_notes->len) return;
        int ns = le + 1;
        int ne = notes_line_end(ns);
        int nlen = ne - ns;
        g_notes->cursor = ns + ((cur_col < nlen) ? cur_col : nlen);
    }
}

void notes_view_metrics(int cw, int ch, int *vis_rows, int *vis_cols) {
    int edit_w = cw - kPadOuter * 2 - kPadInner * 2;
    int edit_h = ch - kToolbarH - kPadOuter - kStatusH - kPadInner * 2;
    *vis_cols = (edit_w > 0) ? (edit_w / kCharAdv) : 1;
    *vis_rows = (edit_h > 0) ? (edit_h / kLineH) : 1;
    if (*vis_cols < 1) *vis_cols = 1;
    if (*vis_rows < 1) *vis_rows = 1;
}

void on_btn_new(Window *, void *)  { notes_new_doc(); }
void on_btn_open(Window *, void *) { notes_start_prompt(PROMPT_OPEN); }
void on_btn_save(Window *, void *) {
    if (g_notes && g_notes->path[0]) {
        notes_save_path(g_notes->path);
    } else {
        notes_start_prompt(PROMPT_SAVE);
    }
}

void on_notes_paint(Window *win, int cx, int cy, int cw, int ch) {
    if (!g_notes) return;

    /* Toolbar backdrop + divider. */
    gfx_fill_rect(cx, cy, cw, kToolbarH, GUI_COLOR_SURFACE_ALT);
    gfx_draw_hline(cx, cy + kToolbarH - 1, cw, GUI_COLOR_BORDER_INACT);

    /* Inline Open/Save path bar when active. */
    if (g_notes->prompt_mode != PROMPT_NONE) {
        const char *lbl = (g_notes->prompt_mode == PROMPT_OPEN) ? "Open:" : "Save:";
        gfx_draw_text(cx + 190, cy + 11, lbl, GUI_COLOR_ACCENT_LIGHT, 1);
        int px = cx + 238;
        int pw = cw - 246;
        if (pw > 30) {
            gfx_fill_rect(px, cy + 5, pw, 20, kNotesBg);
            gfx_draw_rect(px, cy + 5, pw, 20, GUI_COLOR_ACCENT);
            gfx_draw_text_clipped(px + 4, cy + 11, pw - 8, g_notes->prompt_buf, GUI_COLOR_TEXT, 1);
        }
    }

    const int bx = cx + kPadOuter;
    const int by = cy + kToolbarH + kPadOuter;
    const int bw = cw - kPadOuter * 2;
    const int bh = ch - kToolbarH - kPadOuter - kStatusH;
    if (bw <= 16 || bh <= 16) return;

    gfx_fill_rect(bx, by, bw, bh, kNotesBg);
    gfx_draw_rect(bx, by, bw, bh, GUI_COLOR_BORDER_INACT);

    const int tx = bx + kPadInner;
    const int ty = by + kPadInner;
    const int tw = bw - kPadInner * 2;
    const int th = bh - kPadInner * 2;
    int vis_rows = 1, vis_cols = 1;
    notes_view_metrics(cw, ch, &vis_rows, &vis_cols);
    notes_ensure_visible(vis_rows, vis_cols);

    const GfxRect saved = gfx_get_clip();
    gfx_intersect_clip(tx, ty, tw, th);

    int row = 0, col = 0, cur_line = 0, cur_col = 0;
    notes_cursor_line_col(g_notes->cursor, &cur_line, &cur_col);
    for (int i = 0; i < g_notes->len; ++i) {
        char ch_val = g_notes->buf[i];
        if (ch_val == '\r') continue;
        if (ch_val == '\n') {
            ++row; col = 0;
            if (row >= g_notes->scroll_row + vis_rows) break;
            continue;
        }
        if (row >= g_notes->scroll_row && row < g_notes->scroll_row + vis_rows &&
            col >= g_notes->scroll_col && col < g_notes->scroll_col + vis_cols) {
            gfx_draw_char(tx + (col - g_notes->scroll_col) * kCharAdv,
                          ty + (row - g_notes->scroll_row) * kLineH,
                          ch_val, GUI_COLOR_TEXT, 1);
        }
        ++col;
    }

    const bool focused = (gui_active_window() == win) && (g_notes->prompt_mode == PROMPT_NONE);
    const bool blink_on = ((pit_get_ticks() / 50ULL) & 1ULL) == 0ULL;
    if (focused && blink_on &&
        cur_line >= g_notes->scroll_row && cur_line < g_notes->scroll_row + vis_rows &&
        cur_col >= g_notes->scroll_col && cur_col <= g_notes->scroll_col + vis_cols) {
        gfx_fill_rect(tx + (cur_col - g_notes->scroll_col) * kCharAdv,
                      ty + (cur_line - g_notes->scroll_row) * kLineH,
                      2, 10, GUI_COLOR_ACCENT);
    }

    gfx_set_clip(saved.x, saved.y, saved.w, saved.h);

    const int sy = cy + ch - kStatusH;
    gfx_fill_rect(cx, sy, cw, kStatusH, GUI_COLOR_SURFACE_ALT);
    gfx_draw_hline(cx, sy, cw, GUI_COLOR_BORDER_INACT);

    char left_buf[64];
    fmt_copy(left_buf, sizeof(left_buf), "Ln ");
    fmt_append_u64_dec(left_buf, sizeof(left_buf), static_cast<uint64_t>(cur_line + 1));
    fmt_append(left_buf, sizeof(left_buf), " Col ");
    fmt_append_u64_dec(left_buf, sizeof(left_buf), static_cast<uint64_t>(cur_col + 1));
    if (g_notes->status[0]) {
        fmt_append(left_buf, sizeof(left_buf), "  |  ");
        fmt_append(left_buf, sizeof(left_buf), g_notes->status);
    }
    gfx_draw_text_clipped(cx + 12, sy + (kStatusH - 8) / 2, cw - 120, left_buf, GUI_COLOR_TEXT_MUTED, 1);

    char right_buf[32];
    fmt_u64_dec(right_buf, sizeof(right_buf), static_cast<uint64_t>(g_notes->len));
    fmt_append(right_buf, sizeof(right_buf), " / ");
    fmt_append_u64_dec(right_buf, sizeof(right_buf), static_cast<uint64_t>(kMaxChars));
    int rw = gfx_text_width(right_buf, 1);
    gfx_draw_text(cx + cw - 12 - rw, sy + (kStatusH - 8) / 2, right_buf, GUI_COLOR_TEXT_DIM, 1);
}

void on_notes_key(Window *win, const key_event_t *ev) {
    if (!g_notes || !ev || !ev->pressed) return;

    /* Handle inline Open/Save path bar input. */
    if (g_notes->prompt_mode != PROMPT_NONE) {
        if (ev->key == 0x01U || ev->ascii == 27) { /* ESC */
            g_notes->prompt_mode = PROMPT_NONE;
            gui_mark_dirty();
            return;
        }
        if (ev->ascii == '\n') {
            PromptMode m = g_notes->prompt_mode;
            g_notes->prompt_mode = PROMPT_NONE;
            if (m == PROMPT_OPEN) notes_load_path(g_notes->prompt_buf);
            else notes_save_path(g_notes->prompt_buf);
            return;
        }
        if (ev->ascii == '\b') {
            if (g_notes->prompt_len > 0) g_notes->prompt_buf[--g_notes->prompt_len] = '\0';
            gui_mark_dirty();
            return;
        }
        if (ev->ascii >= 0x20 && ev->ascii <= 0x7E && g_notes->prompt_len + 1 < VFS_PATH_MAX) {
            g_notes->prompt_buf[g_notes->prompt_len++] = ev->ascii;
            g_notes->prompt_buf[g_notes->prompt_len] = '\0';
            gui_mark_dirty();
        }
        return;
    }

    /* Ctrl+S / Ctrl+O shortcuts. */
    if ((ev->modifiers & KEY_MOD_CTRL) != 0U) {
        if (ev->ascii == 's' || ev->ascii == 'S' || ev->ascii == 19) {
            on_btn_save(win, nullptr);
            return;
        }
        if (ev->ascii == 'o' || ev->ascii == 'O' || ev->ascii == 15) {
            on_btn_open(win, nullptr);
            return;
        }
        return;
    }

    switch (ev->key) {
    case KEY_LEFT:   if (g_notes->cursor > 0) --g_notes->cursor; break;
    case KEY_RIGHT:  if (g_notes->cursor < g_notes->len) ++g_notes->cursor; break;
    case KEY_UP:     notes_move_vertical(-1); break;
    case KEY_DOWN:   notes_move_vertical(1); break;
    case KEY_HOME:   g_notes->cursor = notes_line_start(g_notes->cursor); break;
    case KEY_END:    g_notes->cursor = notes_line_end(g_notes->cursor); break;
    case KEY_DELETE: if (g_notes->cursor < g_notes->len) notes_delete_at(g_notes->cursor); break;
    default:
        if (ev->ascii == '\b') {
            if (g_notes->cursor > 0) notes_delete_at(--g_notes->cursor);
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

    int vis_rows = 1, vis_cols = 1;
    notes_view_metrics(win->w - 2, win->h - GUI_TITLE_H - 1, &vis_rows, &vis_cols);
    notes_ensure_visible(vis_rows, vis_cols);
    gui_mark_dirty();
}

} // namespace

void app_notes_open_file(const char *path) {
    if (!g_notes_win) (void)app_notes_create();
    if (!g_notes_win) return;
    notes_load_path(path);
    gui_launch_or_focus(g_notes_win);
}

Window *app_notes_create(void) {
    if (g_notes_win) return g_notes_win;
    if (!g_notes) {
        g_notes = new NotesState();
        if (!g_notes) return nullptr;
        memset(g_notes, 0, sizeof(*g_notes));
    }

    g_notes_win = gui_create_window("Notes", 420, 210, kWinW, kWinH, true);
    if (!g_notes_win) return nullptr;
    g_notes_win->on_paint = on_notes_paint;
    g_notes_win->on_key = on_notes_key;

    gui_add_button(g_notes_win, 8,   4, 52, 22, "New",  on_btn_new);
    gui_add_button(g_notes_win, 66,  4, 54, 22, "Open", on_btn_open);
    gui_add_button(g_notes_win, 126, 4, 54, 22, "Save", on_btn_save);

    /* Auto-load C:\NOTES.TXT if available. */
    vfs_stat_t st;
    if (vfs_stat("C:\\NOTES.TXT", &st) == VFS_OK && st.type == VFS_NODE_FILE) {
        notes_load_path("C:\\NOTES.TXT");
    } else {
        static constexpr char kSeed[] = "SwanOS Notes\nPress Ctrl+S to save.";
        g_notes->len = static_cast<int>(fmt_copy(g_notes->buf, sizeof(g_notes->buf), kSeed));
        g_notes->cursor = g_notes->len;
        fmt_copy(g_notes->path, sizeof(g_notes->path), "C:\\NOTES.TXT");
        notes_update_title();
    }

    gui_hide_window(g_notes_win);
    return g_notes_win;
}
