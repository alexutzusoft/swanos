#include "gui/gfx.h"
#include "kernel/swanos.h"

namespace {

uint32_t *g_front  = nullptr;
uint32_t *g_back   = nullptr;
uint32_t *g_target = nullptr;
int       g_width  = 0;
int       g_height = 0;
uint32_t  g_ppsl   = 0;
uint32_t  g_format = SWANOS_GOP_FMT_BGRX;
GfxRect   g_clip   = {0, 0, 0, 0};

constexpr int      kFontW          = 8;
constexpr int      kFontH          = 8;
constexpr uint32_t kCursorOutline  = 0x000B0E14U;
constexpr uint32_t kCursorFill     = 0x00F2F5F9U;
constexpr int      kCursorW        = 12;
constexpr int      kCursorH        = 18;

// Classic crisp arrow pointer: 0 = transparent, 1 = dark outline, 2 = light fill.
constexpr uint8_t kCursorBitmap[kCursorH][kCursorW] = {
    {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, 2, 2, 1, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, 2, 2, 2, 1, 0, 0, 0, 0, 0, 0, 0},
    {1, 2, 2, 2, 2, 1, 0, 0, 0, 0, 0, 0},
    {1, 2, 2, 2, 2, 2, 1, 0, 0, 0, 0, 0},
    {1, 2, 2, 2, 2, 2, 2, 1, 0, 0, 0, 0},
    {1, 2, 2, 2, 2, 2, 2, 2, 1, 0, 0, 0},
    {1, 2, 2, 2, 2, 2, 2, 2, 2, 1, 0, 0},
    {1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 0},
    {1, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1},
    {1, 2, 2, 2, 1, 2, 2, 1, 0, 0, 0, 0},
    {1, 2, 2, 1, 0, 1, 2, 2, 1, 0, 0, 0},
    {1, 2, 1, 0, 0, 1, 2, 2, 1, 0, 0, 0},
    {1, 1, 0, 0, 0, 0, 1, 2, 2, 1, 0, 0},
    {0, 0, 0, 0, 0, 0, 1, 2, 2, 1, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0},
};

inline uint32_t encode_color(uint32_t rgb) {
    if (g_format == SWANOS_GOP_FMT_RGBX) {
        const uint32_t r = (rgb >> 16) & 0xFFU;
        const uint32_t g = rgb & 0x0000FF00U;
        const uint32_t b = (rgb & 0xFFU) << 16;
        return r | g | b;
    }
    return rgb & 0x00FFFFFFU;
}

inline void copy_dwords_fast(uint32_t *dst, const uint32_t *src, size_t count) {
    uint64_t       *d64 = reinterpret_cast<uint64_t *>(dst);
    const uint64_t *s64 = reinterpret_cast<const uint64_t *>(src);
    const size_t    qwords = count >> 1;
    for (size_t i = 0; i < qwords; ++i) {
        d64[i] = s64[i];
    }
    if (count & 1U) {
        dst[count - 1] = src[count - 1];
    }
}

inline void fill_dwords_fast(uint32_t *dst, uint32_t value, size_t count) {
    const uint64_t packed = static_cast<uint64_t>(value) | (static_cast<uint64_t>(value) << 32);
    uint64_t      *d64 = reinterpret_cast<uint64_t *>(dst);
    const size_t   qwords = count >> 1;
    for (size_t i = 0; i < qwords; ++i) {
        d64[i] = packed;
    }
    if (count & 1U) {
        dst[count - 1] = value;
    }
}

inline GfxRect clamp_to_bounds(int x, int y, int w, int h, const GfxRect &bounds) {
    if (w <= 0 || h <= 0 || bounds.w <= 0 || bounds.h <= 0) {
        return {0, 0, 0, 0};
    }
    const int x0 = (x > bounds.x) ? x : bounds.x;
    const int y0 = (y > bounds.y) ? y : bounds.y;
    const int bx1 = bounds.x + bounds.w;
    const int by1 = bounds.y + bounds.h;
    const int rx1 = x + w;
    const int ry1 = y + h;
    const int x1 = (rx1 < bx1) ? rx1 : bx1;
    const int y1 = (ry1 < by1) ? ry1 : by1;
    if (x1 <= x0 || y1 <= y0) {
        return {0, 0, 0, 0};
    }
    return {x0, y0, x1 - x0, y1 - y0};
}

} // namespace

bool gfx_init(void) {
    const uint64_t front = fb_get_front();
    const uint64_t back  = fb_get_backbuf();
    const uint32_t w     = fb_get_width();
    const uint32_t h     = fb_get_height();
    const uint32_t ppsl  = fb_get_ppsl();

    if (front == 0 || w == 0 || h == 0 || ppsl < w) {
        return false;
    }

    g_front  = reinterpret_cast<uint32_t *>(front);
    g_back   = reinterpret_cast<uint32_t *>(back);
    g_target = (g_back != nullptr) ? g_back : g_front;
    g_width  = static_cast<int>(w);
    g_height = static_cast<int>(h);
    g_ppsl   = ppsl;
    g_format = fb_get_pixel_format();
    gfx_reset_clip();
    return true;
}

int gfx_width(void) {
    return g_width;
}

int gfx_height(void) {
    return g_height;
}

void gfx_set_clip(int x, int y, int w, int h) {
    const GfxRect screen = {0, 0, g_width, g_height};
    g_clip = clamp_to_bounds(x, y, w, h, screen);
}

void gfx_intersect_clip(int x, int y, int w, int h) {
    g_clip = clamp_to_bounds(x, y, w, h, g_clip);
}

void gfx_reset_clip(void) {
    g_clip = {0, 0, g_width, g_height};
}

GfxRect gfx_get_clip(void) {
    return g_clip;
}

void gfx_clear(uint32_t color) {
    if (!g_target) {
        return;
    }
    const uint32_t enc = encode_color(color);
    const size_t total = static_cast<size_t>(g_ppsl) * static_cast<size_t>(g_height);
    if (g_ppsl == static_cast<uint32_t>(g_width)) {
        fill_dwords_fast(g_target, enc, total);
        return;
    }
    for (int y = 0; y < g_height; ++y) {
        fill_dwords_fast(g_target + static_cast<size_t>(y) * g_ppsl, enc,
                         static_cast<size_t>(g_width));
    }
}

void gfx_put_pixel(int x, int y, uint32_t color) {
    if (!g_target) {
        return;
    }
    if (x < g_clip.x || x >= g_clip.x + g_clip.w ||
        y < g_clip.y || y >= g_clip.y + g_clip.h) {
        return;
    }
    g_target[static_cast<size_t>(y) * g_ppsl + static_cast<size_t>(x)] = encode_color(color);
}

void gfx_draw_hline(int x, int y, int w, uint32_t color) {
    if (!g_target || w <= 0 || y < g_clip.y || y >= g_clip.y + g_clip.h) {
        return;
    }
    const int x0 = (x > g_clip.x) ? x : g_clip.x;
    const int cx1 = g_clip.x + g_clip.w;
    const int x1 = (x + w < cx1) ? (x + w) : cx1;
    if (x1 <= x0) {
        return;
    }
    const uint32_t enc = encode_color(color);
    uint32_t *row = g_target + static_cast<size_t>(y) * g_ppsl + static_cast<size_t>(x0);
    for (int i = 0; i < x1 - x0; ++i) {
        row[i] = enc;
    }
}

void gfx_draw_vline(int x, int y, int h, uint32_t color) {
    if (!g_target || h <= 0 || x < g_clip.x || x >= g_clip.x + g_clip.w) {
        return;
    }
    const int y0 = (y > g_clip.y) ? y : g_clip.y;
    const int cy1 = g_clip.y + g_clip.h;
    const int y1 = (y + h < cy1) ? (y + h) : cy1;
    if (y1 <= y0) {
        return;
    }
    const uint32_t enc = encode_color(color);
    uint32_t *p = g_target + static_cast<size_t>(y0) * g_ppsl + static_cast<size_t>(x);
    for (int row = y0; row < y1; ++row) {
        *p = enc;
        p += g_ppsl;
    }
}

void gfx_fill_rect(int x, int y, int w, int h, uint32_t color) {
    if (!g_target) {
        return;
    }
    const GfxRect r = clamp_to_bounds(x, y, w, h, g_clip);
    if (r.w <= 0 || r.h <= 0) {
        return;
    }
    const uint32_t enc = encode_color(color);
    uint32_t *row = g_target + static_cast<size_t>(r.y) * g_ppsl + static_cast<size_t>(r.x);
    for (int py = 0; py < r.h; ++py) {
        for (int px = 0; px < r.w; ++px) {
            row[px] = enc;
        }
        row += g_ppsl;
    }
}

void gfx_draw_rect(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) {
        return;
    }
    gfx_draw_hline(x, y, w, color);
    if (h > 1) {
        gfx_draw_hline(x, y + h - 1, w, color);
    }
    if (h > 2) {
        gfx_draw_vline(x, y + 1, h - 2, color);
        if (w > 1) {
            gfx_draw_vline(x + w - 1, y + 1, h - 2, color);
        }
    }
}

void gfx_draw_line(int x0, int y0, int x1, int y1, uint32_t color) {
    if (!g_target) {
        return;
    }
    const uint32_t enc = encode_color(color);
    int dx = (x1 >= x0) ? (x1 - x0) : (x0 - x1);
    const int sx = (x0 < x1) ? 1 : -1;
    int dy = (y1 >= y0) ? (y1 - y0) : (y0 - y1);
    dy = -dy;
    const int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    const int cx0 = g_clip.x;
    const int cy0 = g_clip.y;
    const int cx1 = g_clip.x + g_clip.w;
    const int cy1 = g_clip.y + g_clip.h;

    for (;;) {
        if (x0 >= cx0 && x0 < cx1 && y0 >= cy0 && y0 < cy1) {
            g_target[static_cast<size_t>(y0) * g_ppsl + static_cast<size_t>(x0)] = enc;
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int e2 = err * 2;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

int gfx_char_advance(int scale) {
    if (scale < 1) {
        scale = 1;
    }
    return kFontW * scale + scale;
}

int gfx_text_width(const char *str, int scale) {
    if (!str || !*str) {
        return 0;
    }
    if (scale < 1) {
        scale = 1;
    }
    const size_t n = fmt_len(str);
    return static_cast<int>(n) * gfx_char_advance(scale) - scale;
}

int gfx_text_height(int scale) {
    if (scale < 1) {
        scale = 1;
    }
    return kFontH * scale;
}

void gfx_draw_char(int x, int y, char ch, uint32_t fg, int scale) {
    if (!g_target || g_clip.w <= 0 || g_clip.h <= 0) {
        return;
    }
    if (scale < 1) {
        scale = 1;
    }
    uint8_t c = static_cast<uint8_t>(ch);
    if (c < 0x20U || c > 0x7EU) {
        c = static_cast<uint8_t>('?');
    }
    const uint8_t *glyph = &font_8x8[static_cast<size_t>(c - 0x20U) * 8U];
    const uint32_t enc = encode_color(fg);

    // Quick rejection if glyph bounding box is completely outside clip rect.
    const int gw = kFontW * scale;
    const int gh = kFontH * scale;
    if (x + gw <= g_clip.x || x >= g_clip.x + g_clip.w ||
        y + gh <= g_clip.y || y >= g_clip.y + g_clip.h) {
        return;
    }

    const int cx0 = g_clip.x;
    const int cy0 = g_clip.y;
    const int cx1 = g_clip.x + g_clip.w;
    const int cy1 = g_clip.y + g_clip.h;

    for (int row = 0; row < kFontH; ++row) {
        uint8_t bits = glyph[row];
        if (!bits) {
            continue;
        }
        const int py0 = y + row * scale;
        for (int col = 0; col < kFontW; ++col) {
            if (bits & 0x01U) {
                const int px0 = x + col * scale;
                if (scale == 1) {
                    if (px0 >= cx0 && px0 < cx1 && py0 >= cy0 && py0 < cy1) {
                        g_target[static_cast<size_t>(py0) * g_ppsl + static_cast<size_t>(px0)] = enc;
                    }
                } else {
                    const int rx0 = (px0 > cx0) ? px0 : cx0;
                    const int ry0 = (py0 > cy0) ? py0 : cy0;
                    const int rx1 = (px0 + scale < cx1) ? (px0 + scale) : cx1;
                    const int ry1 = (py0 + scale < cy1) ? (py0 + scale) : cy1;
                    for (int py = ry0; py < ry1; ++py) {
                        uint32_t *dst = g_target + static_cast<size_t>(py) * g_ppsl;
                        for (int px = rx0; px < rx1; ++px) {
                            dst[px] = enc;
                        }
                    }
                }
            }
            bits >>= 1;
        }
    }
}

void gfx_draw_text(int x, int y, const char *str, uint32_t fg, int scale) {
    if (!str) {
        return;
    }
    if (scale < 1) {
        scale = 1;
    }
    const int adv = gfx_char_advance(scale);
    int cx = x;
    for (const char *p = str; *p != '\0'; ++p) {
        gfx_draw_char(cx, y, *p, fg, scale);
        cx += adv;
    }
}

void gfx_draw_text_clipped(int x, int y, int max_w, const char *str, uint32_t fg, int scale) {
    if (!str || max_w <= 0) {
        return;
    }
    if (scale < 1) {
        scale = 1;
    }
    const GfxRect saved = g_clip;
    gfx_intersect_clip(x, y, max_w, kFontH * scale);
    const int adv = gfx_char_advance(scale);
    int cx = x;
    for (const char *p = str; *p != '\0'; ++p) {
        if (cx >= x + max_w) {
            break;
        }
        gfx_draw_char(cx, y, *p, fg, scale);
        cx += adv;
    }
    g_clip = saved;
}

void gfx_draw_cursor(int x, int y) {
    if (!g_target) {
        return;
    }
    const uint32_t out_c  = encode_color(kCursorOutline);
    const uint32_t fill_c = encode_color(kCursorFill);
    const GfxRect saved = g_clip;
    gfx_reset_clip();

    for (int row = 0; row < kCursorH; ++row) {
        const int py = y + row;
        if (py < 0 || py >= g_height) {
            continue;
        }
        uint32_t *dst = g_target + static_cast<size_t>(py) * g_ppsl;
        for (int col = 0; col < kCursorW; ++col) {
            const uint8_t px_type = kCursorBitmap[row][col];
            if (px_type == 0) {
                continue;
            }
            const int px = x + col;
            if (px < 0 || px >= g_width) {
                continue;
            }
            dst[px] = (px_type == 1) ? out_c : fill_c;
        }
    }

    g_clip = saved;
}

void gfx_present(void) {
    if (!g_back || !g_front || g_back == g_front) {
        return;
    }
    if (g_ppsl == static_cast<uint32_t>(g_width)) {
        const size_t total = static_cast<size_t>(g_ppsl) * static_cast<size_t>(g_height);
        copy_dwords_fast(g_front, g_back, total);
        return;
    }
    const size_t row_px = static_cast<size_t>(g_width);
    for (int y = 0; y < g_height; ++y) {
        const size_t off = static_cast<size_t>(y) * g_ppsl;
        copy_dwords_fast(g_front + off, g_back + off, row_px);
    }
}

/* -------------------------------------------------------------------------
 * Bounds-checked formatting helpers
 * ------------------------------------------------------------------------- */

size_t fmt_len(const char *s) {
    if (!s) {
        return 0;
    }
    size_t n = 0;
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

size_t fmt_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) {
        return 0;
    }
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    size_t i = 0;
    while (i + 1 < cap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
    return i;
}

size_t fmt_append(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) {
        return 0;
    }
    size_t cur = 0;
    while (cur < cap && dst[cur] != '\0') {
        ++cur;
    }
    if (cur >= cap) {
        dst[cap - 1] = '\0';
        return cap - 1;
    }
    if (!src) {
        return cur;
    }
    size_t j = 0;
    while (cur + 1 < cap && src[j] != '\0') {
        dst[cur++] = src[j++];
    }
    dst[cur] = '\0';
    return cur;
}

size_t fmt_append_char(char *dst, size_t cap, char ch) {
    if (!dst || cap == 0) {
        return 0;
    }
    size_t cur = 0;
    while (cur < cap && dst[cur] != '\0') {
        ++cur;
    }
    if (cur + 1 < cap) {
        dst[cur++] = ch;
    }
    dst[(cur < cap) ? cur : (cap - 1)] = '\0';
    return cur;
}

size_t fmt_u64_dec(char *dst, size_t cap, uint64_t value) {
    if (!dst || cap == 0) {
        return 0;
    }
    dst[0] = '\0';
    return fmt_append_u64_dec(dst, cap, value);
}

size_t fmt_append_u64_dec_pad(char *dst, size_t cap, uint64_t value, size_t min_width, char pad) {
    if (!dst || cap == 0) {
        return 0;
    }
    char rev[24];
    size_t len = 0;
    if (value == 0) {
        rev[len++] = '0';
    } else {
        while (value > 0 && len < sizeof(rev)) {
            rev[len++] = static_cast<char>('0' + (value % 10ULL));
            value /= 10ULL;
        }
    }
    size_t cur = 0;
    while (cur < cap && dst[cur] != '\0') {
        ++cur;
    }
    while (len < min_width && cur + 1 < cap) {
        dst[cur++] = pad;
        --min_width;
    }
    while (len > 0 && cur + 1 < cap) {
        dst[cur++] = rev[--len];
    }
    dst[(cur < cap) ? cur : (cap - 1)] = '\0';
    return cur;
}

size_t fmt_append_u64_dec(char *dst, size_t cap, uint64_t value) {
    return fmt_append_u64_dec_pad(dst, cap, value, 0, '0');
}

size_t fmt_u64_hex(char *dst, size_t cap, uint64_t value, bool prefix) {
    if (!dst || cap == 0) {
        return 0;
    }
    dst[0] = '\0';
    return fmt_append_u64_hex(dst, cap, value, prefix);
}

size_t fmt_append_u64_hex(char *dst, size_t cap, uint64_t value, bool prefix) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    if (!dst || cap == 0) {
        return 0;
    }
    if (prefix) {
        fmt_append(dst, cap, "0x");
    }
    char rev[16];
    size_t len = 0;
    if (value == 0) {
        rev[len++] = '0';
    } else {
        while (value > 0 && len < sizeof(rev)) {
            rev[len++] = kHex[value & 0xFU];
            value >>= 4;
        }
    }
    size_t cur = 0;
    while (cur < cap && dst[cur] != '\0') {
        ++cur;
    }
    while (len > 0 && cur + 1 < cap) {
        dst[cur++] = rev[--len];
    }
    dst[(cur < cap) ? cur : (cap - 1)] = '\0';
    return cur;
}

size_t fmt_i64_dec(char *dst, size_t cap, int64_t value) {
    if (!dst || cap == 0) {
        return 0;
    }
    dst[0] = '\0';
    return fmt_append_i64_dec(dst, cap, value);
}

size_t fmt_append_i64_dec(char *dst, size_t cap, int64_t value) {
    if (!dst || cap == 0) {
        return 0;
    }
    if (value < 0) {
        fmt_append_char(dst, cap, '-');
        const uint64_t mag = static_cast<uint64_t>(-(value + 1)) + 1ULL;
        return fmt_append_u64_dec(dst, cap, mag);
    }
    return fmt_append_u64_dec(dst, cap, static_cast<uint64_t>(value));
}
