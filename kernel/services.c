/* =============================================================================
 * ZeruX OS — Kernel'in arka plan thread'leri
 * File: kernel/services.c
 * =============================================================================
 * Diske dokunan işler birbirini ve izlemeyi bekletmesin diye ayrıdır:
 *   klogd      dmesg halkası -> /disk/fat0/var/log/boot.log, ses kartının dökümü -> sound.log (5 sn)
 *   flushd     programların biriken yazmaları, güvenlik duvarı kuralları (1 sn)
 *   watchdogd  ağ, bellek, sıcaklık ve takılan servis olayları; diske dokunmaz (1 sn)
 */
#include "watchdog.h"
#include "events.h"
#include "fat32.h"
#include "firewall.h"
#include "hda.h"
#include "klog.h"
#include "libc.h"
#include "shell_cmd.h"
#include "task.h"
#include "timer.h"
#include "vfs.h"

/* Ses kartının "sound all" dökümü: açılışta bir kez, sonra ses çalarken en az 10 sn arayla en çok beş kez.
 * Uzak bağlantı kurulamayan makinede disk (USB bellek) başka bilgisayara takılıp dosya oradan okunur. */
#define SOUND_DUMPS  6
#define SOUND_GAP_MS 10000u
static void sound_log(void) {
    static const char PATH[] = "/disk/fat0/var/log/sound.log";
    static char text[16384];
    static uint32_t count, last;
    uint32_t now = timer_get_uptime_ms();
    int playing = hda_present() && hda_pcm_queued() > 0;
    if (count == SOUND_DUMPS || (count && (!playing || (count > 1 && now - last < SOUND_GAP_MS)))) return;
    if (!vfs_lookup(PATH) && vfs_create(PATH) < 0) return;      /* klasörü klog_flush_to_disk açar; henüz yoksa sonraki turda */

    char *av[] = { "sound", "all" };
    text[0] = '\0';
    cmd_printf(text, sizeof(text), "=== %s, %u ms ===\n", playing ? "playing" : "idle", now);
    cmd_sound(2, av, text, sizeof(text));
    int fd = vfs_open(PATH, 0);
    if (fd < 0) return;
    uint32_t len = (uint32_t)kstrlen(text);
    if ((count ? vfs_lseek(fd, 0, ZX_SEEK_END) : vfs_truncate(fd)) >= 0 && vfs_write(fd, text, len) == (int32_t)len &&
        vfs_sync(fd) == 0) {                                     /* hemen diske: makinenin fişi çekilebilir */
        count++;
        last = now;
    }
    vfs_close(fd);
}

static void klogd_thread(void) {
    for (;;) {
        for (int i = 0; i < 5; i++) { task_sleep_ms(1000); watchdog_beat("klogd"); sound_log(); }
        klog_flush_to_disk();
    }
}

static void flushd_thread(void) {
    for (;;) {
        task_sleep_ms(1000);
        watchdog_beat("flushd");
        fw_config_poll();
        fat32_sync_all();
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
