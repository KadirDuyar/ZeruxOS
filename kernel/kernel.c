/* =============================================================================
 * ZeruX OS — Kernel Entry Point
 * File: kernel/kernel.c
 * =============================================================================
 * Bootloader kernel'i 0x100000'e kopyalar ve kernel_main()'e atlar
 * (linker.ld, kernel_main'i .entry bölümüyle ilk bayta yerleştirir).
 *
 * Açılış sırası:
 *   1. CPU tabloları ve bellek (GDT/TSS, E820, PMM, paging, heap)
 *   2. Görevler, kesmeler, zamanlayıcı, syscall kapısı
 *   3. Aygıtlar (PCI, ATA, VBE, fare, USB)
 *   4. Dosya sistemleri (/, /user, /wire, /live, /disk/fat0)
 *   5. Ağ yığını
 *   6. Kesmeler açılır, diğer çekirdekler uyandırılır; servis thread'leri başlar (netd, klogd, shell, init, desktop)
 *   7. PID 0 boşta döngüsüne girer
 *
 * Testler artık açılışta çalışmaz: 'selftest' komutunu kullanın.
 * =============================================================================
 */

#include "acpi.h"
#include "vga.h"
#include "serial.h"
#include "klog.h"
#include "firewall.h"
#include "security.h"
#include "cpu.h"
#include "idt.h"
#include "isr.h"
#include "pic.h"
#include "irq.h"
#include "timer.h"
#include "random.h"
#include "keyboard.h"
#include "gdt.h"
#include "tss.h"
#include "boot_info.h"
#include "pmm.h"
#include "vmm.h"
#include "kheap.h"
#include "task.h"
#include "watchdog.h"
#include "scheduler.h"
#include "syscall.h"
#include "disk.h"
#include "vfs.h"
#include "devfs.h"
#include "procfs.h"
#include "fat32.h"
#include "rootfs.h"
#include "userfs.h"
#include "shell.h"
#include "usb.h"
#include "hda.h"
#include "pci.h"
#include "net.h"
#include "vbe.h"
#include "framebuffer.h"
#include "splash.h"
#include "boot_cfg.h"
#include "panic.h"
#include "selftest.h"
#include "mouse.h"
#include "smp.h"
#include <stddef.h>

#include "version.h"
#include "theme.h"
#include "tss.h"
#include "vmm.h"
#include "scheduler.h"

/* Linker script symbols */
extern uint8_t _kernel_start[];
extern uint8_t _kernel_end[];
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];

void kernel_main(boot_info_t *boot_info) __attribute__((section(".entry")));

/* =============================================================================
 * Servis thread'leri
 * =============================================================================
 */

/* Masaüstü (pencere yöneticisi + compositor). Kritik DEĞİL: bir pencere
 * uygulamasındaki hata yalnızca bu thread'i sonlandırır, shell, ağ ve
 * servisler çalışmaya devam eder. */
static void desktop_thread(void) {
    extern void wm_update(void);
    extern void compositor_compose(void);
    const uint32_t FRAME_MS = 20;
    uint32_t next = timer_get_uptime_ms();
    for (;;) {
        watchdog_beat("desktop");
        if (!splash_frame()) {
            wm_update();
            compositor_compose();
            vbe_refresh_screen();
        }

        /* Sabit kare aralığı: çizim süresi beklemeden düşülür. Geciken kareler
         * biriktirilmez; yavaş karede de diğer görevlere en az bir tick kalır. */
        next += FRAME_MS;
        int32_t left = (int32_t)(next - timer_get_uptime_ms());
        if (left < 10) { next = timer_get_uptime_ms() + 10; left = 10; }
        task_sleep_ms((uint32_t)left);
    }
}

/* Kullanıcı alanı servis yöneticisi (varsayılan /disk/fat0/bin/init.elf,
 * boot.cfg'de "init=" ile değiştirilebilir).
 * Servisleri (telnetd, ftpd...) kernel değil o başlatır ve izler; tanımlar
 * /disk/fat0/cfg/services.cfg dosyasındadır. Bulunamazsa sistem yine açılır,
 * yalnızca servisler çalışmaz (kernel konsolu ve masaüstü etkilenmez). */
#include "elf.h"
static void start_user_init(void) {
    const char *path = boot_cfg_get("init", "/disk/fat0/bin/init.elf");
    const char *argv[] = { "init", NULL };
    int pid = elf_spawn_detached(path, argv);
    if (pid < 0) kwarn("init", "cannot start %s (errno %d): no services", path, -pid);
}

static void print_boot_summary(void) {
    uint32_t ram_mb   = (uint32_t)(boot_info_get_total_usable_ram() >> 20);
    uint32_t free_mb  = (pmm_get_free_blocks() * 4) / 1024;
    uint32_t heap_mb  = kheap_get_total_size() >> 20;
    uint32_t heap_use = kheap_get_used_size() >> 10;
    const blk_dev_t *disk = disk_system();
    uint32_t fat_mb   = fat32_size_mb("/disk/fat0");
    uint32_t ms       = timer_get_uptime_ms();

    uint8_t mac[6];
    net_get_mac(mac);
    const char *hex = "0123456789abcdef";
    char mac_str[18];
    for (int i = 0; i < 6; i++) {
        mac_str[i * 3]     = hex[mac[i] >> 4];
        mac_str[i * 3 + 1] = hex[mac[i] & 0xF];
        mac_str[i * 3 + 2] = (i == 5) ? '\0' : ':';
    }

    serial_printf("\n  -------------------------------------------------------------\n");
    serial_printf("   ZeruX %s ready in %u.%u s\n", ZERUX_VERSION, ms / 1000, (ms % 1000) / 100);
    serial_printf("   cpu      %d of %d cores online\n", smp_cpu_online(), smp_cpu_found());
    serial_printf("   memory   %u MB RAM, %u MB free, heap %u MB (%u KB used)\n", ram_mb, free_mb, heap_mb, heap_use);
    if (disk) serial_printf("   disk     %s %u MB, /disk/fat0 %u MB FAT32\n", disk->name, disk->sectors / 2048, fat_mb);
    else      serial_printf("   disk     none\n");
    if (g_vbe_enabled) serial_printf("   video    %ux%ux%u VBE\n", g_vbe_width, g_vbe_height, g_vbe_bpp);
    serial_printf("   network  %s %s (address via DHCP)\n", net_nic_name(), mac_str);
    serial_printf("   log      level '%s' - 'loglevel debug' for details, 'dmesg' for history\n",
                  klog_level_name(klog_get_level()));
    serial_printf("  -------------------------------------------------------------\n\n");
}

/* =============================================================================
 * kernel_main — OS Entry Point
 * =============================================================================
 */
void kernel_main(boot_info_t *boot_info) {
    /* Erken UART işareti: serial_init'ten önce kernel'in başladığını kanıtlar */
    __asm__ volatile (
        "mov $0x3F8, %%dx\n\t"
        "mov $'[', %%al\n\t"  "out %%al, %%dx\n\t"
        "mov $'K', %%al\n\t"  "out %%al, %%dx\n\t"
        "mov $']', %%al\n\t"  "out %%al, %%dx\n\t"
        "mov $0x0D, %%al\n\t" "out %%al, %%dx\n\t"
        "mov $0x0A, %%al\n\t" "out %%al, %%dx\n\t"
        : : : "eax", "edx"
    );

    for (uint8_t *p = __bss_start; p < __bss_end; p++) *p = 0;

    klog_init();
    int serial = serial_init();
    serial_printf("\nZeruX %s (built %s %s) - %s kernel %u KB\n",
                  ZERUX_VERSION, __DATE__, __TIME__, ARCH_NAME,
                  (uint32_t)(_kernel_end - _kernel_start) / 1024);
    if (serial != SERIAL_OK) kinfo("serial", "no serial port; messages go to dmesg and the log files only");

    /* 1. CPU tabloları ve bellek */
    gdt_init();
    boot_info_init(boot_info);
    pmm_init(boot_info);
    vmm_init(boot_info);
    kheap_init(boot_info);
    vmm_protect_kernel();
    tss_init_double_fault((uintptr_t)vmm_get_kernel_page_directory());

    /* 2. Görevler, kesmeler, zamanlayıcı, syscall */
    task_init();
    idt_init();
    isr_init();
    irq_init();
    timer_init(100);
    random_init();
    keyboard_init();
    scheduler_init();
    syscall_init();

    /* 3. Aygıtlar */
    pci_init();
    disk_init();

    vbe_init(1024, 768, 32);
    fb_init();
    if (g_vbe_enabled) {
        vbe_fill_rect(0, 0, g_vbe_width, g_vbe_height, THEME_BLACK);
        vbe_draw_string(20, 20, "ZeruX " ZERUX_VERSION " - booting...", THEME_ACCENT, THEME_BLACK);
        vbe_refresh_screen();
    }

    extern void wm_init(void);
    wm_init();
    mouse_init();

    /* 4. Dosya sistemleri */
    vfs_init();
    rootfs_init();
    userfs_init();
    devfs_init();
    procfs_init();
    if (disk_mount_system() == -ZX_ENOENT) {
        /* USB bellekten açıldık: ayarlar da orada olduğundan USB'yi beklemeden ilerlenemez */
        cpu_sti();
        usb_init();
        disk_wait_usb(20000);
    }

    /* Açılış yapılandırması: /disk/fat0/cfg/boot.cfg (yoksa varsayılanlar) */
    boot_cfg_load();
    panic_load_language();
    sec_init();
    if (!keyboard_set_layout(boot_cfg_get("keyboard", "trq"))) kwarn("input", "boot.cfg: unknown keyboard layout, using trq");
    keyboard_sync_leds();

    /* 5. Ağ yığını */
    extern bool rtl8168_init(void);
    extern void rtl8139_init(void);
    extern void udp_init(void);
    extern void tcp_init(void);
    extern void dhcp_init(void);
    extern void dns_init(void);
    if (!rtl8168_init()) {
        rtl8139_init();
    }
    fw_init();
    fw_config_load();             /* paketler işlenmeden önce: korumasız an kalmasın */
    net_init();
    udp_init();
    tcp_init();
    dhcp_init();
    dns_init();

    /* 6. Kesmeleri aç, servisleri başlat */
    cpu_sti();
    smp_init();
    acpi_init();
    vmm_guard_null();             /* ACPI taraması BIOS veri alanını okudu; artık gerekmez */
    net_start_daemon();
    net_load_config();            /* DHCP keşfi burada başlar; yanıtı netd işler */

    int test_mode = boot_cfg_int("test", 0);
    if (g_vbe_enabled && !test_mode) splash_run();

    /* Konsol ve INIT başlamadan: onların çıktısı özetin ortasına karışmasın */
    print_boot_summary();

    services_start();
    usb_init();                   /* usb ve hda aygıt belleğini haritalar: ilk kullanıcı görevinden önce olmalı */
    hda_init();
    shell_init();
    start_user_init();

    if (g_vbe_enabled) kthread_create(desktop_thread, "desktop");

    /* "make test": testleri çalıştır, sonucu QEMU çıkış kodu olarak bildir */
    if (test_mode) selftest_start_test_mode();
    faultinject_start();          /* CFG/BOOT.CFG: inject=N (make test-fault) */

    /* 7. PID 0: boşta görevi. Yalnızca kesmeleri bekler; tüm iş thread'lerde. */
    scheduler_idle_loop();
}
