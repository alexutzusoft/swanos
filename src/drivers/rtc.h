#ifndef SWANOS_RTC_H
#define SWANOS_RTC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t year;   /* Full year, e.g. 2026 */
    uint8_t  month;  /* 1..12 */
    uint8_t  day;    /* 1..31 */
    uint8_t  hour;   /* 0..23 (UTC) */
    uint8_t  minute; /* 0..59 */
    uint8_t  second; /* 0..59 */
} rtc_time_t;

bool     rtc_init(void);
bool     rtc_is_ready(void);
bool     rtc_get_time(rtc_time_t *out);
uint64_t rtc_get_ticks(void);
uint8_t  rtc_get_century_reg(void);

/* ISO-8601 UTC string formatters (zero libc). */
void rtc_format_iso(const rtc_time_t *t, char *buf, uint32_t cap);  /* "YYYY-MM-DD HH:MM:SS" */
void rtc_format_date(const rtc_time_t *t, char *buf, uint32_t cap); /* "YYYY-MM-DD" */
void rtc_format_time(const rtc_time_t *t, char *buf, uint32_t cap); /* "HH:MM:SS" */

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_RTC_H */
