/* =============================================================================
 * ZeruX OS — System Shell Commands
 * File: kernel/commands/cmd_sys.c
 * =============================================================================
 */

#include "shell_cmd.h"
#include "version.h"
#include "vfs.h"
#include "ports.h"
#include "rtc.h"
#include "klog.h"
#include "fat32.h"
#include "keyboard.h"
#include "panic.h"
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
        cmd_printf(out, max, "ZeruX " ZERUX_VERSION " (IA-32)\n");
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

int cmd_dmesg(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    char *buf = (char*)kmalloc(16384);
    if (buf) {
        uint32_t len = klog_dump(buf, 16383);
        buf[len] = '\0';
        cmd_printf(out, max, "%s\n", buf);
        kfree(buf);
    } else {
        cmd_printf(out, max, "dmesg: out of memory\n");
    }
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
    cmd_printf(out, max, "selftest: ayrintilar seri portta (UART)\n");
    int fails = selftest_run();
    if (fails < 0) cmd_printf(out, max, "selftest: cannot run (already running, or requested through /live/ctl)\n");
    else           cmd_printf(out, max, "selftest: %d basarisiz\n", fails);
    return fails ? -1 : 0;
}

int cmd_reboot(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    cmd_printf(out, max, "\n[SYSTEM] Rebooting via 8042 Keyboard Controller...\n");
    fw_config_wait();
    fat32_sync_all();
    outb(0x64, 0xFE);
    while (1) { /* Wait for CPU reset */ }
    return 0;
}

/* Yalnızca sanal makine portları bilinir. Gerçek donanımda kapatma ACPI
 * (FADT + _S5) ister; o yazılana kadar kullanıcı güç düğmesini kullanır. */
void system_poweroff(void) {
    fw_config_wait();
    klog_flush_to_disk();
    fat32_sync_all();
    outw(0x604, 0x2000);  /* QEMU */
    outw(0xB004, 0x2000); /* Bochs / eski QEMU */
    outw(0x4004, 0x3400); /* VirtualBox */
    task_sleep_ms(500);
}

int cmd_shutdown(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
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

