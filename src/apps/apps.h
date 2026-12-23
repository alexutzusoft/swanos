#ifndef SWANOS_APPS_APPS_H
#define SWANOS_APPS_APPS_H

#include "gui/gui.h"

/* Initialize all built-in desktop applications. */
void apps_init(void);

/* Individual app window constructors. */
Window *app_terminal_create(void);
Window *app_calculator_create(void);
Window *app_notes_create(void);
Window *app_clock_create(void);

/* Open/restore and focus a window by name (case-insensitive).
 * Supported: welcome, status, terminal, calc/calculator, notes, clock. */
void app_open_by_name(const char *name);

/* Reset built-in app windows to their default desktop positions and visibility. */
void apps_reset_layout(void);

#endif /* SWANOS_APPS_APPS_H */
