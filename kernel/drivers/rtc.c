/* =============================================================================
 * ZeruX OS — RTC (Real Time Clock) & CMOS Driver
 * File: kernel/drivers/rtc.c
 * =============================================================================
 */

#include "klog.h"
#include "rtc.h"
#include "boot_cfg.h"
#include <stddef.h>
#include "ports.h"
#include "serial.h"

/* I/O Port Helpers using inline assembly */
static inline void rtc_outb(uint16_t port, uint8_t value) {
    __asm__ volatile ("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t rtc_inb(uint16_t port) {
    uint8_t value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static int get_update_in_progress_flag(void) {
    rtc_outb(CMOS_ADDRESS, 0x0A);
    return (rtc_inb(CMOS_DATA) & 0x80);
}

static uint8_t get_rtc_register(int reg) {
    rtc_outb(CMOS_ADDRESS, reg);
    return rtc_inb(CMOS_DATA);
}

void rtc_read_time(rtc_time_t *time) {
    uint8_t last_second, last_minute, last_hour, last_day, last_month, last_year, last_century;
    uint8_t registerB;
    uint8_t century = 0;

    /* Wait until update is finished */
    while (get_update_in_progress_flag());
    
    time->second = get_rtc_register(0x00);
    time->minute = get_rtc_register(0x02);
    time->hour   = get_rtc_register(0x04);
    time->day    = get_rtc_register(0x07);
    time->month  = get_rtc_register(0x08);
    time->year   = get_rtc_register(0x09);
    century      = get_rtc_register(0x32); /* ACPI Century byte, might not be supported but we try */

    /* Read again until we get stable values */
    do {
        last_second  = time->second;
        last_minute  = time->minute;
        last_hour    = time->hour;
        last_day     = time->day;
        last_month   = time->month;
        last_year    = time->year;
        last_century = century;

        while (get_update_in_progress_flag());
        time->second = get_rtc_register(0x00);
        time->minute = get_rtc_register(0x02);
        time->hour   = get_rtc_register(0x04);
        time->day    = get_rtc_register(0x07);
        time->month  = get_rtc_register(0x08);
        time->year   = get_rtc_register(0x09);
        century      = get_rtc_register(0x32);

    } while ((last_second != time->second) || (last_minute != time->minute) || (last_hour != time->hour) ||
             (last_day != time->day) || (last_month != time->month) || (last_year != time->year) ||
             (last_century != century));

    registerB = get_rtc_register(0x0B);

    /* Convert BCD to binary values if necessary */
    if (!(registerB & 0x04)) {
        time->second = (time->second & 0x0F) + ((time->second / 16) * 10);
        time->minute = (time->minute & 0x0F) + ((time->minute / 16) * 10);
        time->hour   = ((time->hour & 0x0F) + (((time->hour & 0x70) / 16) * 10)) | (time->hour & 0x80);
        time->day    = (time->day & 0x0F) + ((time->day / 16) * 10);
        time->month  = (time->month & 0x0F) + ((time->month / 16) * 10);
        time->year   = (time->year & 0x0F) + ((time->year / 16) * 10);
        if(century != 0) {
            century = (century & 0x0F) + ((century / 16) * 10);
        }
    }

    /* Convert 12 hour clock to 24 hour clock if necessary */
    if (!(registerB & 0x02) && (time->hour & 0x80)) {
        time->hour = ((time->hour & 0x7F) + 12) % 24;
    }

    /* Calculate the full year */
    if (century != 0) {
        time->year += century * 100;
    } else {
        time->year += (time->year > 69) ? 1900 : 2000; /* simple heuristics */
    }
}

uint32_t rtc_to_unix(const rtc_time_t *t, const char *zone) {
    if (t->year < 1980 || t->year > 2105 || t->month < 1 || t->month > 12 || t->day < 1 || t->day > 31) return 1600000000u;
    uint32_t y = t->year - (t->month <= 2), m = (t->month + 9u) % 12u;                 /* yıl marttan başlar: artık gün sonda */
    uint32_t days = y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + t->day - 1 - 719468u;
    int min = 0, west = zone && *zone == '-';
    if (west) zone++;
    for (; zone && *zone >= '0' && *zone <= '9' && min < 1000; zone++) min = min * 10 + (*zone - '0');
    if (min > 14 * 60) min = 0;
    return days * 86400u + t->hour * 3600u + t->minute * 60u + t->second - (uint32_t)(west ? -min : min) * 60u;
}

uint32_t rtc_unix_time(void) {
    rtc_time_t t;
    rtc_read_time(&t);
    return rtc_to_unix(&t, boot_cfg_get("rtc_zone", NULL));
}
