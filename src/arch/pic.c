#include "arch/irq.h"

#define PIC1_CMD     0x20
#define PIC1_DATA    0x21
#define PIC1_OFFSET  0x20 /* Vectors 32..39 (IRQ 0..7) */

#define PIC2_CMD     0xA0
#define PIC2_DATA    0xA1
#define PIC2_OFFSET  0x28 /* Vectors 40..47 (IRQ 8..15) */

#define PIC_EOI      0x20
#define PIC_READ_ISR 0x0B

#define ICW1_ICW4    0x01
#define ICW1_INIT    0x10
#define ICW4_8086    0x01

static irq_handler_t g_handlers[16] = {0};

static uint8_t pic_read_isr(uint16_t cmd_port) {
    io_outb(cmd_port, PIC_READ_ISR);
    return io_inb(cmd_port);
}

void pic_init(void) {
    /* ICW1: begin initialization sequence in cascade mode */
    io_outb(PIC1_CMD, ICW1_INIT | ICW1_ICW4);
    io_wait();
    io_outb(PIC2_CMD, ICW1_INIT | ICW1_ICW4);
    io_wait();

    /* ICW2: remap vector offsets away from CPU exceptions (0..31) */
    io_outb(PIC1_DATA, PIC1_OFFSET);
    io_wait();
    io_outb(PIC2_DATA, PIC2_OFFSET);
    io_wait();

    /* ICW3: configure master/slave cascade wiring via IRQ 2 */
    io_outb(PIC1_DATA, 0x04);
    io_wait();
    io_outb(PIC2_DATA, 0x02);
    io_wait();

    /* ICW4: 8086/88 mode */
    io_outb(PIC1_DATA, ICW4_8086);
    io_wait();
    io_outb(PIC2_DATA, ICW4_8086);
    io_wait();

    /* Mask all IRQ lines until specific drivers opt in */
    io_outb(PIC1_DATA, 0xFF);
    io_wait();
    io_outb(PIC2_DATA, 0xFF);
    io_wait();
}

void pic_set_mask(uint8_t irq) {
    if (irq >= 16U) {
        return;
    }

    uint16_t port;
    uint8_t bit;
    if (irq < 8U) {
        port = PIC1_DATA;
        bit = irq;
    } else {
        port = PIC2_DATA;
        bit = (uint8_t)(irq - 8U);
    }

    uint8_t mask = io_inb(port);
    mask = (uint8_t)(mask | (uint8_t)(1U << bit));
    io_outb(port, mask);
}

void pic_clear_mask(uint8_t irq) {
    if (irq >= 16U) {
        return;
    }

    /* Unmasking any slave IRQ requires cascade line IRQ 2 unmasked on master */
    if (irq >= 8U) {
        uint8_t master_mask = io_inb(PIC1_DATA);
        master_mask = (uint8_t)(master_mask & (uint8_t)~(1U << 2));
        io_outb(PIC1_DATA, master_mask);
    }

    uint16_t port;
    uint8_t bit;
    if (irq < 8U) {
        port = PIC1_DATA;
        bit = irq;
    } else {
        port = PIC2_DATA;
        bit = (uint8_t)(irq - 8U);
    }

    uint8_t mask = io_inb(port);
    mask = (uint8_t)(mask & (uint8_t)~(1U << bit));
    io_outb(port, mask);
}

void pic_send_eoi(uint8_t irq) {
    if (irq >= 16U) {
        return;
    }

    if (irq >= 8U) {
        io_outb(PIC2_CMD, PIC_EOI);
    }
    io_outb(PIC1_CMD, PIC_EOI);
}

void irq_register_handler(uint8_t irq, irq_handler_t handler) {
    if (irq >= 16U) {
        return;
    }
    g_handlers[irq] = handler;
}

void irq_dispatch(uint32_t irq) {
    if (irq >= 16U) {
        return;
    }

    /* Spurious IRQ 7 guard: ignore without EOI if master ISR bit 7 is clear */
    if (irq == 7U && (pic_read_isr(PIC1_CMD) & 0x80U) == 0U) {
        return;
    }

    /* Spurious IRQ 15 guard: EOI master only (cascade IRQ 2) if slave ISR bit 7 is clear */
    if (irq == 15U && (pic_read_isr(PIC2_CMD) & 0x80U) == 0U) {
        io_outb(PIC1_CMD, PIC_EOI);
        return;
    }

    irq_handler_t handler = g_handlers[irq];
    if (handler) {
        handler(irq);
    }

    pic_send_eoi((uint8_t)irq);
}
