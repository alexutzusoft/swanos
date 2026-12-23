#ifndef SWANOS_IRQ_H
#define SWANOS_IRQ_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Port I/O helpers (implemented in src/arch/irq.asm) */
void     io_outb(uint16_t port, uint8_t value);
uint8_t  io_inb(uint16_t port);
void     io_outw(uint16_t port, uint16_t value);
uint16_t io_inw(uint16_t port);
void     io_outl(uint16_t port, uint32_t value);
uint32_t io_inl(uint16_t port);
void     io_wait(void);

/* CPU interrupt helpers (implemented in src/arch/irq.asm) */
void irq_enable(void);
void irq_disable(void);
void irq_halt_once(void);
void irq_install_stubs(void);

/* IRQ dispatcher (implemented in src/arch/pic.c) */
typedef void (*irq_handler_t)(uint32_t irq);
void irq_register_handler(uint8_t irq, irq_handler_t handler);
void irq_dispatch(uint32_t irq);

/* 8259 PIC control (implemented in src/arch/pic.c) */
void pic_init(void);
void pic_set_mask(uint8_t irq);
void pic_clear_mask(uint8_t irq);
void pic_send_eoi(uint8_t irq);

/* PIT Channel 0 timer (implemented in src/drivers/pit.c) */
void     pit_timer_init(uint32_t hz);
uint64_t pit_get_ticks(void);
uint64_t pit_get_uptime_ms(void);
uint32_t pit_get_hz(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_IRQ_H */
