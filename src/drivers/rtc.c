#include "drivers/rtc.h"

#include "arch/irq.h"
#include "kernel/swanos.h"

#include <stddef.h>

/* MC146818-compatible CMOS/RTC I/O ports and registers */
#define CMOS_ADDR_PORT          0x70U
#define CMOS_DATA_PORT          0x71U

#define RTC_REG_SEC             0x00U
#define RTC_REG_MIN             0x02U
#define RTC_REG_HOUR            0x04U
#define RTC_REG_DAY             0x07U
#define RTC_REG_MONTH           0x08U
#define RTC_REG_YEAR            0x09U
#define RTC_REG_A               0x0AU
#define RTC_REG_B               0x0BU
#define RTC_REG_C               0x0CU
#define RTC_REG_CENTURY_DEFAULT 0x32U

#define RTC_A_UIP               0x80U /* Update-In-Progress */

#define RTC_B_24H               0x02U /* 1 = 24-hour mode, 0 = 12-hour mode */
#define RTC_B_BINARY            0x04U /* 1 = binary, 0 = BCD */
#define RTC_B_UIE               0x10U /* Update-Ended Interrupt Enable (1 Hz) */
#define RTC_B_AIE               0x20U /* Alarm Interrupt Enable */
#define RTC_B_PIE               0x40U /* Periodic Interrupt Enable */
#define RTC_B_SET               0x80U /* 1 = freeze updates for setting time */

#define RTC_C_UF                0x10U /* Update-Ended Interrupt Flag */

#define RTC_UIP_WAIT_LIMIT      100000U
#define RTC_READ_RETRIES        16U
#define RTC_IRQ_LINE            8U
#define FADT_CENTURY_OFFSET     108U

typedef struct __attribute__((packed)) {
    char     signature[8]; /* "RSD PTR " */
    uint8_t  checksum;
    char     oem_id[6];
    uint8_t  revision;
    uint32_t rsdt_addr;
    uint32_t length;
    uint64_t xsdt_addr;
    uint8_t  ext_checksum;
    uint8_t  reserved[3];
} rtc_acpi_rsdp_t;

typedef struct __attribute__((packed)) {
    char     signature[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oem_id[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_rev;
} rtc_acpi_sdt_hdr_t;

typedef struct {
    uint8_t sec;
    uint8_t min;
    uint8_t hour;
    uint8_t day;
    uint8_t month;
    uint8_t year;
    uint8_t century;
} rtc_raw_t;

static volatile uint32_t g_seq         = 0U;
static volatile uint64_t g_rtc_ticks   = 0ULL;
static rtc_time_t        g_current     = {0};
static uint8_t           g_century_reg = 0U;
static bool              g_ready       = false;

static inline uint8_t cmos_read(uint8_t reg) {
    /* Bit 7 clear keeps NMI enabled. */
    io_outb(CMOS_ADDR_PORT, (uint8_t)(reg & 0x7FU));
    return io_inb(CMOS_DATA_PORT);
}

static inline void cmos_write(uint8_t reg, uint8_t value) {
    io_outb(CMOS_ADDR_PORT, (uint8_t)(reg & 0x7FU));
    io_outb(CMOS_DATA_PORT, value);
}

static bool is_valid_century_reg(uint8_t reg) {
    return reg != 0U && reg < 0x80U && !(reg >= 0x0AU && reg <= 0x0DU);
}

static int acpi_sig_eq(const char *a, const char *b, uint32_t n) {
    for (uint32_t i = 0U; i < n; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static int acpi_checksum_ok(const uint8_t *buf, uint32_t len) {
    uint8_t sum = 0U;
    for (uint32_t i = 0U; i < len; ++i) {
        sum = (uint8_t)(sum + buf[i]);
    }
    return sum == 0U;
}

static int ensure_mapped(uint64_t phys, uint64_t len) {
    if (phys == 0ULL || len == 0ULL || len > (4ULL * 1024ULL * 1024ULL) ||
        phys > (UINT64_MAX - len)) {
        return 0;
    }
    uint64_t start = phys & ~(SWANOS_PAGE_SIZE - 1ULL);
    uint64_t end   = (phys + len + SWANOS_PAGE_SIZE - 1ULL) & ~(SWANOS_PAGE_SIZE - 1ULL);
    for (uint64_t addr = start; addr < end; addr += SWANOS_PAGE_SIZE) {
        if (vmm_virt_to_phys(addr) == 0ULL) {
            if (!vmm_map_page(addr, addr, VMM_PTE_PRESENT | VMM_PTE_WRITABLE)) {
                return 0;
            }
        }
    }
    return 1;
}

static uint8_t extract_fadt_century_from_table(uint64_t table_phys) {
    if (!ensure_mapped(table_phys, sizeof(rtc_acpi_sdt_hdr_t))) {
        return 0U;
    }
    const rtc_acpi_sdt_hdr_t *hdr = (const rtc_acpi_sdt_hdr_t *)(uintptr_t)table_phys;
    if (hdr->length < sizeof(rtc_acpi_sdt_hdr_t) || hdr->length > (1024U * 1024U)) {
        return 0U;
    }
    if (!acpi_sig_eq(hdr->signature, "FACP", 4U)) {
        return 0U;
    }
    if (!ensure_mapped(table_phys, hdr->length)) {
        return 0U;
    }
    if (!acpi_checksum_ok((const uint8_t *)(uintptr_t)table_phys, hdr->length)) {
        return 0U;
    }
    if (hdr->length <= FADT_CENTURY_OFFSET) {
        return 0U;
    }
    const uint8_t *bytes = (const uint8_t *)(uintptr_t)table_phys;
    uint8_t century_reg = bytes[FADT_CENTURY_OFFSET];
    return is_valid_century_reg(century_reg) ? century_reg : 0U;
}

static uint8_t find_fadt_century_reg(void) {
    uint64_t rsdp_phys = boot_get_acpi_rsdp();
    if (!ensure_mapped(rsdp_phys, 20ULL)) {
        return 0U;
    }

    const rtc_acpi_rsdp_t *rsdp = (const rtc_acpi_rsdp_t *)(uintptr_t)rsdp_phys;
    if (!acpi_sig_eq(rsdp->signature, "RSD PTR ", 8U)) {
        return 0U;
    }
    if (!acpi_checksum_ok((const uint8_t *)(uintptr_t)rsdp_phys, 20U)) {
        return 0U;
    }

    /* Prefer XSDT when ACPI 2.0+ RSDP is valid. */
    if (rsdp->revision >= 2U) {
        if (!ensure_mapped(rsdp_phys, 36ULL)) {
            return 0U;
        }
        if (rsdp->length >= 36U && rsdp->length <= 4096U &&
            ensure_mapped(rsdp_phys, rsdp->length) &&
            acpi_checksum_ok((const uint8_t *)(uintptr_t)rsdp_phys, rsdp->length) &&
            rsdp->xsdt_addr != 0ULL) {
            uint64_t xsdt_phys = rsdp->xsdt_addr;
            if (ensure_mapped(xsdt_phys, sizeof(rtc_acpi_sdt_hdr_t))) {
                const rtc_acpi_sdt_hdr_t *xsdt =
                    (const rtc_acpi_sdt_hdr_t *)(uintptr_t)xsdt_phys;
                if (acpi_sig_eq(xsdt->signature, "XSDT", 4U) &&
                    xsdt->length >= sizeof(rtc_acpi_sdt_hdr_t) &&
                    xsdt->length <= (1024U * 1024U) &&
                    ensure_mapped(xsdt_phys, xsdt->length) &&
                    acpi_checksum_ok((const uint8_t *)(uintptr_t)xsdt_phys, xsdt->length)) {
                    uint32_t entries =
                        (xsdt->length - (uint32_t)sizeof(rtc_acpi_sdt_hdr_t)) / 8U;
                    const uint8_t *p =
                        (const uint8_t *)(uintptr_t)(xsdt_phys + sizeof(rtc_acpi_sdt_hdr_t));
                    for (uint32_t i = 0U; i < entries; ++i) {
                        uint64_t tbl = 0ULL;
                        for (uint32_t b = 0U; b < 8U; ++b) {
                            tbl |= ((uint64_t)p[i * 8U + b]) << (b * 8U);
                        }
                        uint8_t reg = extract_fadt_century_from_table(tbl);
                        if (reg != 0U) {
                            return reg;
                        }
                    }
                    return 0U;
                }
            }
        }
    }

    /* Fall back to 32-bit RSDT. */
    if (rsdp->rsdt_addr == 0U) {
        return 0U;
    }
    uint64_t rsdt_phys = (uint64_t)rsdp->rsdt_addr;
    if (!ensure_mapped(rsdt_phys, sizeof(rtc_acpi_sdt_hdr_t))) {
        return 0U;
    }
    const rtc_acpi_sdt_hdr_t *rsdt = (const rtc_acpi_sdt_hdr_t *)(uintptr_t)rsdt_phys;
    if (!acpi_sig_eq(rsdt->signature, "RSDT", 4U) ||
        rsdt->length < sizeof(rtc_acpi_sdt_hdr_t) ||
        rsdt->length > (1024U * 1024U) ||
        !ensure_mapped(rsdt_phys, rsdt->length) ||
        !acpi_checksum_ok((const uint8_t *)(uintptr_t)rsdt_phys, rsdt->length)) {
        return 0U;
    }
    uint32_t entries = (rsdt->length - (uint32_t)sizeof(rtc_acpi_sdt_hdr_t)) / 4U;
    const uint8_t *p = (const uint8_t *)(uintptr_t)(rsdt_phys + sizeof(rtc_acpi_sdt_hdr_t));
    for (uint32_t i = 0U; i < entries; ++i) {
        uint32_t tbl = (uint32_t)p[i * 4U] |
                       ((uint32_t)p[i * 4U + 1U] << 8) |
                       ((uint32_t)p[i * 4U + 2U] << 16) |
                       ((uint32_t)p[i * 4U + 3U] << 24);
        uint8_t reg = extract_fadt_century_from_table((uint64_t)tbl);
        if (reg != 0U) {
            return reg;
        }
    }
    return 0U;
}

static bool bcd_to_bin(uint8_t raw, uint8_t *out) {
    uint8_t hi = (uint8_t)(raw >> 4);
    uint8_t lo = (uint8_t)(raw & 0x0FU);
    if (hi > 9U || lo > 9U) {
        return false;
    }
    *out = (uint8_t)(hi * 10U + lo);
    return true;
}

static bool wait_uip_clear(void) {
    for (uint32_t i = 0U; i < RTC_UIP_WAIT_LIMIT; ++i) {
        if ((cmos_read(RTC_REG_A) & RTC_A_UIP) == 0U) {
            return true;
        }
    }
    return false;
}

static void read_raw(uint8_t century_reg, rtc_raw_t *out) {
    out->sec     = cmos_read(RTC_REG_SEC);
    out->min     = cmos_read(RTC_REG_MIN);
    out->hour    = cmos_read(RTC_REG_HOUR);
    out->day     = cmos_read(RTC_REG_DAY);
    out->month   = cmos_read(RTC_REG_MONTH);
    out->year    = cmos_read(RTC_REG_YEAR);
    out->century = (century_reg != 0U) ? cmos_read(century_reg) : 0U;
}

static bool raw_equal(const rtc_raw_t *a, const rtc_raw_t *b) {
    return a->sec == b->sec &&
           a->min == b->min &&
           a->hour == b->hour &&
           a->day == b->day &&
           a->month == b->month &&
           a->year == b->year &&
           a->century == b->century;
}

static bool decode_field(uint8_t raw, bool binary, uint8_t *out) {
    if (binary) {
        *out = raw;
        return true;
    }
    return bcd_to_bin(raw, out);
}

static bool rtc_read_hardware(uint8_t century_reg, rtc_time_t *out) {
    if (!out) {
        return false;
    }

    rtc_raw_t a;
    rtc_raw_t b;
    bool stable = false;

    for (uint32_t attempt = 0U; attempt < RTC_READ_RETRIES; ++attempt) {
        if (!wait_uip_clear()) {
            return false;
        }
        read_raw(century_reg, &a);
        if (!wait_uip_clear()) {
            return false;
        }
        read_raw(century_reg, &b);
        if (raw_equal(&a, &b)) {
            stable = true;
            break;
        }
    }

    if (!stable) {
        return false;
    }

    uint8_t reg_b  = cmos_read(RTC_REG_B);
    bool    binary = (reg_b & RTC_B_BINARY) != 0U;
    bool    h24    = (reg_b & RTC_B_24H) != 0U;

    uint8_t sec   = 0U;
    uint8_t min   = 0U;
    uint8_t hour  = 0U;
    uint8_t day   = 0U;
    uint8_t month = 0U;
    uint8_t year  = 0U;

    bool is_pm = (!h24) && ((a.hour & 0x80U) != 0U);
    uint8_t hour_raw = (uint8_t)(h24 ? a.hour : (a.hour & 0x7FU));

    if (!decode_field(a.sec, binary, &sec) ||
        !decode_field(a.min, binary, &min) ||
        !decode_field(hour_raw, binary, &hour) ||
        !decode_field(a.day, binary, &day) ||
        !decode_field(a.month, binary, &month) ||
        !decode_field(a.year, binary, &year)) {
        return false;
    }

    if (!h24) {
        if (hour < 1U || hour > 12U) {
            return false;
        }
        if (hour == 12U) {
            hour = is_pm ? 12U : 0U;
        } else if (is_pm) {
            hour = (uint8_t)(hour + 12U);
        }
    }

    uint16_t full_year = 0U;
    uint8_t  century   = 0U;
    if (century_reg != 0U && decode_field(a.century, binary, &century) &&
        century >= 19U && century <= 21U) {
        full_year = (uint16_t)((uint16_t)century * 100U + (uint16_t)year);
    } else {
        full_year = (uint16_t)((year < 70U ? 2000U : 1900U) + (uint16_t)year);
    }

    if (full_year < 1970U || full_year > 2099U ||
        month < 1U || month > 12U ||
        day < 1U || day > 31U ||
        hour > 23U || min > 59U || sec > 59U) {
        return false;
    }

    out->year   = full_year;
    out->month  = month;
    out->day    = day;
    out->hour   = hour;
    out->minute = min;
    out->second = sec;
    return true;
}

static void store_snapshot(const rtc_time_t *t) {
    g_seq = g_seq + 1U;
    __asm__ volatile("" ::: "memory");
    g_current.year   = t->year;
    g_current.month  = t->month;
    g_current.day    = t->day;
    g_current.hour   = t->hour;
    g_current.minute = t->minute;
    g_current.second = t->second;
    __asm__ volatile("" ::: "memory");
    g_seq = g_seq + 1U;
}

static void rtc_irq_handler(uint32_t irq) {
    (void)irq;
    /* Always read Register C so subsequent IRQ 8 interrupts are delivered. */
    uint8_t cause = cmos_read(RTC_REG_C);
    if ((cause & RTC_C_UF) != 0U) {
        g_rtc_ticks = g_rtc_ticks + 1ULL;
        rtc_time_t now;
        if (rtc_read_hardware(g_century_reg, &now)) {
            store_snapshot(&now);
            g_ready = true;
        }
    }
}

static void write_2d(char *dst, uint32_t val) {
    dst[0] = (char)('0' + ((val / 10U) % 10U));
    dst[1] = (char)('0' + (val % 10U));
}

static void write_4d(char *dst, uint32_t val) {
    dst[0] = (char)('0' + ((val / 1000U) % 10U));
    dst[1] = (char)('0' + ((val / 100U) % 10U));
    dst[2] = (char)('0' + ((val / 10U) % 10U));
    dst[3] = (char)('0' + (val % 10U));
}

/* -------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

bool rtc_init(void) {
    pic_set_mask(RTC_IRQ_LINE);
    g_ready       = false;
    g_rtc_ticks   = 0ULL;
    g_century_reg = 0U;

    /* Clear any stale pending RTC interrupt flags from firmware. */
    (void)cmos_read(RTC_REG_C);

    /* Resolve century register: ACPI FADT -> CMOS 0x32 -> 20xx/19xx heuristic. */
    uint8_t reg = find_fadt_century_reg();
    if (reg == 0U && wait_uip_clear()) {
        uint8_t reg_b  = cmos_read(RTC_REG_B);
        bool    binary = (reg_b & RTC_B_BINARY) != 0U;
        uint8_t raw_c  = cmos_read(RTC_REG_CENTURY_DEFAULT);
        uint8_t dec_c  = 0U;
        if (decode_field(raw_c, binary, &dec_c) && dec_c >= 19U && dec_c <= 21U) {
            reg = RTC_REG_CENTURY_DEFAULT;
        }
    }
    g_century_reg = reg;

    rtc_time_t initial;
    if (!rtc_read_hardware(g_century_reg, &initial)) {
        return false;
    }

    store_snapshot(&initial);
    g_ready = true;

    irq_register_handler(RTC_IRQ_LINE, rtc_irq_handler);

    /* Enable 1 Hz Update-Ended Interrupt; clear leftover PIE/AIE/SET flags. */
    uint8_t reg_b = cmos_read(RTC_REG_B);
    reg_b = (uint8_t)((reg_b & (uint8_t)~(RTC_B_PIE | RTC_B_AIE | RTC_B_SET)) | RTC_B_UIE);
    cmos_write(RTC_REG_B, reg_b);

    /* Acknowledge any pending flag before unmasking IRQ 8 (and cascade IRQ 2). */
    (void)cmos_read(RTC_REG_C);
    pic_clear_mask(RTC_IRQ_LINE);
    return true;
}

bool rtc_is_ready(void) {
    return g_ready;
}

bool rtc_get_time(rtc_time_t *out) {
    if (!out || !g_ready) {
        return false;
    }
    for (uint32_t attempt = 0U; attempt < 16U; ++attempt) {
        uint32_t s1 = g_seq;
        if ((s1 & 1U) != 0U) {
            continue;
        }
        __asm__ volatile("" ::: "memory");
        rtc_time_t snap;
        snap.year   = g_current.year;
        snap.month  = g_current.month;
        snap.day    = g_current.day;
        snap.hour   = g_current.hour;
        snap.minute = g_current.minute;
        snap.second = g_current.second;
        __asm__ volatile("" ::: "memory");
        uint32_t s2 = g_seq;
        if (s1 == s2) {
            out->year   = snap.year;
            out->month  = snap.month;
            out->day    = snap.day;
            out->hour   = snap.hour;
            out->minute = snap.minute;
            out->second = snap.second;
            return true;
        }
    }
    return false;
}

uint64_t rtc_get_ticks(void) {
    return g_rtc_ticks;
}

uint8_t rtc_get_century_reg(void) {
    return g_century_reg;
}

void rtc_format_date(const rtc_time_t *t, char *buf, uint32_t cap) {
    if (!buf || cap == 0U) {
        return;
    }
    if (!t || cap < 11U) {
        buf[0] = '\0';
        return;
    }
    write_4d(buf + 0, t->year);
    buf[4] = '-';
    write_2d(buf + 5, t->month);
    buf[7] = '-';
    write_2d(buf + 8, t->day);
    buf[10] = '\0';
}

void rtc_format_time(const rtc_time_t *t, char *buf, uint32_t cap) {
    if (!buf || cap == 0U) {
        return;
    }
    if (!t || cap < 9U) {
        buf[0] = '\0';
        return;
    }
    write_2d(buf + 0, t->hour);
    buf[2] = ':';
    write_2d(buf + 3, t->minute);
    buf[5] = ':';
    write_2d(buf + 6, t->second);
    buf[8] = '\0';
}

void rtc_format_iso(const rtc_time_t *t, char *buf, uint32_t cap) {
    if (!buf || cap == 0U) {
        return;
    }
    if (!t || cap < 20U) {
        buf[0] = '\0';
        return;
    }
    rtc_format_date(t, buf, cap);
    buf[10] = ' ';
    rtc_format_time(t, buf + 11, cap - 11U);
}
