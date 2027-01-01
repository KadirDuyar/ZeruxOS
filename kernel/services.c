/* =============================================================================
 * ZeruX OS — Kernel'in arka plan thread'leri
 * File: kernel/services.c
 * =============================================================================
 * Diske dokunan işler birbirini ve izlemeyi bekletmesin diye ayrıdır:
 *   klogd      kernel logu -> /disk/fat0/var/log/boot.log (2 sn), donanım listesi -> hardware.log,
 *              ses kartının dökümü -> sound.log
 *   flushd     programların biriken yazmaları, güvenlik duvarı kuralları (1 sn)
 *   watchdogd  ağ, bellek, sıcaklık ve takılan servis olayları; diske dokunmaz (1 sn)
 */
#include "watchdog.h"
#include "events.h"
#include "fat32.h"
#include "ext2.h"
#include "firewall.h"
#include "hda.h"
#include "klog.h"
#include "libc.h"
#include "shell_cmd.h"
#include "task.h"
#include "timer.h"
#include "vfs.h"

/* Uzak bağlantı kurulamayan makinede disk (USB bellek) başka bilgisayara takılıp dosyalar oradan okunur */
static char g_text[16384];

/* 0 | -1. Hemen diske iner: makinenin fişi çekilebilir */
static int save_text(const char *path, int append) {
    if (!vfs_lookup(path) && vfs_create(path) < 0) return -1;       /* klasörü klog_flush_to_disk açar; henüz yoksa sonraki turda */
    int fd = vfs_open(path, 0);
    if (fd < 0) return -1;
    uint32_t len = (uint32_t)kstrlen(g_text);
    int ok = (append ? vfs_lseek(fd, 0, ZX_SEEK_END) : vfs_truncate(fd, 0)) >= 0 && vfs_write(fd, g_text, len) == (int32_t)len && vfs_sync(fd) == 0;
    vfs_close(fd);
    return ok ? 0 : -1;
}

static void run_into_text(int (*cmd)(int, char **, char *, uint32_t), const char *name, const char *arg) {
    char *av[] = { (char *)name, (char *)arg };
    cmd_printf(g_text, sizeof(g_text), "\n--- %s\n", name);
    cmd(arg ? 2 : 1, av, g_text, sizeof(g_text));
}

/* Açılıştan 20 sn sonra bir kez: USB aygıtları tanınmış, adres alınmıştır */
static void hardware_log(void) {
    static int s_done;
    if (s_done || timer_get_uptime_ms() < 20000u) return;
    g_text[0] = '\0';
    run_into_text(cmd_version, "version", NULL);
    run_into_text(cmd_date, "date", NULL);
    run_into_text(cmd_meminfo, "meminfo", NULL);
    run_into_text(cmd_lspci, "lspci", NULL);
    run_into_text(cmd_lsusb, "lsusb", NULL);
    run_into_text(cmd_lsblk, "lsblk", NULL);
    run_into_text(cmd_mount, "mount", NULL);
    run_into_text(cmd_ifconfig, "ifconfig", NULL);
    s_done = save_text("/disk/fat0/var/log/hardware.log", 0) == 0;
}

/* Ses kartının "sound all" dökümü: açılışta bir kez, sonra ses çalarken en az 10 sn arayla en çok beş kez.
 * Önceki açılışların dökümü de durur; dosya 256 KB'ı geçince baştan başlar */
#define SOUND_DUMPS  6
#define SOUND_GAP_MS 10000u
#define SOUND_MAX    (256u * 1024u)
static void sound_log(void) {
    static const char PATH[] = "/disk/fat0/var/log/sound.log";
    static uint32_t count, last;
    uint32_t now = timer_get_uptime_ms();
    int playing = hda_present() && hda_pcm_queued() > 0;
    if (count == SOUND_DUMPS || (count && (!playing || (count > 1 && now - last < SOUND_GAP_MS)))) return;
    vfs_node_t *old = vfs_lookup(PATH);
    g_text[0] = '\0';
    cmd_printf(g_text, sizeof(g_text), "\n=== %s, %u ms, ", playing ? "playing" : "idle", now);
    cmd_date(1, NULL, g_text, sizeof(g_text));
    run_into_text(cmd_sound, "sound", "all");
    if (save_text(PATH, old && old->length < SOUND_MAX) < 0) return;
    count++;
    last = now;
}

static void klogd_thread(void) {
    for (;;) {
        for (int i = 0; i < 2; i++) { task_sleep_ms(1000); watchdog_beat("klogd"); sound_log(); hardware_log(); }
        klog_flush_to_disk(0);
    }
}

static void flushd_thread(void) {
    for (;;) {
        task_sleep_ms(1000);
        watchdog_beat("flushd");
        fw_config_poll();
        fat32_sync_all();
        ext2_sync_all(0);
    }
}

static void watchdogd_thread(void) {
    watchdog_start();                                        /* önce nöbet: algılayıcı okuması hata verirse o yine çalışsın */
    int limit, t = cpu_temperature(&limit);
    if (t >= 0) kinfo("cpu", "%d C, limit %d C", t, limit);
    for (;;) {
        task_sleep_ms(1000);
        events_tick();
        watchdog_scan();
    }
}

void services_start(void) {
    if (!kthread_create(klogd_thread, "klogd"))         kerr("kernel", "cannot start klogd");
    if (!kthread_create(flushd_thread, "flushd"))       kerr("kernel", "cannot start flushd");
    if (!kthread_create(watchdogd_thread, "watchdogd")) kerr("kernel", "cannot start watchdogd");
}
