#include "apps/apps.h"
#include "arch/irq.h"
#include "fs/vfs.h"
#include "gui/gfx.h"
#include "mm/heap.h"

extern "C" void *memset(void *dst, int value, size_t count);

namespace {

constexpr int      kWinW      = 620;
constexpr int      kWinH      = 380;
constexpr int      kDriveBarH = 28;
constexpr int      kToolBarH  = 28;
constexpr int      kPathBarH  = 24;
constexpr int      kHeaderH   = 20;
constexpr int      kStatusH   = 24;
constexpr int      kRowH      = 18;
constexpr int      kMaxItems  = 128;
constexpr uint32_t kListBg    = 0x000F131BU;
constexpr uint32_t kSelBg     = 0x00243752U;

enum CreateMode : uint8_t {
    CREATE_NONE = 0,
    CREATE_FILE = 1,
    CREATE_DIR  = 2,
};

struct ExplorerState {
    char         cur_dir[VFS_PATH_MAX];
    vfs_dirent_t items[kMaxItems];
    int          item_count;
    int          selected;
    int          scroll;
    uint64_t     last_click_ms;
    int          last_click_idx;
    char         status[64];
    CreateMode   create_mode;
    char         create_buf[64];
    int          create_len;
    char         drives[VFS_NUM_DRIVES];
    int          drive_count;
};

Window        *g_exp_win = nullptr;
ExplorerState *g_exp     = nullptr;

void exp_scan_drives(void) {
    if (!g_exp) return;
    g_exp->drive_count = 0;
    for (int i = 0; i < VFS_NUM_DRIVES; ++i) {
        char d = static_cast<char>('A' + i);
        if (vfs_get_mount(d)) {
            g_exp->drives[g_exp->drive_count++] = d;
        }
    }
}

void exp_refresh(void) {
    if (!g_exp) return;
    exp_scan_drives();
    g_exp->item_count = 0;
    int dfd = vfs_opendir(g_exp->cur_dir);
    if (dfd < 0) {
        fmt_copy(g_exp->status, sizeof(g_exp->status), "Error: ");
        fmt_append(g_exp->status, sizeof(g_exp->status), vfs_strerror(dfd));
        gui_mark_dirty();
        return;
    }
    vfs_dirent_t ent;
    while (g_exp->item_count < kMaxItems && vfs_readdir(dfd, &ent) == 1) {
        g_exp->items[g_exp->item_count++] = ent;
    }
    vfs_closedir(dfd);

    if (g_exp->selected >= g_exp->item_count) {
        g_exp->selected = (g_exp->item_count > 0) ? (g_exp->item_count - 1) : -1;
    }
    if (g_exp->selected < 0 && g_exp->item_count > 0) {
        g_exp->selected = 0;
    }

    vfs_statvfs_t sv = {};
    if (vfs_statvfs(g_exp->cur_dir[0], &sv) == VFS_OK && sv.total_bytes > 0ULL) {
        fmt_u64_dec(g_exp->status, sizeof(g_exp->status), static_cast<uint64_t>(g_exp->item_count));
        fmt_append(g_exp->status, sizeof(g_exp->status), " item(s)  |  Free: ");
        fmt_append_u64_dec(g_exp->status, sizeof(g_exp->status), sv.free_bytes / 1024ULL);
        fmt_append(g_exp->status, sizeof(g_exp->status), " KiB");
    } else {
        fmt_u64_dec(g_exp->status, sizeof(g_exp->status), static_cast<uint64_t>(g_exp->item_count));
        fmt_append(g_exp->status, sizeof(g_exp->status), " item(s)");
    }
    gui_mark_dirty();
}

void exp_join_path(const char *dir, const char *name, char *out, size_t cap) {
    size_t n = fmt_copy(out, cap, dir);
    if (n > 0 && out[n - 1] != '\\' && n + 1 < cap) {
        out[n++] = '\\';
        out[n] = '\0';
    }
    fmt_append(out, cap, name);
}

void exp_go_up(void) {
    if (!g_exp) return;
    size_t len = fmt_len(g_exp->cur_dir);
    if (len <= 3) return; /* Already at X:\ */
    size_t last = 2;
    for (size_t i = 2; i < len; ++i) {
        if (g_exp->cur_dir[i] == '\\') last = i;
    }
    if (last <= 2) {
        g_exp->cur_dir[2] = '\\';
        g_exp->cur_dir[3] = '\0';
    } else {
        g_exp->cur_dir[last] = '\0';
    }
    g_exp->scroll = 0;
    g_exp->selected = 0;
    exp_refresh();
}

void exp_open_selected(void) {
    if (!g_exp || g_exp->selected < 0 || g_exp->selected >= g_exp->item_count) return;
    const vfs_dirent_t &e = g_exp->items[g_exp->selected];
    char full[VFS_PATH_MAX];
    exp_join_path(g_exp->cur_dir, e.name, full, sizeof(full));
    if (e.type == VFS_NODE_DIR) {
        fmt_copy(g_exp->cur_dir, sizeof(g_exp->cur_dir), full);
        g_exp->scroll = 0;
        g_exp->selected = 0;
        exp_refresh();
    } else if (e.type == VFS_NODE_FILE) {
        app_notes_open_file(full);
    } else {
        fmt_copy(g_exp->status, sizeof(g_exp->status), "Device node (read/write via Terminal)");
        gui_mark_dirty();
    }
}

void exp_delete_selected(void) {
    if (!g_exp || g_exp->selected < 0 || g_exp->selected >= g_exp->item_count) return;
    const vfs_dirent_t &e = g_exp->items[g_exp->selected];
    char full[VFS_PATH_MAX];
    exp_join_path(g_exp->cur_dir, e.name, full, sizeof(full));
    int rc = (e.type == VFS_NODE_DIR) ? vfs_rmdir(full) : vfs_unlink(full);
    if (rc != VFS_OK) {
        fmt_copy(g_exp->status, sizeof(g_exp->status), "Delete failed: ");
        fmt_append(g_exp->status, sizeof(g_exp->status), vfs_strerror(rc));
        gui_mark_dirty();
        return;
    }
    exp_refresh();
}

void on_tb_up(Window *, void *)      { exp_go_up(); }
void on_tb_refresh(Window *, void *) { exp_refresh(); }
void on_tb_open(Window *, void *)    { exp_open_selected(); }
void on_tb_delete(Window *, void *)  { exp_delete_selected(); }
void on_tb_newfile(Window *, void *) {
    if (!g_exp) return;
    g_exp->create_mode = CREATE_FILE;
    g_exp->create_buf[0] = '\0';
    g_exp->create_len = 0;
    gui_mark_dirty();
}
void on_tb_newdir(Window *, void *) {
    if (!g_exp) return;
    g_exp->create_mode = CREATE_DIR;
    g_exp->create_buf[0] = '\0';
    g_exp->create_len = 0;
    gui_mark_dirty();
}

int list_top_y(void) {
    return kDriveBarH + kToolBarH + kPathBarH + kHeaderH;
}

int list_vis_rows(int ch) {
    int h = ch - list_top_y() - kStatusH;
    int r = (h > 0) ? (h / kRowH) : 1;
    return (r > 0) ? r : 1;
}

void ensure_sel_visible(int ch) {
    int vr = list_vis_rows(ch);
    if (g_exp->selected < g_exp->scroll) g_exp->scroll = g_exp->selected;
    if (g_exp->selected >= g_exp->scroll + vr) g_exp->scroll = g_exp->selected - vr + 1;
    if (g_exp->scroll < 0) g_exp->scroll = 0;
}

void on_exp_paint(Window *, int cx, int cy, int cw, int ch) {
    if (!g_exp) return;
    exp_scan_drives();

    /* Drive pill bar */
    gfx_fill_rect(cx, cy, cw, kDriveBarH, GUI_COLOR_SURFACE_ALT);
    gfx_draw_hline(cx, cy + kDriveBarH - 1, cw, GUI_COLOR_BORDER_INACT);
    int dx = cx + 8;
    for (int i = 0; i < g_exp->drive_count; ++i) {
        char d = g_exp->drives[i];
        bool act = (g_exp->cur_dir[0] == d);
        char lbl[4] = {d, ':', '\\', '\0'};
        gfx_fill_rect(dx, cy + 4, 42, 20, act ? GUI_COLOR_ACCENT_DIM : GUI_COLOR_BTN_BG);
        gfx_draw_rect(dx, cy + 4, 42, 20, act ? GUI_COLOR_ACCENT : GUI_COLOR_BORDER_INACT);
        gfx_draw_text(dx + 9, cy + 10, lbl, act ? GUI_COLOR_ACCENT_LIGHT : GUI_COLOR_TEXT_MUTED, 1);
        dx += 48;
    }

    /* Toolbar backdrop */
    int tby = cy + kDriveBarH;
    gfx_fill_rect(cx, tby, cw, kToolBarH, GUI_COLOR_SURFACE);
    gfx_draw_hline(cx, tby + kToolBarH - 1, cw, GUI_COLOR_BORDER_INACT);

    /* Path bar (or inline create prompt) */
    int pby = tby + kToolBarH;
    gfx_fill_rect(cx, pby, cw, kPathBarH, kListBg);
    gfx_draw_hline(cx, pby + kPathBarH - 1, cw, GUI_COLOR_BORDER_INACT);
    if (g_exp->create_mode != CREATE_NONE) {
        const char *lbl = (g_exp->create_mode == CREATE_DIR) ? "New Dir: " : "New File: ";
        gfx_draw_text(cx + 10, pby + 8, lbl, GUI_COLOR_ACCENT_LIGHT, 1);
        int lw = gfx_text_width(lbl, 1);
        gfx_draw_text_clipped(cx + 10 + lw, pby + 8, cw - 20 - lw, g_exp->create_buf, GUI_COLOR_TEXT, 1);
    } else {
        gfx_draw_text_clipped(cx + 10, pby + 8, cw - 20, g_exp->cur_dir, GUI_COLOR_ACCENT_LIGHT, 1);
    }

    /* Table column header */
    int hy = pby + kPathBarH;
    gfx_fill_rect(cx, hy, cw, kHeaderH, GUI_COLOR_SURFACE_ALT);
    gfx_draw_hline(cx, hy + kHeaderH - 1, cw, GUI_COLOR_BORDER_INACT);
    const int col_name = cx + 10;
    const int col_type = cx + 290;
    const int col_size = cx + 356;
    const int col_mod  = cx + 450;
    gfx_draw_text(col_name, hy + 6, "Name", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text(col_type, hy + 6, "Type", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text(col_size, hy + 6, "Size", GUI_COLOR_TEXT_MUTED, 1);
    gfx_draw_text(col_mod,  hy + 6, "Modified", GUI_COLOR_TEXT_MUTED, 1);

    /* Scrollable file list */
    int ly = hy + kHeaderH;
    int lh = ch - list_top_y() - kStatusH;
    if (lh > 0) {
        gfx_fill_rect(cx, ly, cw, lh, kListBg);
        int vr = list_vis_rows(ch);
        for (int r = 0; r < vr; ++r) {
            int idx = g_exp->scroll + r;
            if (idx >= g_exp->item_count) break;
            const vfs_dirent_t &e = g_exp->items[idx];
            int ry = ly + r * kRowH;
            if (idx == g_exp->selected) {
                gfx_fill_rect(cx + 1, ry, cw - 2, kRowH, kSelBg);
            }
            uint32_t fg = (e.type == VFS_NODE_DIR) ? GUI_COLOR_ACCENT_LIGHT : GUI_COLOR_TEXT;
            gfx_draw_text_clipped(col_name, ry + 5, 272, e.name, fg, 1);
            const char *tstr = (e.type == VFS_NODE_DIR) ? "DIR" :
                               (e.type == VFS_NODE_BLKDEV) ? "BLK" :
                               (e.type == VFS_NODE_CHARDEV) ? "DEV" : "FILE";
            gfx_draw_text(col_type, ry + 5, tstr, GUI_COLOR_TEXT_MUTED, 1);
            if (e.type != VFS_NODE_DIR) {
                char sz[24];
                fmt_u64_dec(sz, sizeof(sz), e.size);
                fmt_append(sz, sizeof(sz), " B");
                gfx_draw_text_clipped(col_size, ry + 5, 86, sz, GUI_COLOR_TEXT_MUTED, 1);
            } else {
                gfx_draw_text(col_size, ry + 5, "-", GUI_COLOR_TEXT_DIM, 1);
            }
            char mstr[24];
            vfs_format_epoch(e.mtime, mstr, sizeof(mstr));
            gfx_draw_text_clipped(col_mod, ry + 5, cw - (col_mod - cx) - 8, mstr, GUI_COLOR_TEXT_DIM, 1);
        }
    }

    /* Status strip */
    int sy = cy + ch - kStatusH;
    gfx_fill_rect(cx, sy, cw, kStatusH, GUI_COLOR_SURFACE_ALT);
    gfx_draw_hline(cx, sy, cw, GUI_COLOR_BORDER_INACT);
    gfx_draw_text_clipped(cx + 10, sy + 8, cw - 20, g_exp->status, GUI_COLOR_TEXT_MUTED, 1);
}

void on_exp_mouse(Window *win, int lx, int ly, uint8_t buttons, uint8_t prev_buttons) {
    if (!g_exp) return;
    bool pressed = ((buttons & MOUSE_BTN_LEFT) != 0U) && ((prev_buttons & MOUSE_BTN_LEFT) == 0U);
    if (!pressed) return;

    /* Drive pill click */
    if (ly >= 0 && ly < kDriveBarH) {
        int dx = 8;
        for (int i = 0; i < g_exp->drive_count; ++i) {
            if (lx >= dx && lx < dx + 42) {
                g_exp->cur_dir[0] = g_exp->drives[i];
                g_exp->cur_dir[1] = ':';
                g_exp->cur_dir[2] = '\\';
                g_exp->cur_dir[3] = '\0';
                g_exp->scroll = 0;
                g_exp->selected = 0;
                exp_refresh();
                return;
            }
            dx += 48;
        }
        return;
    }

    /* File row click / double-click */
    int ch = win->h - GUI_TITLE_H - 1;
    int top = list_top_y();
    int bot = ch - kStatusH;
    if (ly >= top && ly < bot) {
        int row = (ly - top) / kRowH;
        int idx = g_exp->scroll + row;
        if (idx >= 0 && idx < g_exp->item_count) {
            uint64_t now = pit_get_uptime_ms();
            bool dbl = (idx == g_exp->last_click_idx) && (now - g_exp->last_click_ms < 450ULL);
            g_exp->selected = idx;
            g_exp->last_click_idx = idx;
            g_exp->last_click_ms = now;
            if (dbl) {
                exp_open_selected();
            } else {
                gui_mark_dirty();
            }
        }
    }
}

void on_exp_key(Window *win, const key_event_t *ev) {
    if (!g_exp || !ev || !ev->pressed) return;
    int ch = win->h - GUI_TITLE_H - 1;

    if (g_exp->create_mode != CREATE_NONE) {
        if (ev->key == 0x01U || ev->ascii == 27) {
            g_exp->create_mode = CREATE_NONE;
            gui_mark_dirty();
            return;
        }
        if (ev->ascii == '\n') {
            CreateMode cm = g_exp->create_mode;
            g_exp->create_mode = CREATE_NONE;
            if (g_exp->create_buf[0]) {
                char full[VFS_PATH_MAX];
                exp_join_path(g_exp->cur_dir, g_exp->create_buf, full, sizeof(full));
                int rc = VFS_OK;
                if (cm == CREATE_DIR) {
                    rc = vfs_mkdir(full);
                } else {
                    int fd = vfs_open(full, VFS_O_WRONLY | VFS_O_CREAT);
                    if (fd < 0) rc = fd;
                    else { (void)vfs_fsync(fd); vfs_close(fd); }
                }
                if (rc != VFS_OK) {
                    fmt_copy(g_exp->status, sizeof(g_exp->status), "Create failed: ");
                    fmt_append(g_exp->status, sizeof(g_exp->status), vfs_strerror(rc));
                    gui_mark_dirty();
                } else {
                    exp_refresh();
                }
            }
            return;
        }
        if (ev->ascii == '\b') {
            if (g_exp->create_len > 0) g_exp->create_buf[--g_exp->create_len] = '\0';
            gui_mark_dirty();
            return;
        }
        if (ev->ascii >= 0x20 && ev->ascii <= 0x7E && g_exp->create_len + 1 < 64) {
            g_exp->create_buf[g_exp->create_len++] = ev->ascii;
            g_exp->create_buf[g_exp->create_len] = '\0';
            gui_mark_dirty();
        }
        return;
    }

    switch (ev->key) {
    case KEY_UP:
        if (g_exp->selected > 0) {
            --g_exp->selected;
            ensure_sel_visible(ch);
            gui_mark_dirty();
        }
        break;
    case KEY_DOWN:
        if (g_exp->selected + 1 < g_exp->item_count) {
            ++g_exp->selected;
            ensure_sel_visible(ch);
            gui_mark_dirty();
        }
        break;
    case KEY_DELETE:
        exp_delete_selected();
        break;
    case KEY_F5:
        exp_refresh();
        break;
    default:
        if (ev->ascii == '\n') exp_open_selected();
        else if (ev->ascii == '\b') exp_go_up();
        break;
    }
}

} // namespace

Window *app_explorer_create(void) {
    if (g_exp_win) return g_exp_win;
    if (!g_exp) {
        g_exp = new ExplorerState();
        if (!g_exp) return nullptr;
        memset(g_exp, 0, sizeof(*g_exp));
        fmt_copy(g_exp->cur_dir, sizeof(g_exp->cur_dir), "C:\\");
        g_exp->selected = 0;
        g_exp->last_click_idx = -1;
    }

    g_exp_win = gui_create_window("File Explorer", 260, 140, kWinW, kWinH, true);
    if (!g_exp_win) return nullptr;
    g_exp_win->on_paint = on_exp_paint;
    g_exp_win->on_mouse = on_exp_mouse;
    g_exp_win->on_key   = on_exp_key;

    int ty = kDriveBarH + 3;
    gui_add_button(g_exp_win, 8,   ty, 46, 22, "Up",       on_tb_up);
    gui_add_button(g_exp_win, 60,  ty, 70, 22, "Refresh",  on_tb_refresh);
    gui_add_button(g_exp_win, 136, ty, 78, 22, "New File", on_tb_newfile);
    gui_add_button(g_exp_win, 220, ty, 72, 22, "New Dir",  on_tb_newdir);
    gui_add_button(g_exp_win, 298, ty, 64, 22, "Delete",   on_tb_delete);
    gui_add_button(g_exp_win, 368, ty, 58, 22, "Open",     on_tb_open);

    exp_refresh();
    gui_hide_window(g_exp_win);
    return g_exp_win;
}
