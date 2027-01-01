/* =============================================================================
 * ZeruX OS — RTC (Real Time Clock) & CMOS Driver Header
 * File: kernel/include/rtc.h
 * =============================================================================
 */

#ifndef RTC_H
#define RTC_H

#include <stdint.h>

#define CMOS_ADDRESS 0x70
#define CMOS_DATA    0x71

typedef struct {
    uint8_t second;
    uint8_t minute;
    uint8_t hour;
    uint8_t day;
    uint8_t month;
    uint32_t year;
} rtc_time_t;

void rtc_read_time(rtc_time_t *time);

/* 1970'ten beri UTC saniye. Yonga yerel saati tutuyorsa (Windows'lu bilgisayarlar) boot.cfg'ye rtc_zone=DAKIKA yazılır:
 * Türkiye'de rtc_zone=180, batıda eksi. Yonga ayarsızsa 2020-09 */
uint32_t rtc_unix_time(void);
uint32_t rtc_to_unix(const rtc_time_t *t, const char *zone);      /* zone NULL: yonga UTC */

#endif /* RTC_H */
