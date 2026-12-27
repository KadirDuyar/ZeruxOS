/* =============================================================================
 * ZeruX OS — Kernel Log (dmesg halkası + seviyeli günlük)
 * File: kernel/include/klog.h
 * =============================================================================
 * Kullanım:
 *     kinfo("net", "DHCP: %s alındı", ip);
 *     kwarn("fat32", "küme zinciri bozuk: %u", c);
 *     kerr("ata", "okuma hatası LBA %u", lba);
 *     kdbg("wm", "pencere %d oluşturuldu", id);
 *
 * Satır biçimi (UART ve dmesg):
 *     [   12.345] I net    DHCP: 10.0.2.15 alındı
 *       zaman      seviye (E/W/I/D)  alt sistem  mesaj
 *
 * Seviye eşiğinin (varsayılan INFO) altındaki mesajlar UART'a basılmaz ama
 * dmesg halkasına yine yazılır; 'dmesg' ile sonradan okunabilir.
 * Mesajın sonuna '\n' koymaya gerek yoktur.
 * =============================================================================
 */

#ifndef KLOG_H
#define KLOG_H

#include <stdint.h>
#include <stdbool.h>

#define KLOG_BUF_SIZE 16384 /* 16 KB Ring Buffer for Kernel Logs */

#define LOG_ERR    0
#define LOG_WARN   1
#define LOG_INFO   2
#define LOG_DEBUG  3

void klog_init(void);
void klog_putchar(char c);

/* Logs the ring buffer to `out`. Returns the number of bytes written. */
uint32_t klog_dump(char *out, uint32_t max_len);

/* Açılıştan beri ilk KLOG_BUF_SIZE bayt; halka sarsa da durur */
const char *klog_boot(uint32_t *len);

/* Açılış satırlarını ve dmesg halkasını /disk/fat0/var/log/boot.log dosyasına yazar */
void klog_flush_to_disk(void);

/* ── Seviyeli günlük ─────────────────────────────────────────────────────── */
void        klog_set_level(int level);
int         klog_get_level(void);
const char *klog_level_name(int level);
void        klog_printf(int level, const char *tag, const char *fmt, ...);

#define kerr(tag, ...)   klog_printf(LOG_ERR,   (tag), __VA_ARGS__)
#define kwarn(tag, ...)  klog_printf(LOG_WARN,  (tag), __VA_ARGS__)
#define kinfo(tag, ...)  klog_printf(LOG_INFO,  (tag), __VA_ARGS__)
#define kdbg(tag, ...)   klog_printf(LOG_DEBUG, (tag), __VA_ARGS__)

#endif /* KLOG_H */
