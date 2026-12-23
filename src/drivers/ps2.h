#ifndef SWANOS_PS2_H
#define SWANOS_PS2_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard 8042 PS/2 controller ports */
#define PS2_DATA   0x60U
#define PS2_STATUS 0x64U
#define PS2_CMD    0x64U

/* 8042 status register bits */
#define PS2_SR_OBF 0x01U /* Output buffer full (data ready to read) */
#define PS2_SR_IBF 0x02U /* Input buffer full (busy, do not write) */
#define PS2_SR_AUX 0x20U /* Byte in output buffer is from aux/mouse port */

/* Ring buffer capacity (power of two) */
#define PS2_QUEUE_SIZE 128U

/* Keyboard modifier bitmask */
#define KEY_MOD_SHIFT (1U << 0)
#define KEY_MOD_CTRL  (1U << 1)
#define KEY_MOD_ALT   (1U << 2)
#define KEY_MOD_CAPS  (1U << 3)

/* Extended / special key codes (non-overlapping with Set 1 0x00..0x7F) */
#define KEY_UP     0x80U
#define KEY_DOWN   0x81U
#define KEY_LEFT   0x82U
#define KEY_RIGHT  0x83U
#define KEY_HOME   0x84U
#define KEY_END    0x85U
#define KEY_PGUP   0x86U
#define KEY_PGDN   0x87U
#define KEY_DELETE 0x88U
#define KEY_INSERT 0x89U

/* Mouse button bitmask */
#define MOUSE_BTN_LEFT   (1U << 0)
#define MOUSE_BTN_RIGHT  (1U << 1)
#define MOUSE_BTN_MIDDLE (1U << 2)

typedef struct {
    uint8_t key;
    char    ascii;
    uint8_t modifiers;
    uint8_t pressed;
} key_event_t;

typedef struct {
    int32_t x;
    int32_t y;
    uint8_t buttons;
} mouse_state_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
    uint8_t buttons;
} mouse_event_t;

/* 8042 PS/2 controller helpers (src/drivers/ps2.c) */
int  ps2_wait_write(void);
int  ps2_wait_read(void);
void ps2_flush(void);
int  ps2_read_data(uint8_t *out);
int  ps2_write_mouse(uint8_t byte);
int  ps2_init(uint32_t screen_w, uint32_t screen_h);
int  ps2_mouse_ready(void);

/* PS/2 keyboard driver (IRQ 1, src/drivers/keyboard.c) */
void    kbd_init(void);
int     kbd_poll_event(key_event_t *out);
int     kbd_poll_char(char *out);
uint8_t kbd_get_modifiers(void);

/* PS/2 mouse driver (IRQ 12, src/drivers/mouse.c) */
int  mouse_init(uint32_t screen_w, uint32_t screen_h);
void mouse_get_state(mouse_state_t *out);
int  mouse_poll_event(mouse_event_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_PS2_H */
