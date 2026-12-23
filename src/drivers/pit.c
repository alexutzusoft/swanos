#include "arch/irq.h"

/* PIT Channel 0 ONLY — Channel 2 (0x42) and port 0x61 belong to timer.asm */
#define PIT_CH0_DATA      0x40
#define PIT_CMD_PORT      0x43
#define PIT_CH0_MODE3_CMD 0x36 /* Ch 0, lo/hi byte, mode 3 (square wave), binary */

#define PIT_BASE_HZ       1193182U
#define PIT_MIN_HZ        19U
#define PIT_MAX_HZ        1000U
#define PIT_DEFAULT_HZ    100U

static volatile uint64_t g_ticks = 0;
static uint32_t          g_hz    = 0;

static void pit_irq_handler(uint32_t irq) {
    (void)irq;
    ++g_ticks;
}

void pit_timer_init(uint32_t hz) {
    if (hz == 0U) {
        hz = PIT_DEFAULT_HZ;
    } else if (hz < PIT_MIN_HZ) {
        hz = PIT_MIN_HZ;
    } else if (hz > PIT_MAX_HZ) {
        hz = PIT_MAX_HZ;
    }

    uint32_t divisor = (PIT_BASE_HZ + (hz / 2U)) / hz;
    if (divisor < 1U) {
        divisor = 1U;
    } else if (divisor > 65535U) {
        divisor = 65535U;
    }

    g_ticks = 0;
    g_hz = hz;

    irq_register_handler(0, pit_irq_handler);

    io_outb(PIT_CMD_PORT, PIT_CH0_MODE3_CMD);
    io_outb(PIT_CH0_DATA, (uint8_t)(divisor & 0xFFU));
    io_outb(PIT_CH0_DATA, (uint8_t)((divisor >> 8) & 0xFFU));
}

uint64_t pit_get_ticks(void) {
    return g_ticks;
}

uint64_t pit_get_uptime_ms(void) {
    uint32_t hz = g_hz;
    if (hz == 0U) {
        return 0;
    }
    uint64_t ticks = g_ticks;
    return (ticks / hz) * 1000ULL + ((ticks % hz) * 1000ULL) / hz;
}

uint32_t pit_get_hz(void) {
    return g_hz;
}
