#ifndef SWANOS_PS2_H
#define SWANOS_PS2_H

#include <stdint.h>
#include "drivers/input.h"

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

/* Legacy ring buffer constant kept for reference */
#define PS2_QUEUE_SIZE INPUT_QUEUE_SIZE

/* 8042 PS/2 controller helpers (src/drivers/ps2.c) */
int  ps2_wait_write(void);
int  ps2_wait_read(void);
void ps2_flush(void);
int  ps2_read_data(uint8_t *out);
int  ps2_read_kbd_data(uint8_t *out);
int  ps2_read_aux_data(uint8_t *out);
int  ps2_write_kbd(uint8_t byte);
int  ps2_write_mouse(uint8_t byte);
int  ps2_init(uint32_t screen_w, uint32_t screen_h);
int  ps2_mouse_ready(void);
uint8_t ps2_mouse_packet_size(void);

/* PS/2 keyboard driver (IRQ 1, src/drivers/keyboard.c) */
void kbd_init(void);

/* PS/2 mouse driver (IRQ 12, src/drivers/mouse.c) */
int  mouse_init(uint32_t screen_w, uint32_t screen_h);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_PS2_H */
