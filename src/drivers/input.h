#ifndef SWANOS_INPUT_H
#define SWANOS_INPUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Unified ring buffer capacity (power of two) */
#define INPUT_QUEUE_SIZE 128U

/* Keyboard modifier bitmask (compatible with legacy ps2.h values) */
#define KEY_MOD_SHIFT  (1U << 0)
#define KEY_MOD_CTRL   (1U << 1)
#define KEY_MOD_ALT    (1U << 2)
#define KEY_MOD_CAPS   (1U << 3)
#define KEY_MOD_NUM    (1U << 4)
#define KEY_MOD_SCROLL (1U << 5)

/* Lock LED bitmask (matches USB HID LED Output report bits 0..2) */
#define INPUT_LED_NUM    (1U << 0)
#define INPUT_LED_CAPS   (1U << 1)
#define INPUT_LED_SCROLL (1U << 2)

/* Extended / special key codes (non-overlapping with Set 1 0x00..0x7F) */
#define KEY_UP         0x80U
#define KEY_DOWN       0x81U
#define KEY_LEFT       0x82U
#define KEY_RIGHT      0x83U
#define KEY_HOME       0x84U
#define KEY_END        0x85U
#define KEY_PGUP       0x86U
#define KEY_PGDN       0x87U
#define KEY_DELETE     0x88U
#define KEY_INSERT     0x89U
#define KEY_F1         0x8AU
#define KEY_F2         0x8BU
#define KEY_F3         0x8CU
#define KEY_F4         0x8DU
#define KEY_F5         0x8EU
#define KEY_F6         0x8FU
#define KEY_F7         0x90U
#define KEY_F8         0x91U
#define KEY_F9         0x92U
#define KEY_F10        0x93U
#define KEY_F11        0x94U
#define KEY_F12        0x95U
#define KEY_NUMLOCK    0x96U
#define KEY_SCROLLLOCK 0x97U
#define KEY_CAPSLOCK   0x98U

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
    int32_t wheel;
} mouse_state_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
    uint8_t buttons;
    int32_t wheel;
} mouse_event_t;

typedef void (*input_led_listener_t)(uint8_t led_mask);

/* Lifecycle & polling (src/drivers/input.c) */
void input_init(uint32_t screen_w, uint32_t screen_h);
void input_poll(void);

/* Producer API used by PS/2 and USB drivers */
void    input_push_key(key_event_t ev);
void    input_push_mouse_rel(int32_t dx, int32_t dy, int32_t wheel, uint8_t buttons);
void    input_push_mouse_abs(int32_t x, int32_t y, int32_t wheel, uint8_t buttons);
void    input_set_ps2_modifiers(uint8_t mods_no_locks);
void    input_set_usb_modifiers(uint8_t mods_no_locks);
uint8_t input_toggle_lock(uint8_t lock_mod_bit);
uint8_t input_get_lock_leds(void);
void    input_register_led_listener(input_led_listener_t cb);

/* Consumer API (compatible with existing GUI & apps) */
int     kbd_poll_event(key_event_t *out);
int     kbd_poll_char(char *out);
uint8_t kbd_get_modifiers(void);
void    mouse_get_state(mouse_state_t *out);
int     mouse_poll_event(mouse_event_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_INPUT_H */
