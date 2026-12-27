/* =============================================================================
 * ZeruX OS — Kernel'in arka plan thread'leri
 * File: kernel/services.c
 * =============================================================================
 * Diske dokunan işler birbirini ve izlemeyi bekletmesin diye ayrıdır:
 *   klogd      dmesg halkası -> /disk/fat0/var/log/boot.log (5 sn)
 *   flushd     programların biriken yazmaları, güvenlik duvarı kuralları (1 sn)
 *   watchdogd  ağ, bellek, sıcaklık ve takılan servis olayları; diske dokunmaz (1 sn)
 */
#include "watchdog.h"
#include "events.h"
#include "fat32.h"
#include "firewall.h"
#include "klog.h"
#include "task.h"

static void klogd_thread(void) {
    for (;;) {
        for (int i = 0; i < 5; i++) { task_sleep_ms(1000); watchdog_beat("klogd"); }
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
