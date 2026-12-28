/* =============================================================================
 * ZeruX OS — Kernel Log Ring Buffer (dmesg) Implementation
 * File: kernel/drivers/klog.c
 * =============================================================================
 */

#include "klog.h"
#include "cpu.h"
#include "ports.h"

static char     g_klog_buf[KLOG_BUF_SIZE];
static uint32_t g_klog_head = 0;      /* bir sonraki yazımın gideceği konum */
static uint32_t g_klog_total = 0;     /* şimdiye kadar yazılan toplam bayt (taşma tespiti için) */
static char     g_klog_boot[KLOG_BUF_SIZE];     /* ilk satırlar: halka sarınca donanım bilgisi kaybolmasın */

/* QEMU/Bochs hata ayıklama portu (-debugcon). Buraya yazılan bayt doğrudan ana
 * bilgisayardaki dosyaya gider; sürücü, kesme ya da bekleme gerektirmediği için
 * panic sırasında da çalışır. Port yoksa okuma 0xE9 döndürmez ve hiç yazılmaz. */
#define DEBUGCON_PORT 0xE9
static bool g_debugcon = false;

void klog_init(void) {
    g_debugcon = (inb(DEBUGCON_PORT) == DEBUGCON_PORT);
    g_klog_head = 0;
    g_klog_total = 0;
}

void klog_putchar(char c) {
    if (g_debugcon) outb(DEBUGCON_PORT, (uint8_t)c);

    if (g_klog_total < KLOG_BUF_SIZE) g_klog_boot[g_klog_total] = c;
    g_klog_buf[g_klog_head] = c;
    g_klog_head = (g_klog_head + 1) % KLOG_BUF_SIZE;
    if (++g_klog_total == 0) g_klog_total = KLOG_BUF_SIZE;     /* 4 GB sonra başa dönmesin */
}

const char *klog_boot(uint32_t *len) {
    *len = g_klog_total < KLOG_BUF_SIZE ? g_klog_total : KLOG_BUF_SIZE;
    return g_klog_boot;
}

uint32_t klog_dump(char *out, uint32_t max_len) {
    if (!out || max_len == 0) return 0;

    uint32_t available = (g_klog_total < KLOG_BUF_SIZE) ? g_klog_total : KLOG_BUF_SIZE;
    /* Halka henüz sarmadıysa en eski bayt index 0'dadır; sardıysa en eski bayt
     * tam olarak g_klog_head konumundadır (üzerine en son yazılacak yer). */
    uint32_t oldest = (g_klog_total < KLOG_BUF_SIZE) ? 0 : g_klog_head;

    uint32_t n = available;
    if (n > max_len) {
        /* Sadece en son max_len baytı ver, daha eski kısmı atla */
        oldest = (oldest + (n - max_len)) % KLOG_BUF_SIZE;
        n = max_len;
    }

    for (uint32_t i = 0; i < n; i++) {
        out[i] = g_klog_buf[(oldest + i) % KLOG_BUF_SIZE];
    }
    return n;
}

/* =============================================================================
 * Seviyeli günlük
 * =============================================================================
 */
#include "serial.h"
#include "timer.h"
#include <stdarg.h>

static volatile int g_klog_level = LOG_INFO;

void klog_set_level(int level) {
    if (level < LOG_ERR) level = LOG_ERR;
    if (level > LOG_DEBUG) level = LOG_DEBUG;
    g_klog_level = level;
}

int klog_get_level(void) {
    return g_klog_level;
}

const char *klog_level_name(int level) {
    switch (level) {
        case LOG_ERR:   return "err";
        case LOG_WARN:  return "warn";
        case LOG_INFO:  return "info";
        default:        return "debug";
    }
}

void klog_printf(int level, const char *tag, const char *fmt, ...) {
    /* Önek: "[sssss.mmm] L tag    " — serial_printf genişlik desteklemediği
     * için elle biçimlenir. */
    char pre[40];
    uint32_t ms  = timer_get_uptime_ms();
    uint32_t sec = ms / 1000, frac = ms % 1000;
    int o = 0;
    pre[o++] = '[';
    char digits[10];
    int nd = 0;
    do { digits[nd++] = (char)('0' + sec % 10); sec /= 10; } while (sec && nd < 9);
    for (int pad = nd; pad < 5; pad++) pre[o++] = ' ';
    while (nd) pre[o++] = digits[--nd];
    pre[o++] = '.';
    pre[o++] = (char)('0' + (frac / 100) % 10);
    pre[o++] = (char)('0' + (frac / 10) % 10);
    pre[o++] = (char)('0' + frac % 10);
    pre[o++] = ']';
    pre[o++] = ' ';
    pre[o++] = "EWID"[(level < 0 || level > 3) ? 3 : level];
    pre[o++] = ' ';
    int tl = 0;
    if (tag) { while (tag[tl] && tl < 6) pre[o++] = tag[tl++]; }
    while (tl++ < 6) pre[o++] = ' ';
    pre[o++] = ' ';
    pre[o] = '\0';

    int quiet = (level > g_klog_level);
    uint32_t flags = 0;
    if (quiet) {
        flags = irq_save();
        serial_set_quiet(1);
    }

    serial_puts(pre);
    va_list args;
    va_start(args, fmt);
    serial_vprintf(fmt, args);
    va_end(args);

    uint32_t fl = 0;
    while (fmt[fl]) fl++;
    if (fl == 0 || fmt[fl - 1] != '\n') serial_putchar('\n');

    if (quiet) {
        serial_set_quiet(0);
        irq_restore(flags);
    }
}

#include "vfs.h"

void klog_flush_to_disk(void) {
    static uint32_t s_written = 0;      /* diskteki dosyanın içerdiği son bayt */
    uint32_t total = g_klog_total;
    if (total == s_written) return;     /* yeni log yok: diske boşuna yazma */

    static const char PATH[] = "/disk/fat0/var/log/boot.log";
    if (!vfs_lookup(PATH)) {
        vfs_mkdir("/disk/fat0/var");             /* varsa hata verir, önemsiz */
        vfs_mkdir("/disk/fat0/var/log");
        if (vfs_create(PATH) < 0) return;
    }
    int fd = vfs_open(PATH, 0);
    if (fd < 0) return;

    /* Açılışın satırları, sonra halkada kalanlar; ikisi örtüşüyorsa yinelenmez */
    static char dump_tmp[KLOG_BUF_SIZE];
    static const char GAP[] = "\n[...]\n";
    uint32_t boot_len, more = total > KLOG_BUF_SIZE ? total - KLOG_BUF_SIZE : 0;
    const char *boot = klog_boot(&boot_len);
    if (more > KLOG_BUF_SIZE) more = KLOG_BUF_SIZE;
    /* Yalnızca ilk kez boşaltılır (önceki açılışın dosyası); sonra yerinde yazılır, içerik hiç kısalmaz.
     * Böylece tam yazarken elektrik kesilirse eldeki log kaybolmaz */
    int ok = (s_written || vfs_truncate(fd) == 0) && vfs_write(fd, (const uint8_t *)boot, boot_len) == (int32_t)boot_len;
    if (ok && total > 2 * KLOG_BUF_SIZE) ok = vfs_write(fd, (const uint8_t *)GAP, sizeof(GAP) - 1) > 0;
    if (ok && more) {
        uint32_t n = klog_dump(dump_tmp, more);
        ok = vfs_write(fd, (const uint8_t *)dump_tmp, n) == (int32_t)n;
    }
    if (ok && vfs_sync(fd) == 0) s_written = total;          /* dosyanın boyu da hemen diske insin */
    vfs_close(fd);
}
