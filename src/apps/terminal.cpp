#include "apps/apps.h"
#include "arch/irq.h"
#include "drivers/ac97.h"
#include "drivers/rtc.h"
#include "drivers/storage/block.h"
#include "fs/vfs.h"
#include "gui/gfx.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

#ifndef SWANOS_VERSION
#define SWANOS_VERSION "0.0.0"
#endif

namespace {

constexpr uint32_t kTermBg         = 0x000F131BU;
constexpr int      kWinW           = 640;
constexpr int      kWinH           = 316;
constexpr int      kScrollLines    = 80;
constexpr int      kLineCols       = 96;
constexpr int      kHistoryMax     = 16;
constexpr int      kCharAdv        = 9;   // font_8x8 scale=1 + 1px gap
constexpr int      kLineH          = 12;
constexpr int      kPadOuter       = 8;
constexpr int      kPadInner       = 8;
constexpr int      kMaxInputLen    = 62;

enum LineKind : uint8_t {
    LINE_NORMAL = 0,
    LINE_MUTED  = 1,
    LINE_ACCENT = 2,
    LINE_PROMPT = 3,
};

struct TermState {
    char     lines[kScrollLines][kLineCols];
    char     prompts[kScrollLines][28];
    uint8_t  kinds[kScrollLines];
    int      line_head;
    int      line_count;

    char     input[kLineCols];
    int      input_len;

    char     history[kHistoryMax][kLineCols];
    int      hist_count;
    int      hist_pos;
    char     draft[kLineCols];
};

Window    *g_term_win = nullptr;
TermState *g_term     = nullptr;

inline char to_upper_ascii(char ch) {
    return (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - ('a' - 'A')) : ch;
}

bool str_eq_ci(const char *a, const char *b) {
    return vfs_str_eq_ci(a, b) != 0;
}

void current_prompt(char *out, size_t cap) {
    char cwd[VFS_PATH_MAX];
    if (vfs_getcwd(cwd, sizeof(cwd)) != VFS_OK) {
        fmt_copy(out, cap, "swanos> ");
        return;
    }
    /* Keep prompt compact if path is deep. */
    size_t len = fmt_len(cwd);
    if (len > 22) {
        fmt_copy(out, cap, cwd);
        out[2] = '\\';
        out[3] = '.';
        out[4] = '.';
        out[5] = '.';
        fmt_copy(out + 6, cap - 6, cwd + len - 14);
    } else {
        fmt_copy(out, cap, cwd);
    }
    fmt_append(out, cap, "> ");
}

void term_clear(void) {
    if (!g_term) return;
    g_term->line_head = 0;
    g_term->line_count = 0;
}

void term_push_line(const char *text, LineKind kind, const char *prompt = nullptr) {
    if (!g_term) return;
    const int idx = g_term->line_head;
    fmt_copy(g_term->lines[idx], kLineCols, text ? text : "");
    if (prompt) {
        fmt_copy(g_term->prompts[idx], sizeof(g_term->prompts[idx]), prompt);
    } else {
        g_term->prompts[idx][0] = '\0';
    }
    g_term->kinds[idx] = static_cast<uint8_t>(kind);
    g_term->line_head = (idx + 1) % kScrollLines;
    if (g_term->line_count < kScrollLines) {
        ++g_term->line_count;
    }
}

void term_push_multiline(const char *text, LineKind kind) {
    if (!text) return;
    char line[kLineCols];
    int li = 0;
    for (const char *p = text; ; ++p) {
        if (*p == '\r') continue;
        if (*p == '\n' || *p == '\0') {
            line[li] = '\0';
            term_push_line(line, kind);
            li = 0;
            if (*p == '\0') break;
            continue;
        }
        if (li + 1 < kLineCols) {
            line[li++] = *p;
        } else {
            line[li] = '\0';
            term_push_line(line, kind);
            li = 0;
            line[li++] = *p;
        }
    }
}

void term_push_history(const char *cmd) {
    if (!g_term || !cmd || cmd[0] == '\0') return;
    if (g_term->hist_count > 0 && str_eq_ci(g_term->history[g_term->hist_count - 1], cmd)) {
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
    if (!g_term) return;
    size_t n = fmt_copy(g_term->input, sizeof(g_term->input), text ? text : "");
    if (static_cast<int>(n) > kMaxInputLen) {
        n = static_cast<size_t>(kMaxInputLen);
        g_term->input[n] = '\0';
    }
    g_term->input_len = static_cast<int>(n);
}

const char *next_token(const char **pp, char *out, size_t cap) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0') {
        *pp = p;
        out[0] = '\0';
        return nullptr;
    }
    size_t i = 0;
    while (*p && *p != ' ' && *p != '\t') {
        if (i + 1 < cap) out[i++] = *p;
        ++p;
    }
    out[i] = '\0';
    while (*p == ' ' || *p == '\t') ++p;
    *pp = p;
    return out;
}

void print_vfs_err(const char *prefix, int err) {
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), prefix);
    fmt_append(buf, sizeof(buf), ": ");
    fmt_append(buf, sizeof(buf), vfs_strerror(err));
    term_push_line(buf, LINE_MUTED);
}

/* -------------------------------------------------------------------------
 * Built-in system commands
 * ------------------------------------------------------------------------- */

void cmd_help(void) {
    term_push_line("Files: ls cd pwd cat write append touch mkdir rm", LINE_MUTED);
    term_push_line("       cp mv stat df mount unmount lsblk sync X:", LINE_MUTED);
    term_push_line("Apps : open <welcome|status|terminal|calc|notes|clock|explorer>", LINE_MUTED);
    term_push_line("Sys  : ver mem uptime date echo clear beep chime vol ping about", LINE_MUTED);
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
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "Uptime: ");
    fmt_append_u64_dec_pad(buf, sizeof(buf), total_s / 3600ULL, 2, '0');
    fmt_append_char(buf, sizeof(buf), ':');
    fmt_append_u64_dec_pad(buf, sizeof(buf), (total_s % 3600ULL) / 60ULL, 2, '0');
    fmt_append_char(buf, sizeof(buf), ':');
    fmt_append_u64_dec_pad(buf, sizeof(buf), total_s % 60ULL, 2, '0');
    term_push_line(buf, LINE_ACCENT);
}

void cmd_date(void) {
    rtc_time_t now = {};
    if (!rtc_get_time(&now)) {
        term_push_line("RTC not available.", LINE_MUTED);
        return;
    }
    char iso[24], buf[kLineCols];
    rtc_format_iso(&now, iso, sizeof(iso));
    fmt_copy(buf, sizeof(buf), iso);
    fmt_append(buf, sizeof(buf), " UTC");
    term_push_line(buf, LINE_ACCENT);
}

void cmd_open(const char *arg) {
    if (!arg || arg[0] == '\0') {
        term_push_line("Usage: open <welcome|status|terminal|calc|notes|clock|explorer>", LINE_MUTED);
        return;
    }
    if (str_eq_ci(arg, "welcome") || str_eq_ci(arg, "status") ||
        str_eq_ci(arg, "terminal") || str_eq_ci(arg, "calc") ||
        str_eq_ci(arg, "calculator") || str_eq_ci(arg, "notes") ||
        str_eq_ci(arg, "clock") || str_eq_ci(arg, "explorer") ||
        str_eq_ci(arg, "files")) {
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
    term_push_line("NASM + C11/C++20, SwanFS v1 (WAL), FAT16/32, GOP GUI.", LINE_MUTED);
}

bool parse_u32_token(const char **pp, uint32_t *out) {
    if (!pp || !*pp || !out) return false;
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p < '0' || *p > '9') return false;
    uint64_t val = 0;
    while (*p >= '0' && *p <= '9') {
        val = val * 10ULL + static_cast<uint64_t>(*p - '0');
        if (val > 0xFFFFFFFFULL) val = 0xFFFFFFFFULL;
        ++p;
    }
    *out = static_cast<uint32_t>(val);
    *pp = p;
    return true;
}

void cmd_beep(const char *arg) {
    if (!ac97_is_ready()) { term_push_line("Audio not available.", LINE_MUTED); return; }
    uint32_t freq = 440U, ms = 250U;
    const char *p = arg ? arg : "";
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '\0') {
        if (!parse_u32_token(&p, &freq)) { term_push_line("Usage: beep [freq] [ms]", LINE_MUTED); return; }
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '\0') {
            if (!parse_u32_token(&p, &ms)) { term_push_line("Usage: beep [freq] [ms]", LINE_MUTED); return; }
            while (*p == ' ' || *p == '\t') ++p;
            if (*p != '\0') { term_push_line("Usage: beep [freq] [ms]", LINE_MUTED); return; }
        }
    }
    if (freq < 60U) freq = 60U;
    if (freq > 4000U) freq = 4000U;
    if (ms < 30U) ms = 30U;
    if (ms > 650U) ms = 650U;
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
    if (!ac97_is_ready()) { term_push_line("Audio not available.", LINE_MUTED); return; }
    ac97_play_chime();
    term_push_line("Playing startup chime...", LINE_ACCENT);
}

void cmd_vol(const char *arg) {
    if (!ac97_is_ready()) { term_push_line("Audio not available.", LINE_MUTED); return; }
    const char *p = arg ? arg : "";
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '\0') {
        uint32_t level = 0U;
        if (!parse_u32_token(&p, &level)) { term_push_line("Usage: vol [0-100]", LINE_MUTED); return; }
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '\0') { term_push_line("Usage: vol [0-100]", LINE_MUTED); return; }
        if (level > 100U) level = 100U;
        ac97_set_volume(static_cast<uint8_t>(level));
    }
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "Volume: ");
    fmt_append_u64_dec(buf, sizeof(buf), ac97_get_volume());
    fmt_append(buf, sizeof(buf), "%");
    term_push_line(buf, LINE_ACCENT);
}

/* -------------------------------------------------------------------------
 * Filesystem & Storage shell commands
 * ------------------------------------------------------------------------- */

void cmd_pwd(void) {
    char cwd[VFS_PATH_MAX];
    if (vfs_getcwd(cwd, sizeof(cwd)) == VFS_OK) {
        term_push_line(cwd, LINE_ACCENT);
    } else {
        term_push_line("pwd failed", LINE_MUTED);
    }
}

void cmd_cd(const char *arg) {
    if (!arg || arg[0] == '\0') {
        cmd_pwd();
        return;
    }
    int rc = vfs_chdir(arg);
    if (rc != VFS_OK) {
        print_vfs_err("cd", rc);
    }
}

void cmd_ls(const char *arg) {
    char target[VFS_PATH_MAX];
    if (!arg || arg[0] == '\0') {
        if (vfs_getcwd(target, sizeof(target)) != VFS_OK) {
            fmt_copy(target, sizeof(target), "C:\\");
        }
    } else {
        fmt_copy(target, sizeof(target), arg);
    }
    int dfd = vfs_opendir(target);
    if (dfd < 0) {
        print_vfs_err("ls", dfd);
        return;
    }
    vfs_dirent_t ent;
    int count = 0;
    while (vfs_readdir(dfd, &ent) == 1) {
        char line[kLineCols];
        if (ent.type == VFS_NODE_DIR) {
            fmt_copy(line, sizeof(line), "<DIR>  ");
        } else if (ent.type == VFS_NODE_BLKDEV) {
            fmt_copy(line, sizeof(line), "<BLK>  ");
        } else if (ent.type == VFS_NODE_CHARDEV) {
            fmt_copy(line, sizeof(line), "<DEV>  ");
        } else {
            fmt_copy(line, sizeof(line), "       ");
        }
        char sz[20];
        if (ent.type == VFS_NODE_DIR) {
            fmt_copy(sz, sizeof(sz), "       -");
        } else {
            fmt_u64_dec(sz, sizeof(sz), ent.size);
        }
        fmt_append(line, sizeof(line), ent.name);
        if (ent.type != VFS_NODE_DIR) {
            fmt_append(line, sizeof(line), "  (");
            fmt_append(line, sizeof(line), sz);
            fmt_append(line, sizeof(line), " B)");
        }
        term_push_line(line, (ent.type == VFS_NODE_DIR) ? LINE_ACCENT : LINE_NORMAL);
        ++count;
    }
    vfs_closedir(dfd);
    if (count == 0) {
        term_push_line("(empty)", LINE_MUTED);
    }
}

void cmd_cat(const char *arg) {
    if (!arg || arg[0] == '\0') {
        term_push_line("Usage: cat <path>", LINE_MUTED);
        return;
    }
    void *data = nullptr;
    uint64_t size = 0ULL;
    int rc = vfs_read_all(arg, &data, &size, 8192ULL);
    if (rc != VFS_OK) {
        print_vfs_err("cat", rc);
        return;
    }
    const char *text = static_cast<const char *>(data);
    term_push_multiline(text, LINE_NORMAL);
    /* Emit compact COM1 echo for automated persistence verification. */
    serial_write_str("term: cat ");
    char clean[121];
    size_t ci = 0;
    for (uint64_t i = 0; i < size && ci < 120; ++i) {
        char ch = text[i];
        if (ch == '\r' || ch == '\n') ch = ' ';
        if (ch >= 0x20 && ch <= 0x7E) clean[ci++] = ch;
    }
    clean[ci] = '\0';
    serial_write_str(clean);
    serial_write_str("\n");
    kfree(data);
}

void cmd_write_or_append(const char *arg, bool append) {
    const char *p = arg ? arg : "";
    char path[VFS_PATH_MAX];
    if (!next_token(&p, path, sizeof(path))) {
        term_push_line(append ? "Usage: append <path> <text>" : "Usage: write <path> <text>", LINE_MUTED);
        return;
    }
    uint32_t flags = VFS_O_WRONLY | VFS_O_CREAT | (append ? VFS_O_APPEND : VFS_O_TRUNC);
    int fd = vfs_open(path, flags);
    if (fd < 0) {
        print_vfs_err(append ? "append" : "write", fd);
        return;
    }
    size_t len = fmt_len(p);
    if (len > 0) {
        int64_t w = vfs_write(fd, p, static_cast<uint64_t>(len));
        if (w < 0) {
            vfs_close(fd);
            print_vfs_err("write", static_cast<int>(w));
            return;
        }
    }
    (void)vfs_write(fd, "\n", 1ULL);
    (void)vfs_fsync(fd);
    vfs_close(fd);
    char msg[kLineCols];
    fmt_copy(msg, sizeof(msg), "Wrote ");
    fmt_append(msg, sizeof(msg), path);
    term_push_line(msg, LINE_ACCENT);
}

void cmd_touch(const char *arg) {
    if (!arg || arg[0] == '\0') { term_push_line("Usage: touch <path>", LINE_MUTED); return; }
    int fd = vfs_open(arg, VFS_O_WRONLY | VFS_O_CREAT);
    if (fd < 0) { print_vfs_err("touch", fd); return; }
    (void)vfs_fsync(fd);
    vfs_close(fd);
    term_push_line("OK", LINE_MUTED);
}

void cmd_mkdir(const char *arg) {
    if (!arg || arg[0] == '\0') { term_push_line("Usage: mkdir <path>", LINE_MUTED); return; }
    int rc = vfs_mkdir(arg);
    if (rc != VFS_OK) print_vfs_err("mkdir", rc);
    else term_push_line("OK", LINE_MUTED);
}

void cmd_rm(const char *arg) {
    if (!arg || arg[0] == '\0') { term_push_line("Usage: rm <path>", LINE_MUTED); return; }
    vfs_stat_t st;
    int rc = vfs_stat(arg, &st);
    if (rc != VFS_OK) { print_vfs_err("rm", rc); return; }
    rc = (st.type == VFS_NODE_DIR) ? vfs_rmdir(arg) : vfs_unlink(arg);
    if (rc != VFS_OK) print_vfs_err("rm", rc);
    else term_push_line("OK", LINE_MUTED);
}

void cmd_cp(const char *arg) {
    const char *p = arg ? arg : "";
    char src[VFS_PATH_MAX], dst[VFS_PATH_MAX];
    if (!next_token(&p, src, sizeof(src)) || !next_token(&p, dst, sizeof(dst))) {
        term_push_line("Usage: cp <src> <dst>", LINE_MUTED);
        return;
    }
    int rc = vfs_copy_file(src, dst);
    if (rc != VFS_OK) print_vfs_err("cp", rc);
    else term_push_line("Copied.", LINE_ACCENT);
}

void cmd_mv(const char *arg) {
    const char *p = arg ? arg : "";
    char src[VFS_PATH_MAX], dst[VFS_PATH_MAX];
    if (!next_token(&p, src, sizeof(src)) || !next_token(&p, dst, sizeof(dst))) {
        term_push_line("Usage: mv <src> <dst>", LINE_MUTED);
        return;
    }
    int rc = vfs_rename(src, dst);
    if (rc != VFS_OK) print_vfs_err("mv", rc);
    else term_push_line("Moved.", LINE_ACCENT);
}

void cmd_stat(const char *arg) {
    if (!arg || arg[0] == '\0') { term_push_line("Usage: stat <path>", LINE_MUTED); return; }
    vfs_stat_t st;
    int rc = vfs_stat(arg, &st);
    if (rc != VFS_OK) { print_vfs_err("stat", rc); return; }
    char buf[kLineCols];
    fmt_copy(buf, sizeof(buf), "ino=");
    fmt_append_u64_dec(buf, sizeof(buf), st.ino);
    fmt_append(buf, sizeof(buf), " type=");
    fmt_append(buf, sizeof(buf), (st.type == VFS_NODE_DIR) ? "dir" :
                                 (st.type == VFS_NODE_FILE) ? "file" :
                                 (st.type == VFS_NODE_BLKDEV) ? "blk" : "dev");
    fmt_append(buf, sizeof(buf), " size=");
    fmt_append_u64_dec(buf, sizeof(buf), st.size);
    term_push_line(buf, LINE_NORMAL);
    char dt[24];
    vfs_format_epoch(st.mtime, dt, sizeof(dt));
    fmt_copy(buf, sizeof(buf), "mtime=");
    fmt_append(buf, sizeof(buf), dt);
    term_push_line(buf, LINE_MUTED);
}

void cmd_df(void) {
    term_push_line("DRV  FS      TOTAL       FREE        FLAGS", LINE_ACCENT);
    for (int i = 0; i < VFS_NUM_DRIVES; ++i) {
        char d = static_cast<char>('A' + i);
        vfs_mount_t *m = vfs_get_mount(d);
        if (!m) continue;
        vfs_statvfs_t sv = {};
        (void)vfs_statvfs(d, &sv);
        char line[kLineCols];
        line[0] = d; line[1] = ':'; line[2] = ' '; line[3] = ' '; line[4] = ' '; line[5] = '\0';
        fmt_append(line, sizeof(line), sv.fs_name);
        size_t fl = fmt_len(sv.fs_name);
        while (fl++ < 8) fmt_append_char(line, sizeof(line), ' ');
        fmt_append_u64_dec(line, sizeof(line), sv.total_bytes / 1024ULL);
        fmt_append(line, sizeof(line), "K / ");
        fmt_append_u64_dec(line, sizeof(line), sv.free_bytes / 1024ULL);
        fmt_append(line, sizeof(line), "K  ");
        fmt_append(line, sizeof(line), (sv.flags & VFS_MNT_READONLY) ? "RO" : "RW");
        term_push_line(line, LINE_NORMAL);
    }
}

void cmd_mount(const char *arg) {
    const char *p = arg ? arg : "";
    char drv[8], devname[BLK_NAME_MAX], fsname[16];
    if (!next_token(&p, drv, sizeof(drv)) || !next_token(&p, devname, sizeof(devname))) {
        term_push_line("Usage: mount <X:> <dev> [fs]", LINE_MUTED);
        return;
    }
    blkdev_t *bdev = blk_find_by_name(devname);
    if (!bdev) { term_push_line("Block device not found.", LINE_MUTED); return; }
    int rc = 0;
    if (next_token(&p, fsname, sizeof(fsname))) {
        rc = vfs_mount(drv[0], fsname, bdev, 0U, nullptr);
    } else {
        rc = vfs_mount_auto(drv[0], bdev, 0U);
    }
    if (rc != VFS_OK) print_vfs_err("mount", rc);
    else term_push_line("Mounted.", LINE_ACCENT);
}

void cmd_unmount(const char *arg) {
    if (!arg || arg[0] == '\0') { term_push_line("Usage: unmount <X:>", LINE_MUTED); return; }
    int rc = vfs_unmount(arg[0]);
    if (rc != VFS_OK) print_vfs_err("unmount", rc);
    else term_push_line("Unmounted.", LINE_ACCENT);
}

void cmd_lsblk(void) {
    term_push_line("NAME     BUS   SIZE(KiB)  SECTORS", LINE_ACCENT);
    uint32_t n = blk_count();
    for (uint32_t i = 0U; i < n; ++i) {
        blkdev_t *d = blk_get_at(i);
        if (!d) continue;
        char line[kLineCols];
        fmt_copy(line, sizeof(line), d->name);
        size_t l = fmt_len(d->name);
        while (l++ < 9) fmt_append_char(line, sizeof(line), ' ');
        const char *bn = blk_bus_name(d->bus_type);
        fmt_append(line, sizeof(line), bn);
        l = fmt_len(bn);
        while (l++ < 6) fmt_append_char(line, sizeof(line), ' ');
        uint64_t kib = (d->sector_count * static_cast<uint64_t>(d->sector_size)) / 1024ULL;
        fmt_append_u64_dec(line, sizeof(line), kib);
        fmt_append(line, sizeof(line), "  ");
        fmt_append_u64_dec(line, sizeof(line), d->sector_count);
        term_push_line(line, LINE_NORMAL);
    }
}

void cmd_sync(void) {
    int rc = vfs_sync_all();
    if (rc == VFS_OK) {
        term_push_line("All drives synced.", LINE_ACCENT);
        serial_write_str("term: sync OK\n");
    } else {
        print_vfs_err("sync", rc);
    }
}

void term_exec(const char *raw) {
    if (!raw) return;
    const char *p = raw;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0') return;

    char verb[kLineCols];
    int vi = 0;
    while (*p && *p != ' ' && *p != '\t' && vi + 1 < kLineCols) {
        verb[vi++] = *p++;
    }
    verb[vi] = '\0';
    while (*p == ' ' || *p == '\t') ++p;

    char arg_buf[kLineCols];
    size_t arg_len = fmt_copy(arg_buf, sizeof(arg_buf), p);
    while (arg_len > 0 && (arg_buf[arg_len - 1] == ' ' || arg_buf[arg_len - 1] == '\t')) {
        arg_buf[--arg_len] = '\0';
    }
    const char *arg = arg_buf;

    /* Drive switch syntax: e.g. "C:", "B:", "R:", "V:" */
    if (vi == 2 && verb[1] == ':' && to_upper_ascii(verb[0]) >= 'A' && to_upper_ascii(verb[0]) <= 'Z') {
        int rc = vfs_set_drive(verb[0]);
        if (rc != VFS_OK) print_vfs_err(verb, rc);
        return;
    }

    if (str_eq_ci(verb, "help"))        cmd_help();
    else if (str_eq_ci(verb, "clear"))  term_clear();
    else if (str_eq_ci(verb, "ver"))    cmd_ver();
    else if (str_eq_ci(verb, "mem"))    cmd_mem();
    else if (str_eq_ci(verb, "uptime")) cmd_uptime();
    else if (str_eq_ci(verb, "date"))   cmd_date();
    else if (str_eq_ci(verb, "echo"))   term_push_line(arg, LINE_NORMAL);
    else if (str_eq_ci(verb, "open"))   cmd_open(arg);
    else if (str_eq_ci(verb, "beep"))   cmd_beep(arg);
    else if (str_eq_ci(verb, "chime"))  cmd_chime();
    else if (str_eq_ci(verb, "vol"))    cmd_vol(arg);
    else if (str_eq_ci(verb, "ping"))   cmd_ping();
    else if (str_eq_ci(verb, "about"))  cmd_about();
    else if (str_eq_ci(verb, "pwd"))    cmd_pwd();
    else if (str_eq_ci(verb, "cd"))     cmd_cd(arg);
    else if (str_eq_ci(verb, "ls") || str_eq_ci(verb, "dir")) cmd_ls(arg);
    else if (str_eq_ci(verb, "cat") || str_eq_ci(verb, "type")) cmd_cat(arg);
    else if (str_eq_ci(verb, "write"))  cmd_write_or_append(arg, false);
    else if (str_eq_ci(verb, "append")) cmd_write_or_append(arg, true);
    else if (str_eq_ci(verb, "touch"))  cmd_touch(arg);
    else if (str_eq_ci(verb, "mkdir") || str_eq_ci(verb, "md")) cmd_mkdir(arg);
    else if (str_eq_ci(verb, "rm") || str_eq_ci(verb, "del")) cmd_rm(arg);
    else if (str_eq_ci(verb, "cp") || str_eq_ci(verb, "copy")) cmd_cp(arg);
    else if (str_eq_ci(verb, "mv") || str_eq_ci(verb, "ren")) cmd_mv(arg);
    else if (str_eq_ci(verb, "stat"))   cmd_stat(arg);
    else if (str_eq_ci(verb, "df"))     cmd_df();
    else if (str_eq_ci(verb, "mount"))  cmd_mount(arg);
    else if (str_eq_ci(verb, "unmount") || str_eq_ci(verb, "umount")) cmd_unmount(arg);
    else if (str_eq_ci(verb, "lsblk"))  cmd_lsblk();
    else if (str_eq_ci(verb, "sync"))   cmd_sync();
    else {
        char buf[kLineCols];
        fmt_copy(buf, sizeof(buf), "Unknown command: ");
        fmt_append(buf, sizeof(buf), verb);
        fmt_append(buf, sizeof(buf), ". Type 'help'.");
        term_push_line(buf, LINE_MUTED);
    }
}

void on_term_paint(Window *win, int cx, int cy, int cw, int ch) {
    if (!g_term) return;
    const int bx = cx + kPadOuter;
    const int by = cy + kPadOuter;
    const int bw = cw - kPadOuter * 2;
    const int bh = ch - kPadOuter * 2;
    if (bw <= 20 || bh <= 20) return;

    gfx_fill_rect(bx, by, bw, bh, kTermBg);
    gfx_draw_rect(bx, by, bw, bh, GUI_COLOR_BORDER_INACT);

    const int tx = bx + kPadInner;
    const int ty = by + kPadInner;
    const int tw = bw - kPadInner * 2;
    const int th = bh - kPadInner * 2;
    if (tw <= 0 || th <= 0) return;

    int max_rows = th / kLineH;
    if (max_rows < 1) max_rows = 1;
    const int scroll_rows = (max_rows > 1) ? (max_rows - 1) : 0;
    const int show_count = (g_term->line_count < scroll_rows) ? g_term->line_count : scroll_rows;

    const GfxRect saved = gfx_get_clip();
    gfx_intersect_clip(tx, ty, tw, th);

    const int start_idx = (g_term->line_head - show_count + kScrollLines) % kScrollLines;
    int y = ty;
    for (int i = 0; i < show_count; ++i) {
        const int idx = (start_idx + i) % kScrollLines;
        const LineKind kind = static_cast<LineKind>(g_term->kinds[idx]);
        if (kind == LINE_PROMPT) {
            const char *pr = g_term->prompts[idx][0] ? g_term->prompts[idx] : "C:\\> ";
            gfx_draw_text_clipped(tx, y, tw, pr, GUI_COLOR_ACCENT, 1);
            const int pw = static_cast<int>(fmt_len(pr)) * kCharAdv;
            gfx_draw_text_clipped(tx + pw, y, tw - pw, g_term->lines[idx], GUI_COLOR_TEXT, 1);
        } else {
            const uint32_t fg = (kind == LINE_MUTED)  ? GUI_COLOR_TEXT_MUTED
                              : (kind == LINE_ACCENT) ? GUI_COLOR_ACCENT_LIGHT
                                                      : GUI_COLOR_TEXT;
            gfx_draw_text_clipped(tx, y, tw, g_term->lines[idx], fg, 1);
        }
        y += kLineH;
    }

    char prompt[28];
    current_prompt(prompt, sizeof(prompt));
    gfx_draw_text_clipped(tx, y, tw, prompt, GUI_COLOR_ACCENT, 1);
    const int prompt_w = static_cast<int>(fmt_len(prompt)) * kCharAdv;
    gfx_draw_text_clipped(tx + prompt_w, y, tw - prompt_w, g_term->input, GUI_COLOR_TEXT, 1);

    const bool focused = (gui_active_window() == win);
    const bool blink_on = ((pit_get_ticks() / 50ULL) & 1ULL) == 0ULL;
    if (focused && blink_on) {
        const int cur_x = tx + prompt_w + g_term->input_len * kCharAdv;
        if (cur_x + 7 <= tx + tw) {
            gfx_fill_rect(cur_x, y, 7, 9, GUI_COLOR_ACCENT);
        }
    }

    gfx_set_clip(saved.x, saved.y, saved.w, saved.h);
}

void on_term_key(Window *, const key_event_t *ev) {
    if (!g_term || !ev || !ev->pressed) return;

    if (ev->key == KEY_UP) {
        if (g_term->hist_count == 0) return;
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
        char prompt[28];
        current_prompt(prompt, sizeof(prompt));
        fmt_copy(cmd, sizeof(cmd), g_term->input);
        term_push_line(cmd, LINE_PROMPT, prompt);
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
    if (g_term_win) return g_term_win;
    if (!g_term) {
        g_term = new TermState();
        if (!g_term) return nullptr;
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
    if (!g_term_win) return nullptr;
    g_term_win->on_paint = on_term_paint;
    g_term_win->on_key = on_term_key;
    return g_term_win;
}

void apps_init(void) {
    Window *term = app_terminal_create();
    (void)app_calculator_create();
    (void)app_notes_create();
    (void)app_clock_create();
    (void)app_explorer_create();
    if (term) {
        gui_focus_window(term);
    }
}

void app_open_by_name(const char *name) {
    if (!name || name[0] == '\0') return;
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
    } else if (str_eq_ci(name, "explorer") || str_eq_ci(name, "files")) {
        target = "File Explorer";
    }
    if (!target) return;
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
    if (Window *exp = gui_find_window("File Explorer")) {
        exp->x = 260;
        exp->y = 140;
        gui_hide_window(exp);
    }
}
