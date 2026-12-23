#ifndef SWANOS_GUI_GFX_H
#define SWANOS_GUI_GFX_H

#include <stddef.h>
#include <stdint.h>

struct GfxRect {
    int x;
    int y;
    int w;
    int h;
};

/* Initialize graphics layer from active GOP framebuffer state. */
bool gfx_init(void);
int  gfx_width(void);
int  gfx_height(void);

/* Clipping control (always clamped to screen bounds). */
void    gfx_set_clip(int x, int y, int w, int h);
void    gfx_intersect_clip(int x, int y, int w, int h);
void    gfx_reset_clip(void);
GfxRect gfx_get_clip(void);

/* Drawing primitives (0x00RRGGBB colors, clipped to active clip rect). */
void gfx_clear(uint32_t color);
void gfx_put_pixel(int x, int y, uint32_t color);
void gfx_draw_hline(int x, int y, int w, uint32_t color);
void gfx_draw_vline(int x, int y, int h, uint32_t color);
void gfx_fill_rect(int x, int y, int w, int h, uint32_t color);
void gfx_draw_rect(int x, int y, int w, int h, uint32_t color);
void gfx_draw_line(int x0, int y0, int x1, int y1, uint32_t color);

/* Bitmap text using SwanOS 8x8 font (bit 0 = leftmost pixel). */
int  gfx_char_advance(int scale);
int  gfx_text_width(const char *str, int scale);
int  gfx_text_height(int scale);
void gfx_draw_char(int x, int y, char ch, uint32_t fg, int scale);
void gfx_draw_text(int x, int y, const char *str, uint32_t fg, int scale);
void gfx_draw_text_clipped(int x, int y, int max_w, const char *str, uint32_t fg, int scale);

/* Classic 12x18 crisp arrow software cursor drawn on top of the back buffer. */
void gfx_draw_cursor(int x, int y);

/* Present back buffer to visible GOP front buffer. */
void gfx_present(void);

/* Bounds-checked formatting helpers (zero libc dependency). */
size_t fmt_len(const char *s);
size_t fmt_copy(char *dst, size_t cap, const char *src);
size_t fmt_append(char *dst, size_t cap, const char *src);
size_t fmt_append_char(char *dst, size_t cap, char ch);
size_t fmt_u64_dec(char *dst, size_t cap, uint64_t value);
size_t fmt_append_u64_dec(char *dst, size_t cap, uint64_t value);
size_t fmt_append_u64_dec_pad(char *dst, size_t cap, uint64_t value, size_t min_width, char pad);
size_t fmt_u64_hex(char *dst, size_t cap, uint64_t value, bool prefix = true);
size_t fmt_append_u64_hex(char *dst, size_t cap, uint64_t value, bool prefix = true);
size_t fmt_i64_dec(char *dst, size_t cap, int64_t value);
size_t fmt_append_i64_dec(char *dst, size_t cap, int64_t value);

#endif /* SWANOS_GUI_GFX_H */
