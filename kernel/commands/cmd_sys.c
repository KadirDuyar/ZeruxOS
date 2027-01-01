/* =============================================================================
 * ZeruX OS — System Shell Commands
 * File: kernel/commands/cmd_sys.c
 * =============================================================================
 */

#include "shell_cmd.h"
#include "version.h"
#include "acpi.h"
#include "libc.h"
#include "vfs.h"
#include "ports.h"
#include "rtc.h"
#include "klog.h"
#include "fat32.h"
#include "ext2.h"
#include "keyboard.h"
#include "panic.h"
#include "splash.h"
#include "kheap.h"
#include "task.h"

int cmd_help(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    uint32_t count = 0;
    const shell_command_t *cmds = shell_get_commands(&count);

    cmd_printf(out, max, "\n===========================================\n");
    cmd_printf(out, max, " ZeruX OS Interactive Commands\n");
    cmd_printf(out, max, "===========================================\n");

    for (uint32_t i = 0; i < count; i++) {
        cmd_printf(out, max, "  %-12s - %s\n", cmds[i].name, cmds[i].help);
    }
    cmd_printf(out, max, "===========================================\n");
    cmd_printf(out, max, " Programs are in /disk/fat0/bin: ls, cat, wget, host, ftp...\n");
    cmd_printf(out, max, " System state is in files: cat /live/tasks, /live/netstats, /live/meminfo\n\n");
    return 0;
}

int cmd_clear(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    cmd_printf(out, max, "\n[SHELL] Screen cleared.\n");
    return 0;
}

int cmd_version(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    int fd = vfs_open("/live/version", 0);
    if (fd >= 0) {
        char buf[256] = {0};
        int32_t bytes = vfs_read(fd, buf, sizeof(buf) - 1);
        vfs_close(fd);
        if (bytes > 0) cmd_printf(out, max, "[VERSION] %s\n", buf);
    } else {
        cmd_printf(out, max, "ZeruX " ZERUX_VERSION " (" ARCH_NAME ")\n");
    }
    return 0;
}

int cmd_date(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    rtc_time_t t;
    rtc_read_time(&t);
    cmd_printf(out, max, "%02u:%02u:%02u  %02u/%02u/%u\n",
               t.hour, t.minute, t.second, t.day, t.month, t.year);
    return 0;
}

/* dmesg: en son satırlar | dmesg boot: açılışın satırları. cmd_printf'in 1 KB'lık sınırına takılmasın diye doğrudan yazılır */
int cmd_dmesg(int argc, char **argv, char *out, uint32_t max) {
    uint32_t at = 0, len;
    while (at < max && out[at]) at++;
    if (at + 2 > max) return -1;
    max -= at + 2;                       /* satır sonu ve '\0' */
    if (argc > 1 && !kstrcmp(argv[1], "boot")) {
        const char *boot = klog_boot(&len);
        if (len > max) len = max;
        for (uint32_t i = 0; i < len; i++) out[at + i] = boot[i];
    } else if (argc > 1) {
        cmd_printf(out, max, "Usage: dmesg [boot]\n");
        return -1;
    } else {
        len = klog_dump(out + at, max);
        uint32_t cut = 0;                /* yarım kalan ilk satır gösterilmez */
        if (len == max) { while (cut < len && out[at + cut] != '\n') cut++; cut++; }
        for (uint32_t i = cut; i < len; i++) out[at + i - cut] = out[at + i];
        len -= cut < len ? cut : len;
    }
    out[at + len] = '\n';
    out[at + len + 1] = '\0';
    return 0;
}

/* loglevel [err|warn|info|debug] — UART'a basılacak en düşük önem seviyesi.
 * Eşiğin altındaki mesajlar yine de dmesg halkasına yazılır. */
int cmd_keymap(int argc, char **argv, char *out, uint32_t max) {
    if (argc > 1 && !keyboard_set_layout(argv[1])) {
        cmd_printf(out, max, "keymap: unknown layout '%s' (trq | us)\n", argv[1]);
        return -1;
    }
    cmd_printf(out, max, "keymap: %s\n", keyboard_layout());
    return 0;
}

/* Panik ekranının dili. Ayarlar ve config, cfg/lang.cfg değişince çağırır */
int cmd_paniclang(int argc, char **argv, char *out, uint32_t max) {
    cmd_printf(out, max, "paniclang: %s\n", panic_language(argc > 1 ? argv[1] : NULL));
    return 0;
}

int cmd_loglevel(int argc, char **argv, char *out, uint32_t max) {
    static const char *names[] = { "err", "warn", "info", "debug" };
    if (argc < 2) {
        cmd_printf(out, max, "loglevel: %s  (err | warn | info | debug)\n", klog_level_name(klog_get_level()));
        return 0;
    }
    for (int i = 0; i < 4; i++) {
        const char *a = argv[1], *b = names[i];
        while (*a && *a == *b) { a++; b++; }
        if (*a == '\0' && *b == '\0') {
            klog_set_level(i);
            cmd_printf(out, max, "loglevel: %s\n", names[i]);
            return 0;
        }
    }
    cmd_printf(out, max, "loglevel: bilinmeyen seviye '%s' (err | warn | info | debug)\n", argv[1]);
    return -1;
}

/* selftest — kernel regresyon testleri. Sonuçlar seri porta (UART) yazılır.
 * Tam otomatik çalıştırma için: make test */
#include "selftest.h"
#include "firewall.h"

int cmd_selftest(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    if (task_get_current()->is_user) {                   /* /live/ctl */
        int r = selftest_start();
        cmd_printf(out, max, r < 0 ? "selftest: already running\n" : "selftest: started, results go to the kernel log (dmesg)\n");
        return r;
    }
    cmd_printf(out, max, "selftest: details are on the serial port (UART)\n");
    int fails = selftest_run();
    if (fails < 0) cmd_printf(out, max, "selftest: already running\n");
    else           cmd_printf(out, max, "selftest: %d failed\n", fails);
    return fails ? -1 : 0;
}

#define SCREEN_MS 15000                  /* "screen": kapanış sesi çalarken; arkasından gerçek komut gelmezse masaüstü döner */

/* Ekrana yazar, programları durdurur, bekleyen her şeyi diske indirir. Programlar bir sonraki sistem
 * çağrısında durur: yarım kalan yazma tamamlanır, son yazmadan sonra yenisi başlamaz */
static void power_prepare(int restart) {
    splash_goodbye(restart, 0);
    syscall_freeze(1);
    task_sleep_ms(100);
    fw_config_wait();
    klog_flush_to_disk(1);
    fat32_sync_all();
    ext2_sync_all(1);
}

static void power_failed(void) {
    syscall_freeze(0);
    splash_goodbye_end();
}

static int screen_only(int argc, char **argv, int restart) {
    if (argc < 2 || kstrcmp(argv[1], "screen")) return 0;
    splash_goodbye(restart, SCREEN_MS);
    return 1;
}

int cmd_reboot(int argc, char **argv, char *out, uint32_t max) {
    if (screen_only(argc, argv, 1)) return 0;
    cmd_printf(out, max, "\n[SYSTEM] Rebooting via 8042 Keyboard Controller...\n");
    power_prepare(1);
    outb(0x64, 0xFE);
    task_sleep_ms(200);
    acpi_reset();                        /* klavye denetleyicisi olmayan anakart */
    outb(0xCF9, 0x02);
    outb(0xCF9, 0x06);
    task_sleep_ms(200);
    power_failed();
    cmd_printf(out, max, "This machine cannot be restarted by software; use the reset button.\n");
    return -1;
}

void system_poweroff(void) {
    power_prepare(0);
    acpi_poweroff();
    outw(0x604, 0x2000);  /* ACPI tablosu olmayan QEMU */
    outw(0xB004, 0x2000); /* Bochs / eski QEMU */
    outw(0x4004, 0x3400); /* VirtualBox */
    task_sleep_ms(500);
    power_failed();
}

int cmd_shutdown(int argc, char **argv, char *out, uint32_t max) {
    if (screen_only(argc, argv, 0)) return 0;
    cmd_printf(out, max, "\n[SYSTEM] Shutting down...\n");
    system_poweroff();
    cmd_printf(out, max, "This machine cannot be turned off by software. The log is on the disk; use the power button.\n");
    return -1;
}

int cmd_echo(int argc, char **argv, char *out, uint32_t max) {
    for (int i = 1; i < argc; i++) {
        cmd_printf(out, max, "%s%s", argv[i], (i == argc - 1) ? "" : " ");
    }
    cmd_printf(out, max, "\n");
    return 0;
}

