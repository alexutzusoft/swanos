#include "arch/irq.h"
#include "drivers/input.h"

#define INPUT_QUEUE_MASK   (INPUT_QUEUE_SIZE - 1U)
#define INPUT_MAX_LEDS     4U
#define REPEAT_DELAY_MS    450ULL
#define REPEAT_INTERVAL_MS 50ULL

#define NON_LOCK_MOD_MASK  (KEY_MOD_SHIFT | KEY_MOD_CTRL | KEY_MOD_ALT)
#define LOCK_MOD_MASK      (KEY_MOD_CAPS | KEY_MOD_NUM | KEY_MOD_SCROLL)

static key_event_t       g_kbd_queue[INPUT_QUEUE_SIZE];
static volatile uint32_t g_kbd_head = 0;
static volatile uint32_t g_kbd_tail = 0;

static mouse_event_t     g_mouse_queue[INPUT_QUEUE_SIZE];
static volatile uint32_t g_mouse_head = 0;
static volatile uint32_t g_mouse_tail = 0;

static mouse_state_t     g_mouse_state = {0, 0, 0, 0};
static volatile uint32_t g_mouse_seq   = 0;

static int32_t g_max_x = 0;
static int32_t g_max_y = 0;

static volatile uint8_t g_ps2_mods  = 0;
static volatile uint8_t g_usb_mods  = 0;
static volatile uint8_t g_lock_mods = 0U;

static input_led_listener_t g_led_listeners[INPUT_MAX_LEDS];
static uint32_t             g_led_listener_count = 0;
static volatile uint8_t     g_last_notified_leds = 0xFFU;

/* Software key repeat state (single last pressed non-lock key) */
static volatile uint8_t  g_repeat_active = 0;
static key_event_t       g_repeat_ev;
static volatile uint64_t g_repeat_next_ms = 0;

static inline uint64_t input_irq_save(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void input_irq_restore(uint64_t flags) {
    __asm__ volatile("push %0; popfq" : : "r"(flags) : "memory", "cc");
}

static uint8_t compute_leds_from_mods(uint8_t lock_mods) {
    uint8_t leds = 0;
    if (lock_mods & KEY_MOD_NUM)    leds |= INPUT_LED_NUM;
    if (lock_mods & KEY_MOD_CAPS)   leds |= INPUT_LED_CAPS;
    if (lock_mods & KEY_MOD_SCROLL) leds |= INPUT_LED_SCROLL;
    return leds;
}

static int is_lock_key(uint8_t key) {
    return key == KEY_CAPSLOCK || key == KEY_NUMLOCK || key == KEY_SCROLLLOCK;
}

static void kbd_enqueue_locked(key_event_t ev) {
    uint32_t head = g_kbd_head;
    uint32_t next = (head + 1U) & INPUT_QUEUE_MASK;
    if (next == g_kbd_tail) {
        return;
    }
    g_kbd_queue[head] = ev;
    __asm__ volatile("" ::: "memory");
    g_kbd_head = next;
}

static void mouse_enqueue_locked(mouse_event_t ev) {
    uint32_t head = g_mouse_head;
    uint32_t next = (head + 1U) & INPUT_QUEUE_MASK;
    if (next == g_mouse_tail) {
        return;
    }
    g_mouse_queue[head] = ev;
    __asm__ volatile("" ::: "memory");
    g_mouse_head = next;
}

void input_init(uint32_t screen_w, uint32_t screen_h) {
    uint64_t flags = input_irq_save();
    g_kbd_head = 0;
    g_kbd_tail = 0;
    g_mouse_head = 0;
    g_mouse_tail = 0;
    g_mouse_seq = 0;
    g_max_x = (screen_w > 0U) ? (int32_t)(screen_w - 1U) : 0;
    g_max_y = (screen_h > 0U) ? (int32_t)(screen_h - 1U) : 0;
    g_mouse_state.x = (int32_t)(screen_w / 2U);
    g_mouse_state.y = (int32_t)(screen_h / 2U);
    g_mouse_state.buttons = 0;
    g_mouse_state.wheel = 0;
    g_ps2_mods = 0;
    g_usb_mods = 0;
    g_lock_mods = 0U;
    g_led_listener_count = 0;
    g_last_notified_leds = 0xFFU;
    g_repeat_active = 0;
    g_repeat_next_ms = 0;
    input_irq_restore(flags);
}

void input_set_ps2_modifiers(uint8_t mods_no_locks) {
    uint64_t flags = input_irq_save();
    g_ps2_mods = (uint8_t)(mods_no_locks & NON_LOCK_MOD_MASK);
    input_irq_restore(flags);
}

void input_set_usb_modifiers(uint8_t mods_no_locks) {
    uint64_t flags = input_irq_save();
    g_usb_mods = (uint8_t)(mods_no_locks & NON_LOCK_MOD_MASK);
    input_irq_restore(flags);
}

uint8_t input_toggle_lock(uint8_t lock_mod_bit) {
    uint64_t flags = input_irq_save();
    g_lock_mods ^= (uint8_t)(lock_mod_bit & LOCK_MOD_MASK);
    uint8_t cur = (uint8_t)(g_ps2_mods | g_usb_mods | g_lock_mods);
    input_irq_restore(flags);
    return cur;
}

uint8_t input_get_lock_leds(void) {
    return compute_leds_from_mods(g_lock_mods);
}

uint8_t kbd_get_modifiers(void) {
    return (uint8_t)(g_ps2_mods | g_usb_mods | g_lock_mods);
}

void input_register_led_listener(input_led_listener_t cb) {
    if (!cb) {
        return;
    }
    if (g_led_listener_count < INPUT_MAX_LEDS) {
        g_led_listeners[g_led_listener_count++] = cb;
        g_last_notified_leds = 0xFFU; /* Force sync on next input_poll */
    }
}

void input_push_key(key_event_t ev) {
    uint64_t flags = input_irq_save();
    ev.modifiers = (uint8_t)(g_ps2_mods | g_usb_mods | g_lock_mods);
    kbd_enqueue_locked(ev);

    if (!is_lock_key(ev.key) && ev.key != 0U) {
        if (ev.pressed) {
            g_repeat_active = 1U;
            g_repeat_ev = ev;
            g_repeat_next_ms = pit_get_uptime_ms() + REPEAT_DELAY_MS;
        } else if (g_repeat_active && g_repeat_ev.key == ev.key) {
            g_repeat_active = 0U;
        }
    }
    input_irq_restore(flags);
}

void input_push_mouse_rel(int32_t dx, int32_t dy, int32_t wheel, uint8_t buttons) {
    uint64_t flags = input_irq_save();
    int32_t nx = g_mouse_state.x + dx;
    int32_t ny = g_mouse_state.y + dy;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > g_max_x) nx = g_max_x;
    if (ny > g_max_y) ny = g_max_y;

    g_mouse_seq++;
    __asm__ volatile("" ::: "memory");
    g_mouse_state.x = nx;
    g_mouse_state.y = ny;
    g_mouse_state.buttons = (uint8_t)(buttons & 0x07U);
    g_mouse_state.wheel += wheel;
    __asm__ volatile("" ::: "memory");
    g_mouse_seq++;

    mouse_event_t ev;
    ev.x = nx;
    ev.y = ny;
    ev.dx = dx;
    ev.dy = dy;
    ev.buttons = (uint8_t)(buttons & 0x07U);
    ev.wheel = wheel;
    mouse_enqueue_locked(ev);
    input_irq_restore(flags);
}

void input_push_mouse_abs(int32_t x, int32_t y, int32_t wheel, uint8_t buttons) {
    uint64_t flags = input_irq_save();
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > g_max_x) x = g_max_x;
    if (y > g_max_y) y = g_max_y;

    int32_t dx = x - g_mouse_state.x;
    int32_t dy = y - g_mouse_state.y;

    g_mouse_seq++;
    __asm__ volatile("" ::: "memory");
    g_mouse_state.x = x;
    g_mouse_state.y = y;
    g_mouse_state.buttons = (uint8_t)(buttons & 0x07U);
    g_mouse_state.wheel += wheel;
    __asm__ volatile("" ::: "memory");
    g_mouse_seq++;

    mouse_event_t ev;
    ev.x = x;
    ev.y = y;
    ev.dx = dx;
    ev.dy = dy;
    ev.buttons = (uint8_t)(buttons & 0x07U);
    ev.wheel = wheel;
    mouse_enqueue_locked(ev);
    input_irq_restore(flags);
}

void input_poll(void) {
    uint64_t now = pit_get_uptime_ms();

    /* Software key repeat */
    uint64_t flags = input_irq_save();
    if (g_repeat_active && now >= g_repeat_next_ms) {
        key_event_t ev = g_repeat_ev;
        ev.modifiers = (uint8_t)(g_ps2_mods | g_usb_mods | g_lock_mods);
        ev.pressed = 1U;
        kbd_enqueue_locked(ev);
        g_repeat_next_ms = now + REPEAT_INTERVAL_MS;
    }
    input_irq_restore(flags);

    /* Sync lock LEDs to all registered keyboard listeners (outside IRQ context) */
    uint8_t leds = input_get_lock_leds();
    if (leds != g_last_notified_leds) {
        g_last_notified_leds = leds;
        for (uint32_t i = 0; i < g_led_listener_count; ++i) {
            if (g_led_listeners[i]) {
                g_led_listeners[i](leds);
            }
        }
    }
}

int kbd_poll_event(key_event_t *out) {
    if (!out) {
        return 0;
    }
    uint32_t tail = g_kbd_tail;
    if (tail == g_kbd_head) {
        return 0;
    }
    __asm__ volatile("" ::: "memory");
    *out = g_kbd_queue[tail];
    __asm__ volatile("" ::: "memory");
    g_kbd_tail = (tail + 1U) & INPUT_QUEUE_MASK;
    return 1;
}

int kbd_poll_char(char *out) {
    if (!out) {
        return 0;
    }
    key_event_t ev;
    while (kbd_poll_event(&ev)) {
        if (ev.pressed && ev.ascii != '\0') {
            *out = ev.ascii;
            return 1;
        }
    }
    return 0;
}

void mouse_get_state(mouse_state_t *out) {
    if (!out) {
        return;
    }
    for (;;) {
        uint32_t s1 = g_mouse_seq;
        if ((s1 & 1U) != 0U) {
            continue;
        }
        __asm__ volatile("" ::: "memory");
        mouse_state_t snap = g_mouse_state;
        __asm__ volatile("" ::: "memory");
        uint32_t s2 = g_mouse_seq;
        if (s1 == s2) {
            *out = snap;
            return;
        }
    }
}

int mouse_poll_event(mouse_event_t *out) {
    if (!out) {
        return 0;
    }
    uint32_t tail = g_mouse_tail;
    if (tail == g_mouse_head) {
        return 0;
    }
    __asm__ volatile("" ::: "memory");
    *out = g_mouse_queue[tail];
    __asm__ volatile("" ::: "memory");
    g_mouse_tail = (tail + 1U) & INPUT_QUEUE_MASK;
    return 1;
}
