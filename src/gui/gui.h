#ifndef SWANOS_GUI_GUI_H
#define SWANOS_GUI_GUI_H

#include <stdint.h>
#include "drivers/ps2.h"

/* SwanOS dark-slate palette (matches tests/run_tests.py EXPECTED_BG_RGB). */
constexpr uint32_t GUI_COLOR_BG           = 0x0010141CU;
constexpr uint32_t GUI_COLOR_WATERMARK    = 0x001C2433U;
constexpr uint32_t GUI_COLOR_SURFACE      = 0x00181E2AU;
constexpr uint32_t GUI_COLOR_SURFACE_ALT  = 0x00141924U;
constexpr uint32_t GUI_COLOR_TITLE_ACTIVE = 0x001F2737U;
constexpr uint32_t GUI_COLOR_TITLE_INACT  = 0x00151A24U;
constexpr uint32_t GUI_COLOR_BORDER_ACT   = 0x003B4C6AU;
constexpr uint32_t GUI_COLOR_BORDER_INACT = 0x00262E3FU;
constexpr uint32_t GUI_COLOR_ACCENT       = 0x0062AEFAU;
constexpr uint32_t GUI_COLOR_ACCENT_LIGHT = 0x00C6E2FFU;
constexpr uint32_t GUI_COLOR_ACCENT_DIM   = 0x00243752U;
constexpr uint32_t GUI_COLOR_TEXT         = 0x00F2F5F9U;
constexpr uint32_t GUI_COLOR_TEXT_MUTED   = 0x009AA7BDU;
constexpr uint32_t GUI_COLOR_TEXT_DIM     = 0x005E6B80U;
constexpr uint32_t GUI_COLOR_TASKBAR      = 0x00131823U;
constexpr uint32_t GUI_COLOR_CLOSE_HOVER  = 0x00C94A4AU;
constexpr uint32_t GUI_COLOR_BTN_BG       = 0x00212A3BU;
constexpr uint32_t GUI_COLOR_BTN_HOVER    = 0x002B374DU;
constexpr uint32_t GUI_COLOR_BTN_PRESS    = 0x0019202EU;
constexpr uint32_t GUI_COLOR_SHADOW       = 0x000A0D13U;

constexpr int GUI_MAX_WINDOWS = 16;
constexpr int GUI_MAX_WIDGETS = 24;
constexpr int GUI_TITLE_MAX   = 48;
constexpr int GUI_LABEL_MAX   = 64;
constexpr int GUI_TITLE_H     = 28;
constexpr int GUI_TASKBAR_H   = 34;
constexpr int GUI_CLOSE_W     = 28;

struct Window;

enum WidgetKind : uint8_t {
    WIDGET_NONE   = 0,
    WIDGET_LABEL  = 1,
    WIDGET_BUTTON = 2,
};

struct Widget {
    WidgetKind kind;
    int        x;
    int        y;
    int        w;
    int        h;
    char       text[GUI_LABEL_MAX];
    uint32_t   color;
    int        scale;
    void     (*on_click)(Window *win, void *user_data);
    void      *user_data;
    bool       enabled;
};

struct Window {
    int    id;
    int    x;
    int    y;
    int    w;
    int    h;
    char   title[GUI_TITLE_MAX];
    bool   visible;
    bool   closable;
    bool   minimized;
    Widget widgets[GUI_MAX_WIDGETS];
    int    widget_count;
    void (*on_paint)(Window *win, int cx, int cy, int cw, int ch);
    void (*on_key)(Window *win, const key_event_t *ev);
    void (*on_mouse)(Window *win, int lx, int ly, uint8_t buttons, uint8_t prev_buttons);
    void  *user_data;
};

/* Window manager lifecycle. */
bool gui_init(void);
void gui_mark_dirty(void);
void gui_render(void);

/* Window creation & z-order management. */
Window *gui_create_window(const char *title, int x, int y, int w, int h, bool closable = true);
void    gui_focus_window(Window *win);
void    gui_show_window(Window *win);
void    gui_hide_window(Window *win);
void    gui_launch_or_focus(Window *win);
Window *gui_find_window(const char *title);
Window *gui_active_window(void);

/* Basic child widgets (coordinates relative to window client area). */
Widget *gui_add_label(Window *win, int x, int y, const char *text,
                      uint32_t color = GUI_COLOR_TEXT, int scale = 1);
Widget *gui_add_button(Window *win, int x, int y, int w, int h, const char *label,
                       void (*on_click)(Window *win, void *user_data),
                       void *user_data = nullptr);
void    gui_set_widget_text(Widget *widget, const char *text);

/* Input routing from kernel_c_poll(). */
void gui_on_key(const key_event_t *ev);
void gui_on_mouse(int x, int y, uint8_t buttons);

extern "C" int gui_is_active(void);

#endif /* SWANOS_GUI_GUI_H */
