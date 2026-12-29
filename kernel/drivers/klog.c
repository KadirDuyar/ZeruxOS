/* =============================================================================
 * ZeruX OS — Kernel Log Ring Buffer (dmesg) Implementation
 * File: kernel/drivers/klog.c
 * =============================================================================
 */

#include "klog.h"
#include "cpu.h"
#include "ports.h"

/* Halka .bss'te değildir: açılışta sıfırlanmaz. Panik, donma ya da reset düğmesinden sonra RAM
 * çoğunlukla olduğu gibi kalır, diske inmemiş son satırlar sonraki açılışta kurtarılır. */
static klog_ring_t g_ring __attribute__((section(".noinit")));
#define g_klog_buf   g_ring.buf
#define g_klog_total g_ring.total
static char     g_left[KLOG_BUF_SIZE];                  /* önceki açılıştan kurtarılan satırlar */
static uint32_t g_left_n;
static int      g_left_new;                             /* o oturum kendi dosyasını açamadan durmuş */
static char     g_klog_boot[KLOG_BUF_SIZE];     /* ilk satırlar: halka sarınca donanım bilgisi kaybolmasın */

/* QEMU/Bochs hata ayıklama portu (-debugcon). Buraya yazılan bayt doğrudan ana
 * bilgisayardaki dosyaya gider; sürücü, kesme ya da bekleme gerektirmediği için
 * panic sırasında da çalışır. Port yoksa okuma 0xE9 döndürmez ve hiç yazılmaz. */
#define DEBUGCON_PORT 0xE9
static bool g_debugcon = false;

static void seal(klog_ring_t *r) { r->check = ~(r->magic ^ r->total * 3u ^ r->saved * 5u); }

uint32_t klog_recover(const klog_ring_t *r, char *out, uint32_t max) {
    if (r->magic != KLOG_MAGIC || r->check != ~(r->magic ^ r->total * 3u ^ r->saved * 5u) || r->saved > r->total) return 0;
    uint32_t n = r->total - r->saved;
    if (n > KLOG_RING) n = KLOG_RING;
    if (n > max) n = max;
    for (uint32_t i = 0; i < n; i++) {
        char c = r->buf[(r->total - n + i) % KLOG_RING];
        out[i] = (uint8_t)c >= 32 || c == '\n' || c == '\t' ? c : '?';      /* RAM'in bir kısmı bozulmuş olabilir */
    }
    return n;
}

void klog_init(void) {
    g_debugcon = (inb(DEBUGCON_PORT) == DEBUGCON_PORT);
    g_left_n = klog_recover(&g_ring, g_left, sizeof(g_left));
    g_left_new = !g_ring.saved;
    g_ring.magic = KLOG_MAGIC;
    g_ring.total = g_ring.saved = 0;
    seal(&g_ring);
}

void klog_putchar(char c) {
    if (g_debugcon) outb(DEBUGCON_PORT, (uint8_t)c);

    if (g_klog_total < KLOG_BUF_SIZE) g_klog_boot[g_klog_total] = c;
    g_klog_buf[g_klog_total % KLOG_RING] = c;
    if (++g_klog_total == 0) { g_klog_total = KLOG_RING; g_ring.saved = 0; }     /* 4 GB sonra başa dönmesin */
    seal(&g_ring);
}

const char *klog_boot(uint32_t *len) {
    *len = g_klog_total < KLOG_BUF_SIZE ? g_klog_total : KLOG_BUF_SIZE;
    return g_klog_boot;
}

uint32_t klog_dump(char *out, uint32_t max_len) {
    if (!out || max_len == 0) return 0;

    uint32_t available = (g_klog_total < KLOG_RING) ? g_klog_total : KLOG_RING;
    /* Halka henüz sarmadıysa en eski bayt index 0'dadır; sardıysa en eski bayt
     * bir sonraki yazımın gideceği konumdadır. */
    uint32_t oldest = (g_klog_total < KLOG_RING) ? 0 : g_klog_total % KLOG_RING;

    uint32_t n = available;
    if (n > max_len) {
        /* Sadece en son max_len baytı ver, daha eski kısmı atla */
        oldest = (oldest + (n - max_len)) % KLOG_RING;
        n = max_len;
    }

    for (uint32_t i = 0; i < n; i++) {
        out[i] = g_klog_buf[(oldest + i) % KLOG_RING];
    }
    return n;
}

uint32_t klog_read(uint32_t pos, char *out, uint32_t max) {
    const volatile uint32_t *total = &g_klog_total;
    uint32_t end = *total;
    if (pos >= end) return 0;
    if (max > end - pos) max = end - pos;
    for (uint32_t i = 0; i < max; i++) out[i] = g_klog_buf[(pos + i) % KLOG_RING];
    __sync_synchronize();
    end = *total;                        /* kopyalarken üstüne yazılanlar da kayıptır */
    for (uint32_t i = 0; i < max && end - (pos + i) > KLOG_RING; i++) out[i] = '\0';
    return max;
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
#include "libc.h"
#include "rtc.h"
#include "shell_cmd.h"
#include "task.h"
#include "version.h"

/* =============================================================================
 * Diskteki günlük: /disk/fat0/var/log/boot.log
 * =============================================================================
 * Açılıştan beri her satır, kesintisiz. Her açılışta önceki dosya boot-1.log olur, eskiler kayar;
 * en çok KEEP eski dosya durur. Dosya 1 MB'a varınca da aynısı yapılır: diskteki yer sınırlıdır.
 */
#define LOG_PATH  "/disk/fat0/var/log/boot.log"
#define LOG_OLD   "/disk/fat0/var/log/boot-%d.log"
#define KEEP      9
#define PART_MAX  (1024u * 1024u)

static int log_append(const char *text, uint32_t len) {
    int fd = vfs_open(LOG_PATH, 0);
    if (fd < 0) return -1;
    int ok = vfs_lseek(fd, 0, ZX_SEEK_END) >= 0 && vfs_write(fd, text, len) == (int32_t)len && vfs_sync(fd) == 0;
    vfs_close(fd);
    return ok ? 0 : -1;
}

static int log_rotate(const char *why) {
    char from[48], to[48], head[128];
    rtc_time_t t;
    to[0] = '\0';
    cmd_printf(to, sizeof(to), LOG_OLD, KEEP);
    vfs_unlink(to);
    for (int i = KEEP - 1; i >= 0; i--) {
        to[0] = from[0] = '\0';                  /* cmd_printf sona ekler */
        cmd_printf(to, sizeof(to), LOG_OLD, i + 1);
        cmd_printf(from, sizeof(from), i ? LOG_OLD : LOG_PATH, i);
        vfs_rename(from, to);                    /* dosya henüz yoksa hata verir, önemsiz */
    }
    if (vfs_create(LOG_PATH) < 0) return -1;
    rtc_read_time(&t);
    head[0] = '\0';
    cmd_printf(head, sizeof(head), "=== ZeruX %s %s, %u-%02u-%02u %02u:%02u:%02u, %s ===\n",
              ZERUX_VERSION, ARCH_NAME, t.year, t.month, t.day, t.hour, t.minute, t.second, why);
    return log_append(head, (uint32_t)kstrlen(head));
}

/* Önceki açılışın diske inmemiş satırları kendi dosyasının sonuna eklenir */
static void log_rescue(void) {
    static const char NOTE[] = "\n=== the machine stopped without a shutdown; the last lines were kept in RAM ===\n";
    if (!g_left_n) return;
    if ((!g_left_new || log_rotate("next boot; this session stopped before its log was opened") == 0) && log_append(NOTE, sizeof(NOTE) - 1) == 0 && log_append(g_left, g_left_n) == 0)
        kwarn("klog", "last session did not shut down: %u bytes added to its log (boot-1.log)", g_left_n);
    g_left_n = 0;
}

static void log_flush(void) {
    static int s_open;
    static uint32_t s_size;
    static char part[4096];
    uint32_t end = g_klog_total;
    if (end == g_ring.saved) return;             /* yeni satır yok: diske boşuna yazma */
    if (!s_open) {
        vfs_mkdir("/disk/fat0/var");             /* varsa hata verir, önemsiz */
        vfs_mkdir("/disk/fat0/var/log");
        if (!vfs_lookup("/disk/fat0/var/log")) return;
        log_rescue();
    }
    if (!s_open || s_size > PART_MAX) {
        if (log_rotate(s_open ? "continued" : "boot") < 0) return;
        s_open = 1;
        s_size = 0;
    }

    int fd = vfs_open(LOG_PATH, 0);
    if (fd < 0) return;
    uint32_t pos = g_ring.saved, lost = end - pos > KLOG_RING ? end - pos - KLOG_RING : 0;
    int ok = vfs_lseek(fd, 0, ZX_SEEK_END) >= 0;
    if (ok && lost) {
        part[0] = '\0';
        cmd_printf(part, sizeof(part), "\n=== %u bytes lost: written faster than the disk ===\n", lost);
        uint32_t n = (uint32_t)kstrlen(part);
        ok = vfs_write(fd, part, n) == (int32_t)n;
        pos += lost;
    }
    while (ok && pos < end) {
        uint32_t n = klog_read(pos, part, end - pos < sizeof(part) ? end - pos : sizeof(part));
        for (uint32_t i = 0; i < n; i++) if (!part[i]) part[i] = '?';
        ok = n && vfs_write(fd, part, n) == (int32_t)n;
        if (ok) { pos += n; s_size += n; }
    }
    if (vfs_sync(fd) == 0) {                     /* dosyanın boyu da hemen diske insin */
        uint32_t fl = irq_save();
        g_ring.saved = pos;
        seal(&g_ring);
        irq_restore(fl);
    }
    vfs_close(fd);
}

void klog_flush_to_disk(int last) {
    static volatile int s_busy;                  /* klogd yazarken kapatma da isteyebilir */
    for (int i = 0; __sync_lock_test_and_set(&s_busy, 1); i++) {
        if (i == 200) return;
        task_sleep_ms(10);
    }
    log_flush();
    if (last) g_ring.magic = 0;                  /* düzgün kapandı: sonraki açılışta kurtarılacak bir şey yok */
    __sync_lock_release(&s_busy);
}
