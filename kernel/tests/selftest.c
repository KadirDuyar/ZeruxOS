/* =============================================================================
 * ZeruX OS — Kernel regresyon testleri ("kalp çalışıyor mu?")
 * File: kernel/tests/selftest.c
 * =============================================================================
 * Çalıştırma:
 *   make test        otomatik: ekransız QEMU, sonuç make'in çıkış kodunda
 *   selftest         çalışan sistemde, konsol komutu olarak
 *
 * Çıktı biçimi (tools/test_report.py bunu okur):
 *   [PASS] grup: açıklama
 *   [FAIL] grup: açıklama
 *   === SONUC: geçen/toplam kernel testi ===
 *
 * Yeni test eklemek: bir test_xxx() yazın, check() ile sonuç bildirin ve
 * g_groups tablosuna ekleyin. Her grubun öncesi/sonrası bellek sızıntısı
 * otomatik ölçülür. Beklenen hatalar üreten testler bunu note() ile önceden
 * bildirir ki logdaki "kernel oops" satırı gerçek bir sorun sanılmasın.
 * =============================================================================
 */
#include "filelock.h"
#include "selftest.h"
#include "shell_cmd.h"
#include "boot_cfg.h"
#include "acpi.h"
#include "ata.h"
#include "cpu.h"
#include "ports.h"
#include "serial.h"
#include "klog.h"
#include "pmm.h"
#include "vmm.h"
#include "filemap.h"
#include "kheap.h"
#include "keyboard.h"
#include "task.h"
#include "timer.h"
#include "rtc.h"
#include "vfs.h"
#include "disk.h"
#include "fat32.h"
#include "blk.h"
#include "usb.h"
#include "font.h"
#include "panic.h"
#include "hda.h"
#include "pcm.h"
#include "pipe.h"
#include "sync.h"
#include "elf.h"
#include "security.h"
#include "socket.h"
#include "unix.h"
#include "events.h"
#include "kenv.h"
#include "net.h"
#include "rtl8139.h"
#include "tcp.h"
#include "dns.h"
#include "dhcp.h"
#include "firewall.h"
#include "libc.h"
#include "splash.h"
#include "theme.h"
#include "window.h"
#include "png.h"
#include "bmp.h"
#include "gfx2d.h"
#include "compositor.h"
#include "vbe.h"
#include "surface.h"
#include "smp.h"
#include "random.h"
#include "spinlock.h"
#include "zerux/abi.h"
#include <stdbool.h>
#include <stddef.h>

static int g_pass = 0, g_fail = 0;
static const char *g_group = "";
static volatile bool g_running = false;
static bool g_test_mode = false;

/* Satırlar kesmeye kapalı basılır: araya başka bir thread'in logu giremez */
static bool check(bool ok, const char *what) {
    uint32_t fl = irq_save();
    serial_printf("[%s] %s: %s\n", ok ? "PASS" : "FAIL", g_group, what);
    irq_restore(fl);
    if (ok) g_pass++; else g_fail++;
    return ok;
}

static void note(const char *what) {
    uint32_t fl = irq_save();
    serial_printf("[NOT ] %s: %s\n", g_group, what);
    irq_restore(fl);
}

static bool bytes_eq(const void *a, const void *b, uint32_t n) {
    const uint8_t *x = a, *y = b;
    for (uint32_t i = 0; i < n; i++) if (x[i] != y[i]) return false;
    return true;
}

static bool has_text(const char *s, const char *what) {
    for (; *s; s++) {
        uint32_t i = 0;
        while (what[i] && s[i] == what[i]) i++;
        if (!what[i]) return true;
    }
    return false;
}

static uint32_t str_len(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }

/* Deterministik veri: aynı konum her zaman aynı baytı verir */
static uint8_t pattern(uint32_t i) { return (uint8_t)(i * 31u + (i >> 8) * 7u + 5u); }

/* Bu thread'in çocuğu olan bir kernel thread'i başlat (normalde ebeveyn PID 1'dir) */
static int spawn_thread(void (*fn)(void), const char *name, void *arg) {
    uint32_t fl = irq_save();              /* parent_pid yazılmadan çalışmaya başlamasın */
    task_t *t = kthread_create_arg(fn, name, arg);
    int pid = -1;
    if (t) {
        t->parent_pid = task_get_current()->pid;
        pid = (int)t->pid;
    }
    irq_restore(fl);
    return pid;
}

/* Çocuğu en fazla timeout_ms bekle. Dönüş: true = bitti (*status dolu) */
static bool wait_child(int pid, int32_t *status, uint32_t timeout_ms) {
    uint32_t start = timer_get_uptime_ms();
    for (;;) {
        if (task_wait(pid, status, 1) == pid) return true;
        if (timer_get_uptime_ms() - start > timeout_ms) return false;
        task_sleep_ms(10);
    }
}

/* ── Bellek ─────────────────────────────────────────────────────────────── */

static void test_pmm(void) {
    uint32_t before = pmm_get_free_blocks();
    uint8_t *a = pmm_alloc_block();
    uint8_t *b = pmm_alloc_block();
    check(a && b && a != b, "iki farkli sayfa ayrildi");
    check((((uintptr_t)a | (uintptr_t)b) & 0xFFF) == 0, "sayfalar 4 KB hizali");
    if (a && b) {
        for (int i = 0; i < 4096; i++) { a[i] = 0xAA; b[i] = 0x55; }
        bool ok = true;
        for (int i = 0; i < 4096; i++) if (a[i] != 0xAA || b[i] != 0x55) ok = false;
        check(ok, "sayfalar birbirinin ustune yazmiyor");
    }
    pmm_free_block(a);
    pmm_free_block(b);
    pmm_free_block(b);                  /* çift bırakma: loga yazılır, sayaç değişmez */
    pmm_free_block(NULL);
    check(pmm_get_free_blocks() == before, "cift ve gecersiz sayfa birakma reddediliyor");

    uint8_t *run = pmm_alloc_blocks(8);
    check(run != NULL, "8 ardisik sayfa ayrildi");
    if (run) pmm_free_blocks(run, 8);
    check(pmm_get_free_blocks() == before, "bos sayfa sayisi eski degerine dondu");

    void *low = pmm_alloc_block(), *next = pmm_alloc_block();
    pmm_free_block(low);
    void *again = pmm_alloc_block();
    check(low && again == low, "birakilan alt sayfa yeniden veriliyor");
    pmm_free_block(again);
    pmm_free_block(next);
}

/* RAM'in tamamı kullanılıyor mu ve kernel en üst sayfaya kadar erişebiliyor mu? */
static void test_ram(void) {
    page_directory_t *kdir = vmm_get_kernel_page_directory();
    uint32_t total = pmm_get_total_blocks();
    uint32_t usable_mb = (uint32_t)(boot_info_get_total_usable_ram() >> 20);
    uint32_t limit_mb = (uint32_t)(VMM_RAM_LIMIT >> 20), want_mb = usable_mb < limit_mb ? usable_mb : limit_mb;
    serial_printf("  RAM: %u MB, kullanilan ust sinir: %u MB\n", usable_mb, total / 256);
    /* 6 GB'lik makinede sınırın altında ayrılmış bölge olabilir: 16 MB pay */
    check(total / 256 + 16 >= want_mb && total <= VMM_RAM_LIMIT / PMM_PAGE_SIZE,
          "RAM'in tamami (32 bitte en fazla 1 GB) kullanima acik");

    const boot_info_t *bi = boot_info_get();
    const e820_entry_t *map = (const e820_entry_t *)(uintptr_t)bi->e820_addr;
    bool ok = true;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < bi->e820_count; i++) {
        if (map[i].type != E820_TYPE_USABLE) continue;
        for (uint64_t a = (map[i].base_addr + 4095) & ~4095ull; a + 4096 <= map[i].base_addr + map[i].length; a += 4096) {
            if (a == 0 || a >= (uint64_t)total * PMM_PAGE_SIZE) continue;
            if (vmm_get_physical_address(kdir, (uintptr_t)a) != a) ok = false;
            seen++;
        }
    }
    check(ok && seen > pmm_get_free_blocks(), "birebir harita en ust sayfaya kadar eksiksiz");

    /* 4 GB'ın üstü varsa programlar oradan, aygıtlar altından bellek alır; iki uç birbirine yansımamalı */
    uint32_t before = pmm_get_free_blocks();
    volatile uint32_t *page = pmm_alloc_block(), *dma = pmm_alloc_dma(4);
    ok = page && dma && ((uint64_t)(uintptr_t)dma + 4 * 4096) >> 32 == 0 && (total <= 0x100000u || (uint64_t)(uintptr_t)page >> 32);
    if (ok) {
        volatile uint32_t *alias = (volatile uint32_t *)(uintptr_t)(uint32_t)(uintptr_t)page;
        *page = 0x5A455255u; dma[0] = 1; dma[4095] = 2;
        ok = *page == 0x5A455255u && dma[0] == 1 && dma[4095] == 2;
        if (total > 0x100000u && vmm_get_physical_address(kdir, (uintptr_t)alias)) ok = ok && *alias != 0x5A455255u;
    }
    check(ok, "DMA bellegi 4 GB altinda, program bellegi varsa ustunde");
    if (page) pmm_free_block((void *)page);
    if (dma)  pmm_free_blocks((void *)dma, 4);
    check(pmm_get_free_blocks() == before && !pmm_alloc_dma(0) && !pmm_alloc_dma(0x200000), "DMA sayfalari geri verildi, olmayacak boy reddedildi");
}

static void test_vmm(void) {
    page_directory_t *kdir = vmm_get_kernel_page_directory();
    const uintptr_t virt = HEAP_START_VIRT_ADDR + 0xFC00000u;     /* kernel heap'inin ve yığınların üstü: boş */
    uint32_t *phys = pmm_alloc_block();
    if (!check(phys != NULL, "test sayfasi")) return;

    check(vmm_map_page(kdir, virt, (uintptr_t)phys, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE) == 0, "sayfa haritalandi");
    check(vmm_get_physical_address(kdir, virt + 0x123) == (uintptr_t)phys + 0x123, "sanal -> fiziksel cevirisi");
    *(volatile uint32_t *)(uintptr_t)virt = 0xCAFEBABEu;
    check(*(volatile uint32_t *)phys == 0xCAFEBABEu, "sanal adrese yazilan fizikselde gorunuyor");
    vmm_unmap_page(kdir, virt);
    check(vmm_get_physical_address(kdir, virt) == 0, "harita kaldirildi");
    pmm_free_block(phys);

    /* Sayfa tablosunun kendisini de geri ver (vmm_unmap_page tabloyu bırakmaz) */
    arch_dir_entry_t pde = *vmm_dir_entry(kdir, virt);
    *vmm_dir_entry(kdir, virt) = 0;
    if (pde & VMM_FLAG_PRESENT) pmm_free_block((void *)(uintptr_t)(pde & ~(arch_dir_entry_t)0xFFF));

    check(cpu_read_cr0() & CR0_WP, "salt okunur sayfa kernel icin de salt okunur (CR0.WP)");

    check(vmm_get_physical_address(kdir, 0) == 0, "0. sayfa haritada yok");
    uint8_t *ks = kstack_alloc();
    if (check(ks != NULL, "kernel yigini")) {
        check(kstack_is_guard((uintptr_t)ks - 4) && vmm_get_physical_address(kdir, (uintptr_t)ks - 4) == 0 &&
              vmm_get_physical_address(kdir, (uintptr_t)ks) != 0, "yiginin alti koruma alani");
        kstack_free(ks);
    }

    /* Regresyon: kernel heap'i Ring 3'e açık olmamalı */
    uintptr_t h = HEAP_START_VIRT_ADDR;
    uint32_t page;
    check(vmm_page(kdir, h, &page) && !(page & VMM_FLAG_USER), "kernel heap'i kullanici programlarina kapali");

    /* Kullanıcı dizini: kernel tabloları ortak, kullanıcı sayfaları özel */
    uint32_t before = pmm_get_free_blocks();
    bool ok;
    page_directory_t *u = vmm_create_user_dir();
    void *ro = pmm_alloc_block(), *rw = pmm_alloc_block();
    if (!check(u && ro && rw, "kullanici dizini")) return;
    const uintptr_t U = VMM_USER_BASE;
    const uint32_t flags = VMM_FLAG_PRESENT | VMM_FLAG_USER;
    check(vmm_map_page(u, U, (uintptr_t)ro, flags) == 0 &&
          vmm_map_page(u, U + 4096, (uintptr_t)rw, flags | VMM_FLAG_WRITABLE) == 0,
          "kullanici alanindaki kullanici sayfalari haritalandi");
    check(vmm_map_page(u, h, (uintptr_t)rw, flags | VMM_FLAG_WRITABLE) < 0,
          "kernel'in ortak tablosuna kullanici sayfasi konamaz");
    check(vmm_user_range_ok(u, U, 8192, 0) && !vmm_user_range_ok(u, U, 8192, 1) &&
          vmm_user_range_ok(u, U + 4096, 4096, 1), "salt okunur sayfaya yazma izni verilmez");
    check(!vmm_user_range_ok(u, U + 4096, 4097, 0) && !vmm_user_range_ok(u, U, 0xFFFFFFFFu, 0) &&
          !vmm_user_range_ok(u, h, 16, 0) && !vmm_user_range_ok(u, 0x00101000u, 16, 0) &&
          !vmm_user_range_ok(u, U, 0, 0), "aralik denetimi: uzunluk, tasma, kernel adresleri");
    /* İlk dokunuşta ayrılan sayfa: 4 söz; biri doldurulur, biri bırakılır, ikisi dizinle birlikte silinir */
    const uintptr_t L = U + 0x10000;
    uint32_t owed = vmm_lazy_pages(), left, lazy = VMM_FLAG_USER | VMM_FLAG_WRITABLE | VMM_FLAG_NOEXEC;
    ok = true;
    for (int i = 0; i < 4; i++) ok = ok && vmm_reserve_page(u, L + (uintptr_t)i * 4096, i == 3 ? lazy & ~(uint32_t)VMM_FLAG_WRITABLE : lazy) == 0;
    left = pmm_get_free_blocks();
    check(ok && vmm_lazy_pages() == owed + 4 && vmm_get_physical_address(u, L) == 0 && vmm_user_range_ok(u, L, 3 * 4096, 1) &&
          !vmm_user_range_ok(u, L, 4 * 4096, 1) && !vmm_user_range_ok(u, L, 5 * 4096, 0) && vmm_pages_available() + vmm_lazy_pages() == left,
          "soz verilen sayfa: cerceve almaz, izinleri gecerli");
    ok = vmm_fault_in(u, L + 0x123) == 1;
    const uint32_t *got = (const uint32_t *)vmm_get_physical_address(u, L);
    for (int i = 0; got && i < 1024; i++) ok = ok && got[i] == 0;
    vmm_page(u, L, &page);
    check(ok && got && pmm_get_free_blocks() == left - 1 && vmm_lazy_pages() == owed + 3 && (page & VMM_FLAG_WRITABLE) && !(page & VMM_FLAG_LAZY),
          "soz verilen sayfa: ilk dokunusta sifirli cerceve");
    check(vmm_fault_in(u, L) == 0 && vmm_fault_in(u, L + 4 * 4096) == 0 && vmm_fault_in(u, h) == 0 && vmm_fault_in(u, 0) == 0,
          "soz verilmemis adres doldurulmaz");
    left = pmm_get_free_blocks();
    owed = vmm_lazy_pages();
    check(vmm_user_range_ok(u, USER_STACK_LIMIT, USER_STACK_TOP - USER_STACK_LIMIT, 1) && !vmm_user_range_ok(u, USER_STACK_LIMIT - 1, 1, 0) &&
          !vmm_user_range_ok(u, USER_STACK_TOP, 1, 0) && vmm_fault_in(u, USER_STACK_LIMIT - 1) == 0 && vmm_fault_in(u, USER_STACK_TOP) == 0 &&
          vmm_fault_in(u, USER_STACK_LIMIT) == 1 && vmm_fault_in(u, USER_STACK_TOP - 1) == 1 && vmm_lazy_pages() == owed &&
          left - pmm_get_free_blocks() >= 2, "program yigini: 8 MB'a kadar dokundukca gelir, disi gelmez");
    owed -= 3;
    vmm_unmap_page(u, L + 4096);
    check(vmm_lazy_pages() == owed + 2 && !vmm_user_range_ok(u, L + 4096, 1, 0), "birakilan soz geri alindi");

    /* Regresyon: CPU'nun kopyada değiştirdiği "erişildi" biti (0x20), ortak
     * tabloyu özel sandırıp serbest bıraktırıyordu */
    *vmm_dir_entry(u, h) ^= 0x20u;
    vmm_free_dir(u);
    check(pmm_get_free_blocks() == before && vmm_lazy_pages() == owed, "dizin silinince yalnizca kendi sayfalari geri verildi");
}

/* mmap'in kernel yüzü: bölge listesi, izinler, sayım. Kesmeler kapalı çağrılır */
static void test_shared_frames(void) {
    uint32_t before = pmm_get_free_blocks();
    void *p = pmm_alloc_block();
    int ok = p && pmm_ref_block(p) == 0 && pmm_ref_block(p) == 0;
    pmm_free_block(p);
    pmm_free_block(p);
    ok = ok && pmm_get_free_blocks() == before - 1;
    for (uint32_t i = 0; i < 0xFFFFu; i++) ok = ok && pmm_ref_block(p) == 0;
    ok = ok && pmm_ref_block(p) < 0;
    for (uint32_t i = 0; i < 0x10000u; i++) pmm_free_block(p);
    check(ok && pmm_get_free_blocks() == before && pmm_ref_block(p) < 0, "pmm: ortak cerceve son sahibi birakinca bosalir, sayac tasmaz");
}

static void test_regions(void) {
    enum { P = 4096 };
    const uint32_t RW = ZX_PROT_READ | ZX_PROT_WRITE, FIX = ZX_MAP_FIXED;
    uint32_t used = kheap_get_used_size(), page;
    vm_regions_t g = { NULL, 0, 0 };
    page_directory_t *u = vmm_create_user_dir();
    if (!check(u != NULL, "bolge: dizin")) return;
    uintptr_t lo = VMM_MMAP_BASE + 0x400000u, hi = lo + 0x800000u;
    uint32_t fl = irq_save(), before = pmm_get_free_blocks(), owed = vmm_lazy_pages();
#define MAP(at, n, prot, flags) vmm_mmap(u, &g, lo, hi, at, (uintptr_t)(n) * P, prot, flags)
#define UNMAP(at, n)            vmm_munmap(u, &g, lo, hi, at, (uintptr_t)(n) * P)

    uintptr_t a = (uintptr_t)MAP(0, 16, ZX_PROT_NONE, 0), b = (uintptr_t)MAP(0, 16, ZX_PROT_NONE, 0);
    bool top = a == hi - 16 * P && b == a - 16 * P && g.count == 1 && pmm_get_free_blocks() == before && vmm_lazy_pages() == owed;
    bool none = !vmm_user_range_ok(u, a, 1, 0) && vmm_fault_in(u, a) == 0;
    bool open = vmm_mprotect(u, &g, b + 15 * P, 2 * P, RW) == 0 && vmm_lazy_pages() == owed + 2 && vmm_user_range_ok(u, a - P, 2 * P, 1) &&
                !vmm_user_range_ok(u, a - P, 2 * P + 1, 0) && vmm_fault_in(u, a) == 1 && vmm_lazy_pages() == owed + 1;
    uintptr_t phys = vmm_get_physical_address(u, a);
    uint32_t left = pmm_get_free_blocks();
    vmm_mprotect(u, &g, b, 32 * P, ZX_PROT_NONE);
    vmm_page(u, a, &page);
    bool shut = phys && vmm_lazy_pages() == owed && pmm_get_free_blocks() == left && !vmm_user_range_ok(u, a, 1, 0) && vmm_fault_in(u, a) == 0 &&
                !(page & VMM_FLAG_USER) && vmm_get_physical_address(u, a) == phys;
    bool back = vmm_mprotect(u, &g, a, P, ZX_PROT_READ) == 0 && vmm_get_physical_address(u, a) == phys && vmm_user_range_ok(u, a, P, 0) && !vmm_user_range_ok(u, a, P, 1);
    bool split = UNMAP(a + 4 * P, 1) == 0 && g.count == 2 && vmm_mprotect(u, &g, a, 8 * P, RW) == -ZX_ENOMEM && vmm_lazy_pages() == owed &&
                 MAP(a + 3 * P, 1, RW, ZX_MAP_FIXED_NOREPLACE) == -ZX_EEXIST && MAP(a + 4 * P, 1, RW, ZX_MAP_FIXED_NOREPLACE) == (intptr_t)(a + 4 * P) && g.count == 1;
    bool gap = UNMAP(a + 2 * P, 3) == 0 && MAP(0, 3, 0, 0) == (intptr_t)(a + 2 * P) && MAP(0, 1, 0, 0) == (intptr_t)(b - P) && g.count == 1;
    bool bad = MAP(lo - P, 1, 0, FIX) == -ZX_EINVAL && MAP(hi - P, 2, 0, FIX) == -ZX_EINVAL && MAP(a + 1, 1, 0, FIX) == -ZX_EINVAL && MAP(0, 0, 0, 0) == -ZX_EINVAL &&
               MAP(0, 0x800, 0, 0) == -ZX_ENOMEM && UNMAP(hi, 1) == -ZX_EINVAL && UNMAP(a, 17) == -ZX_EINVAL && UNMAP(a + 1, 1) == -ZX_EINVAL && UNMAP(a, 0) == -ZX_EINVAL &&
               !vmm_regions_hit(&g, lo, b - P) && vmm_regions_hit(&g, lo, b - P + 1);
    /* Dokunulmamış, dolu ve kapatılmış sayfa bir arada: biri munmap'le, kalanlar dizinle gider */
    MAP(lo, 3, RW, FIX);
    vmm_fault_in(u, lo + P);
    vmm_fault_in(u, lo + 2 * P);
    vmm_mprotect(u, &g, lo + 2 * P, P, ZX_PROT_NONE);
    left = pmm_get_free_blocks();
    bool drop = UNMAP(lo + P, 2) == 0 && pmm_get_free_blocks() == left + 2 && vmm_lazy_pages() == owed + 1;
    vmm_fault_in(u, lo);
    vmm_mprotect(u, &g, lo, P, ZX_PROT_NONE);
    vmm_free_dir(u);
    vmm_regions_free(&g);
    bool clean = pmm_get_free_blocks() == before + 1 && vmm_lazy_pages() == owed;            /* +1: dizinin kendisi */
    irq_restore(fl);
#undef MAP
#undef UNMAP
    check(top, "bolge: yukaridan asagi dizilir, degenler birlesir, bos ayirma RAM ve soz harcamaz");
    check(none, "bolge: acilmamis alan programa ve kernel'e kapali");
    check(open, "bolge: acilan sayfa soz olur, ilk dokunusta gelir");
    check(shut, "bolge: kapatilan sayfa cercevesini korur, soz geri alinir");
    check(back, "bolge: yeniden acilinca ayni cerceve, yalnizca okunur");
    check(split, "bolge: ortadan silinince bolunur, dolunca birlesir, arasi bos aralik acilmaz");
    check(gap, "bolge: en ustteki yeterli bosluk secilir");
    check(bad, "bolge: sinir disi, hizasiz ve bos istekler reddedilir");
    check(drop, "bolge: birakilan dolu ve kapali sayfalar geri verildi");
    check(clean && kheap_get_used_size() == used, "bolge: program bitince kapali sayfalar dahil hepsi geri verildi");
}

/* Dosyadan eşleme: okumayı sayan, içeriği yerinden belli sahte dosya (150 KB) */
#define MAPPED_SIZE 150000u
static uint32_t g_mapped_reads, g_mapped_size;
static uint8_t mapped_byte(uint32_t at) { return (uint8_t)(at * 7u + (at >> 12)); }
static int32_t mapped_read(vfs_node_t *node, uint32_t at, uint32_t size, uint8_t *to) {
    (void)node;
    g_mapped_reads++;
    if (at >= g_mapped_size) return 0;
    if (size > g_mapped_size - at) size = g_mapped_size - at;
    for (uint32_t i = 0; i < size; i++) to[i] = mapped_byte(at + i);
    return (int32_t)size;
}
static int32_t mapped_write(vfs_node_t *node, uint32_t at, uint32_t size, const uint8_t *from) { (void)node; (void)at; (void)from; return (int32_t)size; }
static int mapped_truncate(vfs_node_t *node, uint32_t size) { node->length = g_mapped_size = size; return 0; }

static void test_filemap(void) {
    if (!ARCH_LINUX) return;
    enum { P = 4096 };
    static vfs_node_ops_t ops = { .read = mapped_read, .write = mapped_write, .truncate = mapped_truncate };
    static vfs_node_t node = { .name = "mapped", .flags = VFS_FILE | VFS_KEEPS, .ops = &ops };
    const uint32_t RD = ZX_PROT_READ, RW = ZX_PROT_READ | ZX_PROT_WRITE;
    task_t *t = task_get_current();
    page_directory_t *u = vmm_create_user_dir(), *own = t->page_directory;
    vm_regions_t *g = &t->proc->regions;
    uintptr_t lo = VMM_MMAP_BASE + 0x400000u, hi = lo + 0x800000u, a, b;
    uint32_t used = kheap_get_used_size();
    if (!check(u != NULL && !g->count, "dosya sayfasi: dizin")) return;
    node.length = g_mapped_size = MAPPED_SIZE;
    g_mapped_reads = 0;
    uint32_t before = pmm_get_free_blocks(), fl = irq_save();
    t->page_directory = u;                       /* hata çağıranın işleminde aranır */
#define BYTE(va) (*(uint8_t *)vmm_get_physical_address(u, va))

    filemap_t *m = filemap_open(&node);
    a = m ? (uintptr_t)vmm_mmap_file(u, g, lo, hi, 0, 40 * P, RD, ZX_MAP_PRIVATE, m, 0) : 0;
    b = m ? (uintptr_t)vmm_mmap_file(u, g, lo, hi, 0, 4 * P, RW, ZX_MAP_PRIVATE, m, 2 * P) : 0;
    bool mapped = (intptr_t)a > 0 && (intptr_t)b > 0;
    if (m) filemap_drop(m);
    bool lazy = mapped && g_mapped_reads == 0 && vmm_get_physical_address(u, a) == 0;
    bool first = mapped && filemap_fault(u, a + 3 * P + 5) == 1 && BYTE(a + 3 * P + 5) == mapped_byte(3 * P + 5) && BYTE(a + 15 * P) == mapped_byte(15 * P) && !vmm_get_physical_address(u, a + 16 * P);
    uint32_t reads = g_mapped_reads;
    bool shared = first && filemap_fault(u, b + P) == 1 && g_mapped_reads == reads && vmm_get_physical_address(u, b + P) == vmm_get_physical_address(u, a + 3 * P);
    bool copied = shared && vmm_user_range_ok(u, b, 4 * P, 1) && vmm_unshare(u, b + P) == 1 && vmm_get_physical_address(u, b + P) != vmm_get_physical_address(u, a + 3 * P) &&
                  BYTE(b + P) == mapped_byte(3 * P);
    if (copied) BYTE(b + P) = 99;
    copied = copied && BYTE(a + 3 * P) == mapped_byte(3 * P) && vmm_unshare(u, a + 3 * P) == 0 && !vmm_user_range_ok(u, a, 1, 1);
    /* Son sayfanın artanı sıfır, sonrası yok; kernel de oradan okuyamaz */
    bool end = mapped && filemap_fault(u, a + 36 * P) == 1 && BYTE(a + MAPPED_SIZE - 1) == mapped_byte(MAPPED_SIZE - 1) && BYTE(a + MAPPED_SIZE) == 0 &&
               filemap_fault(u, a + 37 * P) == -2 && vmm_user_range_ok(u, a, 37 * P, 0) && !vmm_user_range_ok(u, a, 38 * P, 0);
    /* Ortasını kaldır: kalan iki parça dosyanın doğru yerini gösterir */
    bool split = mapped && vmm_munmap(u, g, lo, hi, a + 18 * P, P) == 0 && vmm_madvise(u, g, a + 19 * P, P, ZX_MADV_DONTNEED) == 0 &&
                 !vmm_get_physical_address(u, a + 19 * P) && filemap_fault(u, a + 19 * P) == 1 && BYTE(a + 19 * P) == mapped_byte(19 * P) && filemap_fault(u, a + 18 * P) == 0;
    int32_t fd = vfs_alloc_fd(&node, ZX_O_RDWR);
    static const uint8_t text[] = "yeni";
    bool written = mapped && vfs_pwrite(fd, text, 4, 5 * P - 2) == 4 && BYTE(a + 5 * P - 1) == 'e' && BYTE(a + 5 * P) == 'n' && BYTE(b + P) == 99;
    bool cut = mapped && vfs_truncate(fd, 6 * P + 10) == 0 && BYTE(a + 6 * P + 10) == 0 && BYTE(a + 6 * P + 9) == mapped_byte(6 * P + 9);
    vfs_close(fd);
    intptr_t sh = (m = filemap_open(&node)) ? vmm_mmap_file(u, g, lo, hi, 0, P, RD, ZX_MAP_SHARED, m, 0) : 0;
    bool readonly = sh > 0 && vmm_mprotect(u, g, (uintptr_t)sh, P, RW) == -ZX_EACCES && vmm_mmap_file(u, g, lo, hi, 0, P, RW, ZX_MAP_SHARED, m, 0) == -ZX_EACCES &&
                    vmm_mmap_file(u, g, lo, hi, 0, P, RD, ZX_MAP_PRIVATE, m, 5) == -ZX_EINVAL;
    if (m) filemap_drop(m);

    t->page_directory = own;
    vmm_switch_page_directory(own);              /* okurken görev değiştiyse işlemci u'ya geçmiştir */
    vmm_free_dir(u);
    bool idle = node.map != NULL && filemap_reclaim() > 0 && filemap_reclaim() == 0;
    vmm_regions_free(g);
    /* Boşta bekler: yeniden açınca ve read() ile diske gidilmez; silinince ve ayrılınca bırakılır */
    static uint8_t got[200];
    fd = vfs_alloc_fd(&node, ZX_O_RDONLY);
    bool kept = node.map != NULL && vfs_pread(fd, got, 200, 4000) == 200 && got[150] == mapped_byte(4150);
    reads = g_mapped_reads;
    kept = kept && vfs_pread(fd, got, 200, P) == 200 && g_mapped_reads == reads && filemap_pages() > 0 && vfs_pread(fd, got, 200, 6 * P) == 10 && vfs_pread(fd, got, 200, 7 * P) == 0;
    m = filemap_open(&node);
    filemap_forget(&node);
    bool gone = node.map == m;
    if (m) filemap_drop(m);
    gone = gone && !node.map && vfs_pread(fd, got, 8, 0) == 8 && node.map;
    vfs_close(fd);
    filemap_forget_idle();
    gone = gone && !node.map;
    irq_restore(fl);
#undef BYTE
    check(lazy, "dosya sayfasi: mmap hicbir sey okumaz");
    check(first, "dosya sayfasi: ilk dokunus 64 KB getirir, otesi bekler");
    check(shared, "dosya sayfasi: ikinci esleme diske gitmeden ayni cerceveyi alir");
    check(copied, "dosya sayfasi: ilk yazan kopyalar, dosya ve oteki esleme degismez");
    check(end, "dosya sayfasi: dosyanin artani sifir, sonundan otesi hata");
    check(split, "dosya sayfasi: ortadan kaldirma ve birakma sonrasi dogru yer okunur");
    check(written, "dosya sayfasi: dosyaya yazilan eslemede gorunur, kopyada gorunmez");
    check(cut, "dosya sayfasi: dosya kisalinca artani sifirlanir");
    check(readonly, "dosya sayfasi: ortak esleme yalnizca okunur, egri yer reddedilir");
    check(idle, "dosya sayfasi: kimsenin eslemedigi sayfalar geri alinir");
    check(kept, "dosya onbellegi: kapanan dosya RAM'de kalir, read() diske gitmez, dosyanin sonu dogru");
    check(gone, "dosya onbellegi: silinen ve ayrilan birimin dosyasi birakilir");
    check(pmm_get_free_blocks() + 4 >= before && kheap_get_used_size() <= used + 64, "dosya sayfasi: sizinti yok");
}

static void test_filelock(void) {
    static vfs_node_t a, b;
    enum { ME = FILELOCK_PROC(1000000), YOU = FILELOCK_PROC(1000001), RD = FILELOCK_READ, WR = FILELOCK_WRITE, NO = FILELOCK_NONE };
    uint32_t used = kheap_get_used_size(), count = filelock_count();
    bool ok = filelock_set(&a, 0, ME, WR, 0, 99) == 0 && filelock_set(&a, 0, YOU, RD, 99, 99) == -ZX_EAGAIN && filelock_set(&a, 0, YOU, WR, 100, FILELOCK_END) == 0;
    check(ok && filelock_set(&b, 0, YOU, WR, 0, 99) == 0 && filelock_set(&a, 1, YOU, WR, 0, FILELOCK_END) == 0, "kilit: aralik, baska dosya ve flock birbirini gormez");
    filelock_t l = { RD, 0, 45, 120 };
    ok = filelock_set(&a, 0, ME, NO, 40, 49) == 0 && filelock_count() == count + 5 && filelock_test(&a, YOU, &l) && l.type == WR && l.owner == ME && l.first == 50 && l.last == 99;
    check(ok && filelock_set(&a, 0, YOU, RD, 40, 49) == 0 && filelock_set(&a, 0, ME, WR, 39, 41) == -ZX_EAGAIN, "kilit: ortasi birakilinca bolunur");
    filelock_drop(&a, YOU);
    ok = filelock_count() == count + 3 && filelock_set(&a, 0, ME, WR, 40, 49) == 0 && filelock_count() == count + 2;      /* iki parça tek kilit oldu */
    ok = ok && filelock_set(&a, 0, ME, RD, 0, FILELOCK_END) == 0 && filelock_count() == count + 2 && filelock_set(&a, 0, YOU, RD, 0, 5) == 0 && filelock_set(&a, 0, YOU, WR, 0, 5) == -ZX_EAGAIN;
    check(ok, "kilit: komsular birlesir, yazmadan okumaya iner");
    filelock_drop(&a, ME); filelock_drop(&a, YOU); filelock_drop(&b, YOU);
    check(filelock_count() == count && kheap_get_used_size() <= used, "kilit: sahibi gidince hepsi birakildi");
}

static void test_heap(void) {
    uint32_t used = kheap_get_used_size();
    uint8_t *p[32];
    bool ok = true;
    for (int i = 0; i < 32; i++) {
        uint32_t n = 24u + (uint32_t)i * 37u;
        p[i] = kmalloc(n);
        if (!p[i] || ((uintptr_t)p[i] & 3)) { ok = false; continue; }
        for (uint32_t k = 0; k < n; k++) p[i][k] = (uint8_t)i;
    }
    check(ok, "32 farkli boyutta blok");
    for (int i = 0; i < 32; i += 2) { kfree(p[i]); p[i] = NULL; }   /* delikler oluştur */
    for (int i = 1; i < 32; i += 2) {
        for (uint32_t k = 0; p[i] && k < 24u + (uint32_t)i * 37u; k++) if (p[i][k] != (uint8_t)i) ok = false;
    }
    check(ok, "komsu blok serbest kalinca veri bozulmuyor");
    for (int i = 1; i < 32; i += 2) kfree(p[i]);

    uint8_t *z = kzalloc(5000);
    ok = (z != NULL);
    for (int i = 0; z && i < 5000; i++) if (z[i]) ok = false;
    check(ok, "kzalloc sifirliyor");
    kfree(z);

    check(kmalloc(0) == NULL, "kmalloc(0) -> NULL");
    note("kmalloc hatasi bekleniyor (heap'ten buyuk istek)");
    check(kmalloc(HEAP_INITIAL_SIZE_BYTES) == NULL, "heap'ten buyuk istek -> NULL");

    /* Diğer thread'ler de heap kullanır: kullanılan miktar kısa süre oynayabilir */
    for (int i = 0; i < 50 && kheap_get_used_size() > used; i++) task_sleep_ms(20);
    check(kheap_get_used_size() <= used, "tum bloklar birlestirilip geri verildi");
}

/* ── Görevler ───────────────────────────────────────────────────────────── */

static volatile uint32_t g_counter;

static void thread_exit42(void) { task_exit(42); }

static void thread_stress(void) {
    /* Heap'i eşzamanlı kullan: kilitsiz heap burada bozulurdu */
    for (int i = 0; i < 400; i++) {
        uint32_t n = 16u + (uint32_t)(i * 13 % 900);
        uint8_t *p = kmalloc(n);
        if (!p) task_exit(1);
        for (uint32_t k = 0; k < n; k++) p[k] = (uint8_t)n;
        if (i % 40 == 0) task_sleep_ms(10);
        for (uint32_t k = 0; k < n; k++) if (p[k] != (uint8_t)n) task_exit(2);
        kfree(p);
    }
    uint32_t fl = irq_save();
    g_counter++;
    irq_restore(fl);
}

static void thread_bad_pointer(void) {
    volatile uint32_t addr = 0xDEAD0000u;          /* haritalanmamış adres */
    *(volatile uint32_t *)(uintptr_t)addr = 1;
}

static void thread_invalid_opcode(void) { __asm__ volatile ("ud2"); }

/* Kesmeler kapalıyken kaçan vuruşlar sonra sayılır: saat TSC'ye göre ne geri kalır ne ileri kaçar */
static void test_lost_ticks(void) {
    uint64_t tsc = cpu_rdtsc(), ns = timer_get_ns(), last = ns;
    timer_sleep_ms(200);
    uint32_t per_ms = cpu_div64(cpu_rdtsc() - tsc, (uint32_t)(timer_get_ns() - ns) / 1000000u);
    bool back = false;
    tsc = cpu_rdtsc();
    ns  = timer_get_ns();
    for (int i = 0; i < 20; i++) {
        uint32_t fl = irq_save();
        for (uint64_t from = cpu_rdtsc(); cpu_rdtsc() - from < (uint64_t)per_ms * 50; ) {
            uint64_t now = timer_get_ns();
            back |= now < last;
            last = now;
        }
        irq_restore(fl);
        timer_sleep_ms(10);
    }
    int32_t real = (int32_t)cpu_div64(cpu_rdtsc() - tsc, per_ms), seen = (int32_t)((uint32_t)(timer_get_ns() - ns) / 1000000u);
    if (!check(real >= 1000 && seen - real < 30 && real - seen < 30 && !back, "kesmeler kapaliyken kacan vuruslar sayilir, saat geri gitmez"))
        serial_printf("       gecen: %d ms, sayilan: %d ms%s\n", real, seen, back ? ", geri gitti" : "");
}

static uint64_t next_second(void) {
    rtc_time_t a, b;
    rtc_read_time(&a);
    do rtc_read_time(&b); while (a.second == b.second);
    return timer_get_ns();
}

/* Saat yongasının iki saniyesi bizde de iki saniye: TSC'nin hızı yanlış ölçülürse saat hızlanır */
static void test_unix_time(void) {
    const rtc_time_t t = { .second = 5, .minute = 30, .hour = 1, .day = 1, .month = 3, .year = 2028 }, bad = { .year = 2027, .month = 13, .day = 1 };
    check(rtc_to_unix(&t, NULL) == 1835487005u && rtc_to_unix(&t, "180") == 1835487005u - 10800 && rtc_to_unix(&t, "-300") == 1835487005u + 18000 &&
          rtc_to_unix(&t, "99999") == 1835487005u && rtc_to_unix(&bad, NULL) == 1600000000u, "saat yongasi yerel saati tutarken UTC dogru");
}

static void test_clock_rate(void) {
    uint64_t t0 = next_second();
    next_second();
    uint32_t ms = (uint32_t)((uint32_t)((next_second() - t0) >> 10) / 1000u * 1024u / 1000u);
    if (!check(ms > 1800 && ms < 2200, "saat yongasiyla ayni hizda")) serial_printf("       2000 ms yerine %u ms\n", ms);
}

static void test_tasks(void) {
    int32_t st = 0;
    test_lost_ticks();
    test_unix_time();
    test_clock_rate();
    int pid = spawn_thread(thread_exit42, "t-exit", NULL);
    check(pid > 0 && wait_child(pid, &st, 2000) && st == 42, "thread cikis kodu ebeveyne ulasti");

    uint32_t t0 = timer_get_uptime_ms();
    task_sleep_ms(100);
    uint32_t dt = timer_get_uptime_ms() - t0;
    check(dt >= 90 && dt < 1000, "task_sleep_ms(100) makul surede dondu");

    g_counter = 0;
    int kids[6];
    bool ok = true;
    for (int i = 0; i < 6; i++) kids[i] = spawn_thread(thread_stress, "t-stress", NULL);
    for (int i = 0; i < 6; i++) {
        if (kids[i] < 0 || !wait_child(kids[i], &st, 20000) || st != 0) ok = false;
    }
    check(ok && g_counter == 6, "6 thread ayni anda kmalloc/kfree");
}

/* Kuyrukta bekleyen thread'ler: 0 = süresiz semafor beklemesi başarıyla bitti */
static void thread_sem_waiter(void) {
    g_counter++;
    task_exit(k_sem_wait((zx_kernel_object_t *)task_get_current()->karg, WAIT_FOREVER));
}

static zx_kernel_object_t *g_ping, *g_pong;

static void thread_pong(void) {
    for (int i = 0; i < 50; i++) if (k_sem_wait(g_ping, 5000) != 0 || k_sem_release(g_pong, 1, NULL) != 0) task_exit(1);
    task_exit(0);
}

/* Boşta görevi sıraya girseydi her geçişte bir zaman dilimi (20 ms) yitirilirdi */
static void test_switch_cost(void) {
    int32_t st = -1;
    g_ping = k_sem_create(0, 1);
    g_pong = k_sem_create(0, 1);
    if (!check(g_ping && g_pong, "iki semafor")) return;
    int pid = spawn_thread(thread_pong, "t-pong", NULL);
    uint32_t t0 = timer_get_uptime_ms();
    bool ok = pid > 0;
    for (int i = 0; i < 50 && ok; i++) ok = k_sem_release(g_ping, 1, NULL) == 0 && k_sem_wait(g_pong, 5000) == 0;
    uint32_t dt = timer_get_uptime_ms() - t0;
    if (!check(ok && dt < 300, "50 semafor gidis donusu 300 ms'den kisa")) serial_printf("       sure: %u ms\n", dt);
    check(pid > 0 && wait_child(pid, &st, 5000) && st == 0, "karsi thread bitti");
    zx_obj_deref(g_ping);
    zx_obj_deref(g_pong);
}

/* Her thread x87 (64 bitte SSE de) yazmacına kendi sayısını koyar, uyur ve geri okur */
static volatile int g_fpu_bad;
static void fpu_thread(void) {
    int32_t mine = (int32_t)(uintptr_t)task_get_current()->karg, back;
    for (int i = 0; i < 20; i++) {
        __asm__ volatile ("fninit; fildl %0" : : "m"(mine));
        task_sleep_ms(10);
        __asm__ volatile ("fistpl %0" : "=m"(back));
        if (back != mine) g_fpu_bad++;
#ifdef __x86_64__
        __asm__ volatile ("movd %0, %%xmm15" : : "m"(mine));
        task_sleep_ms(10);
        __asm__ volatile ("movd %%xmm15, %0" : "=m"(back));
        if (back != mine) g_fpu_bad++;
#endif
    }
}

static void test_fpu(void) {
    int32_t st;
    g_fpu_bad = 0;
    int a = spawn_thread(fpu_thread, "fpu1", (void *)1111), b = spawn_thread(fpu_thread, "fpu2", (void *)2222);
    bool done = a > 0 && b > 0 && wait_child(a, &st, 3000);
    done = wait_child(b, &st, 3000) && done;
    check(done && g_fpu_bad == 0, "x87/SSE yazmaclari gorevler arasinda karismiyor");
}

static void test_sync(void) {
    test_switch_cost();
    zx_kernel_object_t *sem = k_sem_create(1, 3), *mut = k_mutex_create(0), *evt = k_event_create(1, 0);
    if (!check(sem && mut && evt, "semafor, mutex, olay")) return;
    check(k_sem_wait(sem, WAIT_FOREVER) == 0 && k_sem_wait(sem, 0) == -ZXE_TIMEOUT, "semafor sayaci");
    uint32_t t0 = timer_get_uptime_ms();
    int r = k_sem_wait(sem, 100);
    uint32_t dt = timer_get_uptime_ms() - t0;
    check(r == -ZXE_TIMEOUT && dt >= 90 && dt < 1000, "100 ms zaman asimi");
    check(k_sem_release(sem, 4, NULL) < 0 && k_sem_release(sem, 0, NULL) < 0, "ust siniri asan birakma reddedilir");
    check(k_sem_wait(mut, 0) == -ZXE_INVALID_HANDLE && k_mutex_lock(evt, 0) == -ZXE_INVALID_HANDLE, "tur karisikligi reddedilir");
    check(k_event_wait(evt, 0) == -ZXE_TIMEOUT && k_event_set(evt) == 0 && k_event_wait(evt, 0) == 0 &&
          k_event_wait(evt, 0) == 0, "elle sifirlanan olay acik kalir");

    /* İki bekleyenden biri öldürülür: kuyrukta sarkan kayıt kalmamalı, diğeri uyanmalı */
    g_counter = 0;
    int a = spawn_thread(thread_sem_waiter, "t-wait1", sem), b = spawn_thread(thread_sem_waiter, "t-wait2", sem);
    for (int i = 0; i < 100 && g_counter < 2; i++) task_sleep_ms(10);
    task_sleep_ms(50);
    int32_t st = 0;
    task_kill(a);
    check(wait_child(a, &st, 2000) && st == -1, "bekleyen thread olduruldu");
    st = -1;
    check(k_sem_release(sem, 1, NULL) == 0 && wait_child(b, &st, 2000) && st == 0, "diger bekleyen uyandi");
    check(k_sem_wait(sem, 0) == -ZXE_TIMEOUT, "olen thread sayaci tuketmedi");
    zx_obj_deref(sem);
    zx_obj_deref(mut);
    zx_obj_deref(evt);
}

static void thread_null_write(void) {
    volatile uint32_t *p = NULL;
    __asm__ volatile ("" : "+r"(p));       /* derleyici NULL olduğunu bilmesin */
    p[2] = 1;
    task_exit(0);
}

static void thread_code_write(void) {
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)thread_null_write;
    *p = *p;                               /* koruma yoksa bile zararsız */
    task_exit(0);
}

static uint32_t __attribute__((noinline)) eat_stack(uint32_t n) {
    volatile uint8_t pad[256];
    for (int i = 0; i < 256; i++) pad[i] = (uint8_t)n;
    return n ? eat_stack(n - 1) + pad[n & 255] : pad[3];
}

static void thread_overflow(void) { task_exit((int32_t)(eat_stack(4000) & 1)); }

static void test_oops(void) {
    int32_t st = 0;
    note("sonraki 5 'kernel oops' raporu bilerek uretiliyor");
    int pid = spawn_thread(thread_bad_pointer, "t-badptr", NULL);
    check(pid > 0 && wait_child(pid, &st, 5000) && st == -1, "gecersiz adrese yazan thread olduruldu, sistem ayakta");
    pid = spawn_thread(thread_invalid_opcode, "t-ud2", NULL);
    check(pid > 0 && wait_child(pid, &st, 5000) && st == -1, "gecersiz komut calistiran thread olduruldu");
    pid = spawn_thread(thread_null_write, "t-null", NULL);
    check(pid > 0 && wait_child(pid, &st, 5000) && st == -1, "NULL isaretciye yazan thread olduruldu");
    pid = spawn_thread(thread_code_write, "t-code", NULL);
    check(pid > 0 && wait_child(pid, &st, 5000) && st == -1, "kernel koduna yazan thread olduruldu");
    pid = spawn_thread(thread_overflow, "t-stack", NULL);
    check(pid > 0 && wait_child(pid, &st, 5000) && st == -1, "kernel yiginini tasiran thread olduruldu, sistem ayakta");
    check(cpu_read_cr0() & CR0_WP, "salt okunur sayfa korumasi hala acik");
}

/* ── Dosya sistemi ──────────────────────────────────────────────────────── */

#define T_DIR  "/disk/fat0/ktest"
#define T_FILE "/disk/fat0/ktest/data.bin"

static int write_file(const char *path, const void *data, uint32_t len) {
    if (!vfs_lookup(path) && vfs_create(path) < 0) return -1;
    int fd = vfs_open(path, 0);
    if (fd < 0) return -1;
    int32_t w = vfs_write(fd, data, len);
    vfs_close(fd);
    return (w == (int32_t)len) ? 0 : -1;
}

/* dizinde adı (harfleriyle birlikte) tam olarak bu olan kaç girdi var? */
static int count_name(const char *dir, const char *name) {
    int fd = vfs_open(dir, 0), n = 0;
    struct dirent *de;
    for (uint32_t i = 0; fd >= 0 && (de = vfs_readdir(fd, i)) != NULL; i++) n += kstrcmp(de->name, name) == 0;
    if (fd >= 0) vfs_close(fd);
    return n;
}

#define T_NAMES "/disk/fat0/ktest2"

/* T_NAMES içindeki yol; aynı ifadede iki kez kullanılabilsin diye iki tampon */
static const char *in_names(const char *name) {
    static char path[2][ZX_PATH_MAX];
    static uint32_t turn;
    char *p = path[turn++ & 1];
    uint32_t n = 0;
    for (const char *s = T_NAMES "/"; *s; s++) p[n++] = *s;
    for (; *name && n < ZX_PATH_MAX - 1; name++) p[n++] = *name;
    p[n] = '\0';
    return p;
}

static void test_names(void) {
    static const char D[] = T_NAMES, LONG[] = "Türkçe uzun adlı bir çalışma sayfası, son hâli.html";
    char name[] = "uzun dosya adi 00.html";
    vfs_mkdir(D);
    check(vfs_create(in_names("index.html")) == 0 && vfs_create(in_names("logo.png")) == 0 && vfs_create(in_names("Rapor.txt")) == 0 &&
          count_name(D, "index.html") == 1 && count_name(D, "logo.png") == 1 && count_name(D, "Rapor.txt") == 1,
          "adlar yazildigi gibi durur (html, png, Rapor)");
    check(vfs_create(in_names("INDEX.HTML")) == -ZX_EEXIST && vfs_lookup(in_names("Index.Html")) && vfs_lookup(in_names("INDEX~1.HTM")) == vfs_lookup(in_names("index.html")),
          "harf buyuklugu ayirmaz, 8.3 takma adi da bulur");
    check(vfs_create(in_names(LONG)) == 0 && count_name(D, LONG) == 1 && vfs_lookup(in_names(LONG)), "Turkce harfli uzun ad");
    check(vfs_rename(in_names("logo.png"), T_NAMES "/LOGO.png") == 0 && count_name(D, "LOGO.png") == 1 && count_name(D, "logo.png") == 0 &&
          vfs_rename(in_names("index.html"), T_NAMES "/Index.html") == 0 && count_name(D, "Index.html") == 1 && count_name(D, "index.html") == 0,
          "yalnizca harfleri degistiren yeniden adlandirma");
    check(vfs_create(in_names(".ayar")) == 0 && count_name(D, ".ayar") == 1 && vfs_create(in_names("nokta.")) == -ZX_EINVAL && vfs_create(in_names("a:b")) == -ZX_EINVAL &&
          vfs_create(in_names("\xC3")) == -ZX_EINVAL, "noktayla baslayan ad olur, gecersizler reddedilir");

    /* Aynı takma adı isteyen adlar: girdiler sektör sınırlarını aşar, dizin uzar */
    bool ok = true;
    for (int i = 0; i < 12 && ok; i++) { name[16] = (char)('0' + i % 10); name[15] = (char)('0' + i / 10); ok = vfs_create(in_names(name)) == 0; }
    for (int i = 0; i < 12 && ok; i++) { name[16] = (char)('0' + i % 10); name[15] = (char)('0' + i / 10); ok = count_name(D, name) == 1; }
    check(ok, "8 harfi ayni 12 uzun ad yan yana");
    for (int i = 0; i < 12 && ok; i++) { name[16] = (char)('0' + i % 10); name[15] = (char)('0' + i / 10); ok = vfs_unlink(in_names(name)) == 0; }
    check(ok && vfs_unlink(in_names("Index.html")) == 0 && vfs_unlink(in_names("LOGO.png")) == 0 && vfs_unlink(in_names("Rapor.txt")) == 0 &&
          vfs_unlink(in_names(LONG)) == 0 && vfs_unlink(in_names(".ayar")) == 0 && vfs_rmdir(D) == 0, "hepsi silindi, dizin bos");
}

static bool disk_in_use(void) {
    task_t *h = task_get_list_head(), *t = h;
    do { if (fat32_lock_held_by(t)) return true; t = t->next; } while (t != h);
    return false;
}

/* Yalnızca okur. Hiçbir görev disk komutunun ortasında değilken, kesmeler kapalı çalışır. */
static void test_disk(void) {
    blk_dev_t *disk = disk_system();
    if (!check(disk && disk->sectors > 4096, "disk var")) return;
    uint32_t total = disk->sectors;
    uint8_t *one = kmalloc(512), *many = kmalloc(BLK_MAX * 512 + 1), *after = kmalloc(BLK_MAX * 512);
    if (check(one && many && after, "tampon")) {
        uint32_t fl = irq_save();
        while (disk_in_use()) task_sleep_ms(10);
        uint8_t *at = many + 1;                          /* tek adres: sürücü hizaya güvenmemeli */
        bool ok = false, quiet = false;
        uint32_t bad = 0;
        /* USB okuması uyur, arada başka program bu sektörlere yazabilir: sonda yinelenen toplu okuma da
         * aynıysa yazan olmamıştır ve sonuç geçerlidir */
        for (int turn = 0; turn < 20 && !quiet; turn++) {
            ok = blk_read(disk, 2048, BLK_MAX, at) == 0;
            for (uint32_t s = 0; s < BLK_MAX && ok; s++) {
                bad = s;
                ok = blk_read(disk, 2048 + s, 1, one) == 0;
                for (uint32_t i = 0; i < 512 && ok; i++) ok = one[i] == at[s * 512 + i];
            }
            quiet = blk_read(disk, 2048, BLK_MAX, after) == 0;
            for (uint32_t i = 0; i < BLK_MAX * 512 && quiet; i++) quiet = after[i] == at[i];
        }
        irq_restore(fl);
        if (!ok || !quiet) serial_printf("       sektor %d farkli, %s\n", (int)(2048 + bad), quiet ? "yazan yok" : "icerik surekli degisiyor");
        ok = ok && quiet;
        check(ok, "256 sektor tek komutla, tek tek okunanla ayni");
        check(blk_read(disk, total - 1, 1, one) == 0, "diskin son sektoru okunur");
        check(blk_read(disk, total, 1, one) < 0 && blk_read(disk, total - 4, 8, many) < 0 && blk_write(disk, 0xFFFFFFFFu, 1, one) < 0,
              "disk disina cikan istek reddedilir");
    }
    if (one) kfree(one);
    if (many) kfree(many);
    if (after) kfree(after);
}

/* ── Bellekteki disk: bölüm tablosu, bağlama, çıkarma ───────────────────── */

#define RAM_SECTORS 520u
typedef struct { uint8_t *d; uint32_t writes, flushes, reads; volatile int slow; } ramdisk_t;

static int ram_read(blk_dev_t *b, uint32_t lba, uint32_t n, uint8_t *buf) {
    ramdisk_t *r = (ramdisk_t *)b->priv;
    const uint8_t *s = r->d + lba * 512;
    r->reads++;
    if (r->slow) task_sleep_ms(10);
    for (uint32_t i = 0; i < n * 512; i++) buf[i] = s[i];
    return 0;
}
static int ram_write(blk_dev_t *b, uint32_t lba, uint32_t n, const uint8_t *buf) {
    ramdisk_t *r = (ramdisk_t *)b->priv;
    for (uint32_t i = 0; i < n * 512; i++) r->d[lba * 512 + i] = buf[i];
    r->writes++;
    if (r->slow) task_sleep_ms(10);
    return 0;
}
static int ram_flush(blk_dev_t *b) { ((ramdisk_t *)b->priv)->flushes++; return 0; }

static void put_le(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (i * 8)); }

static void put_part(uint8_t *d, int i, uint8_t type, uint32_t start, uint32_t count) {
    uint8_t *e = d + 446 + i * 16;
    e[4] = type;
    put_le(e + 8, start, 4);
    put_le(e + 12, count, 4);
}

/* 8. sektörde 512 sektörlük FAT32: 2 ayrılmış, 2 x 4 FAT, 1 sektörlük cluster'lar. Boş alan çöp doludur. */
static void ram_format(uint8_t *d) {
    static const char OEM[] = "FAT32   ";
    for (uint32_t i = 0; i < RAM_SECTORS * 512; i++) d[i] = i < 18 * 512 ? 0 : 0xAA;
    for (uint32_t i = 18 * 512; i < 19 * 512; i++) d[i] = 0;                 /* kök dizin */
    put_part(d, 0, 0x0C, 8, 512);
    d[510] = 0x55; d[511] = 0xAA;
    uint8_t *b = d + 8 * 512;
    b[0] = 0xEB; b[2] = 0x90;
    put_le(b + 11, 512, 2);
    b[13] = 1; b[14] = 2; b[16] = 2;
    put_le(b + 32, 512, 4);
    put_le(b + 36, 4, 4);
    put_le(b + 44, 2, 4);
    b[48] = 1;
    for (int i = 0; i < 8; i++) b[82 + i] = (uint8_t)OEM[i];
    b[510] = 0x55; b[511] = 0xAA;
    put_le(b + 512, 0x41615252, 4);
    put_le(b + 512 + 484, 0x61417272, 4);
    put_le(b + 512 + 488, 7, 4);
    for (int k = 0; k < 2; k++) {
        put_le(d + (10 + k * 4) * 512, 0x0FFFFFF8, 4);
        put_le(d + (10 + k * 4) * 512 + 4, 0x0FFFFFFF, 4);
        put_le(d + (10 + k * 4) * 512 + 8, 0x0FFFFFFF, 4);
    }
}

/* Sessizlik çalar. Açılış sesi sürüyor olabilir: aygıtın boşalması beklenir */
static void test_volume(void) {
    int vol = pcm_volume(), mute = pcm_muted();
    static const char *const BAD[] = { "volume 101", "volume ", "volume -1", "volume 5x", "mute 2", "volume 99999999999", "", "ses" };
    bool ok = pcm_control("volume 40") == 0 && pcm_control("mute 1") == 0;
    for (uint32_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) ok = ok && pcm_control(BAD[i]) == -ZX_EINVAL;
    check(ok && pcm_volume() == 40 && pcm_muted() == 1, "ses duzeyi ayarlaniyor, bozuk komut bir sey degistirmiyor");
    char set[16] = "volume ";
    set[7] = (char)('0' + vol / 100); set[8] = (char)('0' + vol / 10 % 10); set[9] = (char)('0' + vol % 10);
    check(pcm_control(set) == 0 && pcm_control(mute ? "mute 1" : "mute 0") == 0 && pcm_volume() == vol && pcm_muted() == mute,
          "onceki ses duzeyi geri geldi");
}

static void test_sound(void) {
    test_volume();
    for (int i = 0; i < 200 && hda_pcm_queued(); i++) task_sleep_ms(20);              /* açılış sesi bitsin */
    hda_stream_t pos = { 0, 0 };
    int32_t fd = pcm_open(), more[PCM_STREAMS];
    if (!hda_present()) { check(fd == -ZX_ENOENT && !hda_pcm_write(&pos, (const int16_t *)&fd, 1), "aygit yok: acma reddedilir"); return; }
    if (!check(fd >= 0, "aygit acildi")) return;
    int n = 0;
    while (n < PCM_STREAMS && (more[n] = pcm_open()) >= 0) n++;
    check(n && n < PCM_STREAMS && more[n] == -ZX_EBUSY, "birden cok program acabilir, sinirdan sonra reddedilir");
    while (n--) vfs_close(more[n]);

    int16_t *zero = kzalloc(4800 * 4);
    uint32_t irqs = hda_irq_count(), start = hda_pcm_played(), late = hda_pcm_underruns(), t = timer_get_uptime_ms();
    bool ok = zero != NULL;
    for (int i = 0; i < 5 && ok; i++) ok = vfs_write(fd, zero, 4800 * 4) == 4800 * 4;
    t = timer_get_uptime_ms() - t;
    check(ok && t >= 250 && t < 1500, "500 ms ses: yazan, kuyruk bosaldikca ilerliyor");
    check(hda_irq_count() > irqs && hda_pcm_underruns() == late, "kesmeler geliyor, ses kesilmedi");
    for (int i = 0; i < 100 && hda_pcm_queued(); i++) task_sleep_ms(20);
    check(hda_pcm_queued() == 0 && hda_pcm_played() - start == 24000, "butun kareler calindi");

    uint32_t fl = irq_save(), put = 0;
    hda_pcm_stop();
    for (uint32_t k; zero && (k = hda_pcm_write(&pos, zero, 4800)); ) put += k;
    ok = put > HDA_QUEUE_MAX - 1024 && put < HDA_QUEUE_MAX + 1024 && hda_pcm_space(&pos) < 1024;     /* dolarken DMA da ilerler */
    hda_pcm_stop();
    ok = ok && hda_pcm_queued() == 0 && hda_pcm_space(&pos) == HDA_QUEUE_MAX;
    irq_restore(fl);
    check(ok, "dolu kuyruk fazlasini almiyor, durdurma bosaltiyor");
    hda_stream_t a = { 0, 0 }, b = { 0, 0 };
    fl = irq_save();
    uint32_t total = hda_pcm_played();
    ok = zero && hda_pcm_write(&a, zero, 1000) == 1000 && hda_pcm_write(&b, zero, 400) == 400 && hda_pcm_queued() == 1000 &&
         hda_pcm_space(&a) == HDA_QUEUE_MAX - 1000 && hda_pcm_space(&b) == HDA_QUEUE_MAX - 400 &&
         hda_pcm_write(&b, zero, 800) == 800 && hda_pcm_queued() == 1200;
    hda_pcm_stop();
    ok = ok && hda_pcm_played() == total && hda_pcm_space(&a) == HDA_QUEUE_MAX && hda_pcm_write(&a, zero, 10) == 10 && hda_pcm_queued() == 10;
    hda_pcm_stop();
    irq_restore(fl);
    check(ok, "iki ses ayni karelerde karisiyor, yerleri ayri");
    if (zero) kfree(zero);
    vfs_close(fd);
    fd = pcm_open();
    check(fd >= 0, "kapatinca yeniden acilir");
    if (fd >= 0) vfs_close(fd);
}

/* H55'in ikinci SATA denetleyicisi gibi: portları BAR'dan okunan IDE. QEMU'da böyle bir PCI kartı yoktur;
 * "make test" aynı portlara (0x1E8, 0x3EE) ISA IDE takar, PCI kaydı burada uydurulur */
static void test_fat_stamp(void) {
    rtc_time_t a = { .second = 58, .minute = 34, .hour = 21, .day = 27, .month = 12, .year = 2026 };
    rtc_time_t bad = { .day = 0, .month = 13, .year = 2026 }, old = { .day = 1, .month = 1, .year = 1970 };
    check(fat32_stamp(&a) == (0x5D9Bu << 16 | (21u << 11 | 34u << 5 | 29u)) && fat32_stamp(&bad) == 0x210000 && fat32_stamp(&old) == 0x210000,
          "FAT32: dosya tarihi; bozuk saat 1980 olur");
}

static void test_ata_native(void) {
    if (!boot_cfg_int("test", 0)) return;
    pci_device_t p = { .bus = 0, .device = 31, .function = 7, .class_id = 1, .subclass_id = 1, .prog_if = 0x8F, .bar0 = 0x1E9, .bar1 = 0x3ED };
    uint32_t n = 0;
    while (disk_get(n)) n++;
    ata_probe(&p);
    blk_dev_t *d = (blk_dev_t *)disk_get(n);
    uint8_t *s = kmalloc(1024);
    uint32_t mb;
    if (check(d && s && !disk_get(n + 1), "IDE: portlari BAR'dan gelen denetleyicide bir disk bulundu")) {
        bool ok = blk_read(d, 0, 2, s) == 0 && s[510] == 0x55 && s[511] == 0xAA && s[512] == 'R' && s[513] == 'R' && !kstrcmp(disk_part(n, 0, &mb), "FAT32");
        uint32_t last = d->sectors - 1;
        for (int i = 0; i < 512; i++) s[i] = (uint8_t)(i * 7);
        ok = ok && blk_write(d, last, 1, s) == 0 && blk_flush(d) == 0 && blk_read(d, last, 1, s + 512) == 0;
        for (int i = 0; i < 512 && ok; i++) ok = s[512 + i] == (uint8_t)(i * 7);
        check(ok, "IDE: o diskte okuma, yazma ve bolum tanima");
    }
    if (s) kfree(s);
}

static volatile int g_disk_hog;
static void thread_disk_hog(void) {
    for (uint32_t t0 = timer_get_uptime_ms(); g_disk_hog && timer_get_uptime_ms() - t0 < 3000; ) {
        vfs_create("/disk/ktest/hog.txt");
        vfs_unlink("/disk/ktest/hog.txt");
    }
}

static int broken_read(blk_dev_t *d, uint32_t lba, uint32_t n, uint8_t *buf) {
    (void)d; (void)lba; (void)n; (void)buf;
    return -1;
}

static void test_blk(void) {
    test_ata_native();
    test_fat_stamp();
    ramdisk_t ram = { kmalloc(RAM_SECTORS * 512), 0, 0, 0, 0 };
    blk_dev_t dev = { .name = "ram", .sectors = RAM_SECTORS, .read = ram_read, .write = ram_write, .flush = ram_flush, .priv = &ram };
    uint8_t *data = kmalloc(60000), *back = kmalloc(60000);
    blk_part_t p[BLK_MAX_PART];
    if (!check(ram.d && data && back, "bellek diski")) goto out;

    ram_format(ram.d);
    put_part(ram.d, 1, 0x0C, 500, 100);                  /* diskin dışına taşıyor */
    put_part(ram.d, 2, 0x83, 0xFFFFFFF0u, 0x20);         /* toplama taşması */
    put_part(ram.d, 3, 0x07, 100, 0);
    check(blk_partitions(&dev, p, BLK_MAX_PART) == 1 && p[0].start == 8 && p[0].sectors == 512, "MBR: gecerli bolum bulundu, taranlar atlandi");
    dev.read = broken_read;
    for (int i = 0; i < 3; i++) blk_read(&dev, 0, 1, back);
    uint8_t failed = dev.fails;
    dev.read = ram_read;
    check(failed == 3 && blk_read(&dev, 0, 1, back) == 0 && dev.fails == 0, "blk: art arda hatalar sayilir, basarili istek sifirlar");
    check(blk_read(&dev, RAM_SECTORS - 1, 2, back) < 0 && blk_read(&dev, 0xFFFFFFFFu, 2, back) < 0 && blk_read(&dev, 0, 0, back) < 0 &&
          blk_write(&dev, RAM_SECTORS, 1, back) < 0 && !ram.writes, "disk disina istek aygita ulasmaz");

    /* Genişletilmiş bölüm 300'de: içinde 302 ve 312'de iki bölüm; ikinci tablo başa dönen bir bağ taşır */
    put_part(ram.d, 1, 0x05, 300, 30);
    put_part(ram.d, 2, 0, 0, 0);
    put_part(ram.d, 3, 0, 0, 0);
    for (uint32_t i = 300 * 512; i < 313 * 512; i++) ram.d[i] = 0;
    put_part(ram.d + 300 * 512, 0, 0x07, 2, 6);
    put_part(ram.d + 300 * 512, 1, 0x05, 10, 10);
    put_part(ram.d + 310 * 512, 0, 0x83, 2, 5);
    put_part(ram.d + 310 * 512, 1, 0x05, 10, 10);
    for (uint32_t s = 300; s <= 310; s += 10) { ram.d[s * 512 + 510] = 0x55; ram.d[s * 512 + 511] = 0xAA; }
    for (int i = 0; i < 8; i++) ram.d[302 * 512 + 3 + i] = (uint8_t)"NTFS    "[i];
    check(blk_partitions(&dev, p, BLK_MAX_PART) == 3 && p[1].start == 302 && p[1].sectors == 6 && p[2].start == 312 && p[2].sectors == 5,
          "MBR: genisletilmis bolumun icindekiler bulundu, dongu izlenmedi");
    check(!kstrcmp(blk_fs_name(&dev, 8), "FAT32") && !kstrcmp(blk_fs_name(&dev, 302), "NTFS") && !kstrcmp(blk_fs_name(&dev, 312), "-"),
          "bolumlerin dosya sistemi taniniyor");

    for (uint32_t i = 0; i < 4 * 512; i++) ram.d[i] = 0;
    put_part(ram.d, 0, 0xEE, 1, 0xFFFFFFFFu);
    ram.d[510] = 0x55; ram.d[511] = 0xAA;
    for (int i = 0; i < 8; i++) ram.d[512 + i] = (uint8_t)"EFI PART"[i];
    put_le(ram.d + 512 + 72, 2, 4); put_le(ram.d + 512 + 80, 128, 4); put_le(ram.d + 512 + 84, 128, 4);
    uint8_t *e = ram.d + 1024;
    e[0] = 1; put_le(e + 32, 40, 4); put_le(e + 40, 99, 4);                                     /* geçerli */
    e[128] = 1; put_le(e + 128 + 32, 300, 4); put_le(e + 128 + 40, 200, 4);                     /* ters */
    e[256] = 1; put_le(e + 256 + 32, 10, 4); put_le(e + 256 + 36, 1, 4); put_le(e + 256 + 40, 20, 4);   /* 2 TB ötesi */
    e[512] = 1; put_le(e + 512 + 32, 200, 4); put_le(e + 512 + 40, 209, 4);                     /* ikinci sektörde */
    check(blk_partitions(&dev, p, BLK_MAX_PART) == 2 && p[0].start == 40 && p[0].sectors == 60 && p[1].start == 200 && p[1].sectors == 10,
          "GPT: gecerli bolumler bulundu, bozuklar atlandi");
    put_le(ram.d + 512 + 84, 3, 4);
    check(blk_partitions(&dev, p, BLK_MAX_PART) == 0 && fat32_mount("/disk/ktest", &dev) == -ZX_EINVAL, "GPT: bozuk baslik reddedilir");

    ram_format(ram.d);
    ram.writes = 0;
    if (!check(fat32_mount("/disk/ktest", &dev) == 0 && fat32_size_mb("/disk/fat0") > 0 && !ram.writes, "ikinci FAT32 birimi baglandi, bagliyken yazilmadi")) goto out;
    for (uint32_t i = 0; i < 60000; i++) data[i] = pattern(i);
    int32_t fd = -1;
    bool ok = vfs_create("/disk/ktest/a.bin") == 0 && (fd = vfs_open("/disk/ktest/a.bin", 0)) >= 0;
    ram.writes = 0;
    ok = ok && vfs_write(fd, data, 60000) == 60000;
    ok = ok && vfs_lseek(fd, 0, 0) == 0;
    for (uint32_t i = 0; i < 60000 && ok; i += 100) ok = vfs_write(fd, data + i, 100) == 100;
    check(ok && ram.writes <= 150, "60 KB tek seferde ve 100'er bayt: az sayida komut");
    check(fat32_unmount("/disk/ktest") == -ZX_EBUSY, "acik dosya varken cikarilamaz");
    check(vfs_sync(fd) == 0, "sync");
    vfs_close(fd);
    check(bytes_eq(ram.d + 10 * 512, ram.d + 14 * 512, 2048) && ram.flushes && ram.d[8 * 512 + 512 + 488] == 0xFF, "FAT kopyalari esit, FSInfo sifirlandi");

    /* Dosya sonunun ötesine yazınca arada eski veri (0xAA) görünmemeli */
    ok = vfs_create("/disk/ktest/b.bin") == 0 && (fd = vfs_open("/disk/ktest/b.bin", 0)) >= 0;
    ok = ok && vfs_write(fd, data, 10) == 10 && vfs_lseek(fd, 3000, 0) == 3000 && vfs_write(fd, data, 10) == 10 && vfs_lseek(fd, 0, 0) == 0 &&
         vfs_read(fd, back, 4000) == 3010 && bytes_eq(back, data, 10) && bytes_eq(back + 3000, data, 10);
    for (uint32_t i = 10; i < 3000 && ok; i++) ok = back[i] == 0;
    if (fd >= 0) vfs_close(fd);
    check(ok, "dosyadaki bosluk sifir okunur");
    check(vfs_rename("/disk/ktest/b.bin", "/disk/fat0/ktest-b.bin") == -ZX_EXDEV, "baska diske tasima EXDEV");

    /* Yer bitince hata; yazılan kısım bozulmaz */
    ok = vfs_create("/disk/ktest/dolu.bin") == 0 && (fd = vfs_open("/disk/ktest/dolu.bin", 0)) >= 0;
    int32_t r = 0;
    for (int i = 0; i < 6 && ok && (r = vfs_write(fd, data, 60000)) == 60000; i++) { }
    ok = ok && r >= 0 && r < 60000 && vfs_write(fd, data, 512) == -ZX_ENOSPC;
    if (fd >= 0) vfs_close(fd);
    check(ok && vfs_unlink("/disk/ktest/dolu.bin") == 0, "disk dolunca ENOSPC, dosya silinince yer acilir");

    ok = fat32_unmount("/disk/ktest") == 0 && !vfs_lookup("/disk/ktest") && fat32_mount("/disk/ktest", &dev) == 0;
    fd = vfs_open("/disk/ktest/a.bin", 0);
    check(ok && fd >= 0 && vfs_read(fd, back, 60000) == 60000 && bytes_eq(back, data, 60000), "cikarilip takilinca veri ayni");

    /* Bellek açık dosya varken çekilirse */
    dev.gone = 1;
    ram.writes = 0;
    ok = vfs_write(fd, data, 100) < 0;
    check(!vfs_lookup("/disk/ktest/a.bin") && vfs_lookup_error() == -ZX_EIO, "okunamayan disk: 'dosya yok' degil EIO");
    fat32_unmount_dev(&dev);
    ok = ok && !vfs_lookup("/disk/ktest") && vfs_lseek(fd, 0, 0) == 0 && vfs_read(fd, back, 10) == -ZX_EIO && vfs_write(fd, data, 10) == -ZX_EIO;
    vfs_close(fd);
    check(ok && !ram.writes, "cekilen bellekteki acik dosya EIO verir");
    dev.gone = 0;
    ok = fat32_mount("/disk/ktest", &dev) == 0 && vfs_lookup("/disk/ktest/a.bin");
    check(ok, "yeniden takilinca calisir");

    /* Klasörü gezgin gibi listele: her dosya için bir readdir, bir adla arama */
    char path[] = "/disk/ktest/cok/d000.txt";
    ok = vfs_mkdir("/disk/ktest/cok") == 0;
    for (int i = 0; i < 300 && ok; i++) {
        path[17] = (char)('0' + i / 100); path[18] = (char)('0' + i / 10 % 10); path[19] = (char)('0' + i % 10);
        ok = vfs_create(path) == 0;
    }
    vfs_node_t *dir = vfs_lookup("/disk/ktest/cok");
    struct dirent *de;
    uint32_t n = 0;
    int32_t dfd = vfs_open("/disk/ktest/cok", 0);       /* açık klasörün düğümü önbellekten atılmaz */
    ram.reads = 0;
    for (uint32_t i = 0; ok && dir && (de = dir->ops->readdir(dir, i)) != NULL; i++) {
        if (de->name[0] == '.') continue;
        path[17] = de->name[1]; path[18] = de->name[2]; path[19] = de->name[3];
        ok = vfs_lookup(path) != NULL;
        n++;
    }
    vfs_close(dfd);
    check(ok && n == 300 && ram.reads < 1500, "300 dosyali klasor: sure dosya sayisiyla orantili");
    path[17] = path[18] = path[19] = '0';
    ok = ok && vfs_unlink(path) == 0 && !vfs_lookup(path);
    path[19] = '1';
    check(ok && vfs_lookup(path) && !vfs_lookup("/disk/ktest/cok/yok.txt"), "silinen bulunmaz, komsusu bulunur");

    /* Vnode havuzu (256): daha fazla dosya art arda oluşturulup silinebilmeli */
    char name[] = "/disk/ktest/f000.tmp";
    ok = true;
    for (int i = 0; i < 300 && ok; i++) {
        name[13] = (char)('0' + i / 100); name[14] = (char)('0' + i / 10 % 10); name[15] = (char)('0' + i % 10);
        ok = vfs_create(name) == 0 && vfs_unlink(name) == 0;
    }
    check(ok, "300 dosya olustur/sil (vnode yeniden kullanimi)");

    /* Yavaş diskte durmadan çalışan görev varken ötekine de sıra gelmeli */
    ram.slow = g_disk_hog = 1;
    int pid = spawn_thread(thread_disk_hog, "t-disk", NULL);
    int32_t st;
    task_sleep_ms(100);
    uint32_t t0 = timer_get_uptime_ms();
    ok = vfs_create("/disk/ktest/sira.txt") == 0;
    t0 = timer_get_uptime_ms() - t0;
    g_disk_hog = 0;
    ok = pid > 0 && wait_child(pid, &st, 20000) && ok;
    ram.slow = 0;
    if (!check(ok && t0 < 1000, "disk kilidi: bekleyen goreve sira gelir")) serial_printf("       bekleme: %u ms\n", t0);
    check(fat32_unmount("/disk/ktest") == 0, "kalabalik bellek cikarildi");
    check(fat32_unmount("/disk/fat0") == -ZX_EBUSY && fat32_unmount("/yok") == -ZX_EINVAL, "sistem diski cikarilamaz");

    /* Rastgele bozulmuş birimler: bağlanabilir ya da reddedilir, ama kernel ayakta kalmalı */
    uint32_t seed = 12345;
    for (int i = 0; i < 200; i++) {
        ram_format(ram.d);
        for (int k = 0; k < 6; k++) { seed = seed * 1103515245u + 12345u; ram.d[8 * 512 + (seed >> 8) % (11 * 512)] = (uint8_t)(seed >> 20); }
        if (fat32_mount("/disk/ktest", &dev) < 0) continue;
        if ((fd = vfs_open("/disk/ktest", 0)) >= 0) { for (uint32_t k = 0; k < 20 && vfs_readdir(fd, k); k++) { } vfs_close(fd); }
        vfs_create("/disk/ktest/x");
        fat32_unmount("/disk/ktest");
    }
    check(!vfs_lookup("/disk/ktest"), "200 bozuk birim: kernel ayakta");
out:
    if (ram.d) kfree(ram.d);
    if (data)  kfree(data);
    if (back)  kfree(back);
}

/* ── USB: tanımlayıcılar ve klavye raporu ───────────────────────────────── */

static uint8_t g_fed[32];
static uint32_t g_fed_n;
static void feed_log(uint8_t sc) { if (g_fed_n < sizeof(g_fed)) g_fed[g_fed_n++] = sc; }

static bool kbd_gives(const uint8_t old[8], const uint8_t now[8], const uint8_t *want, uint32_t n) {
    g_fed_n = 0;
    usb_kbd_diff(old, now, feed_log);
    return g_fed_n == n && bytes_eq(g_fed, want, n);
}

static void test_panic_text(void) {
    const char *s = "Aç\xC4\x9Fz\xE2\x82\xAC";
    bool ok = font_next(&s) == 'A' && font_next(&s) == 0x80 && font_next(&s) == 0x82 && font_next(&s) == 'z' && font_next(&s) == '?' && !*s;
    s = "\xC5";                                                          /* yarım harf metnin sonunu aşmasın */
    check(ok && font_next(&s) == '?' && !*s && font8x16[0x8B][2], "kernel yazi tipi: Turkce harfler, tanimsiz ve yarim harf");
    const char *old = panic_language(NULL);
    ok = !kstrcmp(panic_language("tr"), "tr") && !kstrcmp(panic_language("xx"), "tr") && !kstrcmp(panic_language("en"), "en");
    panic_language(old);
    check(ok, "panik ekraninin dili");
}

static void test_usb(void) {
    static const uint8_t STICK[] = { 9, 2, 32, 0, 1, 1, 0, 0x80, 50,  9, 4, 0, 0, 2, 8, 6, 0x50, 0,
                                     7, 5, 0x81, 2, 0, 2, 0,  7, 5, 0x02, 2, 0, 2, 0 };
    usb_iface_t f[USB_MAX_IFACES];
    check(usb_parse_config(STICK, sizeof(STICK), f, USB_MAX_IFACES) == 1 && f[0].cls == 8 && f[0].proto == 0x50 && f[0].neps == 2 &&
          f[0].ep[0].addr == 0x81 && f[0].ep[0].mps == 512 && f[0].ep[1].addr == 2, "tanimlayici: USB bellek");
    static const uint8_t ZERO[] = { 9, 2, 32, 0, 1, 1, 0, 0x80, 50, 0, 4, 0, 0 }, CUT[] = { 9, 4, 0, 0, 1, 3, 1, 1, 0, 7, 5, 0x81 };
    static const uint8_t ALT[] = { 9, 4, 0, 1, 1, 8, 6, 0x50, 0, 7, 5, 0x81, 2, 0, 2, 0 }, NOIF[] = { 7, 5, 0x81, 2, 0, 2, 0 };
    static const uint8_t BADMPS[] = { 9, 4, 0, 0, 2, 3, 1, 1, 0, 7, 5, 0x81, 3, 0, 0, 1, 7, 5, 0x80, 3, 8, 0, 1 };
    check(usb_parse_config(ZERO, sizeof(ZERO), f, USB_MAX_IFACES) == 0 && usb_parse_config(ALT, sizeof(ALT), f, USB_MAX_IFACES) == 0 &&
          usb_parse_config(NOIF, sizeof(NOIF), f, USB_MAX_IFACES) == 0 && usb_parse_config(CUT, sizeof(CUT), f, USB_MAX_IFACES) == 1 && !f[0].neps &&
          usb_parse_config(BADMPS, sizeof(BADMPS), f, USB_MAX_IFACES) == 1 && !f[0].neps, "tanimlayici: sifir uzunluk, kesik kayit, gecersiz uc");
    uint8_t junk[128];
    uint32_t seed = 99;
    bool ok = true;
    for (int i = 0; i < 2000 && ok; i++) {
        for (uint32_t k = 0; k < sizeof(junk); k++) { seed = seed * 1103515245u + 12345u; junk[k] = (seed >> 16) & (k % 3 ? 0xFF : 0x0F); }
        int n = usb_parse_config(junk, sizeof(junk), f, USB_MAX_IFACES);
        ok = n >= 0 && n <= USB_MAX_IFACES;
        for (int k = 0; k < n && ok; k++) ok = f[k].neps <= USB_MAX_EPS;
    }
    check(ok, "tanimlayici: 2000 rastgele veri");

    static const uint8_t NONE[8], A[8] = { 0, 0, 4 }, AB[8] = { 2, 0, 5, 4 }, UP[8] = { 0, 0, 0x52 }, ALTGR[8] = { 0x40, 0, 0x14 };
    static const uint8_t W1[] = { 0x1E }, W2[] = { 0x2A, 0x30 }, W3[] = { 0xB0, 0x9E, 0xAA }, W4[] = { 0xE0, 0x48 }, W5[] = { 0xE0, 0x38, 0x10 };
    check(kbd_gives(NONE, A, W1, 1) && kbd_gives(A, AB, W2, 2) && kbd_gives(AB, NONE, W3, 3) && kbd_gives(A, A, W1, 0) &&
          kbd_gives(NONE, UP, W4, 2) && kbd_gives(NONE, ALTGR, W5, 3), "klavye raporu -> scancode");

    /* Sıradan fare (3 düğme, 8 bit X Y tekerlek) ve oyuncu faresi biçimi (kimlik 2, 16 düğme, 12 bit X Y) */
    static const uint8_t PLAIN[] = { 5, 1, 9, 2, 0xA1, 1, 9, 1, 0xA1, 0, 5, 9, 0x19, 1, 0x29, 3, 0x15, 0, 0x25, 1, 0x95, 3, 0x75, 1, 0x81, 2, 0x95, 1, 0x75, 5, 0x81, 1,
                                     5, 1, 9, 0x30, 9, 0x31, 9, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 8, 0x95, 3, 0x81, 6, 0xC0, 0xC0 };
    static const uint8_t GAMER[] = { 5, 1, 9, 6, 0xA1, 1, 0x85, 1, 5, 7, 0x19, 0xE0, 0x29, 0xE7, 0x75, 1, 0x95, 8, 0x81, 2, 0xC0,
                                     5, 1, 9, 2, 0xA1, 1, 0x85, 2, 5, 9, 0x19, 1, 0x29, 16, 0x75, 1, 0x95, 16, 0x81, 2,
                                     5, 1, 9, 0x30, 9, 0x31, 0x16, 1, 0xF8, 0x26, 0xFF, 7, 0x75, 12, 0x95, 2, 0x81, 6, 9, 0x38, 0x75, 8, 0x95, 1, 0x81, 6, 0xC0 };
    static const uint8_t TABLET[] = { 5, 1, 9, 2, 0xA1, 1, 9, 0x30, 9, 0x31, 0x75, 16, 0x95, 2, 0x81, 2, 0xC0 };
    static const uint8_t R1[] = { 5, 0xFE, 3, 0xFF }, R2[] = { 2, 1, 0, 0xFF, 0x2F, 0x00, 1 };
    usb_mouse_fmt_t m;
    check(usb_mouse_parse(PLAIN, sizeof(PLAIN), &m) == 0 && !m.id && usb_field(R1, 4, m.buttons, 0) == 5 && usb_field(R1, 4, m.x, 1) == -2 &&
          usb_field(R1, 4, m.y, 1) == 3 && usb_field(R1, 4, m.wheel, 1) == -1 && usb_field(R1, 3, m.wheel, 1) == 0, "fare raporu: tekerlek ve kisa rapor");
    check(usb_mouse_parse(GAMER, sizeof(GAMER), &m) == 0 && m.id == 2 && usb_field(R2, 7, m.buttons, 0) == 1 && usb_field(R2, 7, m.x, 1) == -1 &&
          usb_field(R2, 7, m.y, 1) == 2 && usb_field(R2, 7, m.wheel, 1) == 1, "fare raporu: kimlikli, 12 bitlik eksenler");
    ok = usb_mouse_parse(TABLET, sizeof(TABLET), &m) < 0 && usb_mouse_parse(PLAIN, 20, &m) < 0 && usb_mouse_parse(PLAIN, 0, &m) < 0;
    for (int i = 0; i < 2000 && ok; i++) {
        for (uint32_t k = 0; k < sizeof(junk); k++) { seed = seed * 1103515245u + 12345u; junk[k] = k < sizeof(GAMER) && (seed >> 28) ? GAMER[k] : (uint8_t)(seed >> 16); }
        if (usb_mouse_parse(junk, sizeof(junk), &m) == 0) ok = m.x.size && m.x.size <= 16 && m.y.size <= 16;
    }
    check(ok, "fare raporu: tablet, kesik ve 2000 bozuk tanim");
}

/* Dosya yazılırken diski doğrudan okur: iki görevin komutları birbirine karışmamalı */
static struct { volatile int run; volatile uint32_t reads, bad; uint8_t want[512], got[512]; } g_raw;
static void thread_raw_read(void) {
    while (g_raw.run) {
        g_raw.bad += blk_read(disk_system(), 2048, 1, g_raw.got) != 0 || !bytes_eq(g_raw.want, g_raw.got, 512);
        g_raw.reads++;
    }
}

static void test_disk_shared(void) {
    static const char PATH[] = "/disk/fat0/ortak.tmp";
    uint8_t *data = kmalloc(8192), *back = kmalloc(8192);
    if (check(data && back && blk_read(disk_system(), 2048, 1, g_raw.want) == 0, "tampon")) {
        g_raw.run = 1;
        g_raw.reads = g_raw.bad = 0;
        int32_t st;
        int pid = spawn_thread(thread_raw_read, "t-raw", NULL);
        uint32_t rounds = 0, wrong = 0, t0 = timer_get_uptime_ms();
        for (; timer_get_uptime_ms() - t0 < 3000 && !wrong; rounds++) {
            for (uint32_t i = 0; i < 8192; i++) data[i] = (uint8_t)(pattern(i) + rounds);
            wrong += write_file(PATH, data, 8192) != 0;
            int fd = vfs_open(PATH, 0);
            wrong += fd < 0 || vfs_read(fd, back, 8192) != 8192 || !bytes_eq(data, back, 8192);
            if (fd >= 0) vfs_close(fd);
        }
        g_raw.run = 0;
        bool ended = pid > 0 && wait_child(pid, &st, 60000);
        if (!check(ended && !wrong && !g_raw.bad && rounds && g_raw.reads > rounds, "iki gorev ayni anda: dosya ve dogrudan okuma karismaz"))
            serial_printf("       %u tur, %u yanlis; %u okuma, %u yanlis\n", rounds, wrong, g_raw.reads, g_raw.bad);
        vfs_unlink(PATH);
    }
    if (data) kfree(data);
    if (back) kfree(back);
}

/* Portu olmayan adres "var" sayılırsa konsol görevi hiç uyumaz */
static void test_serial(void) {
    check(!serial_probe(0x2E8), "bos adreste seri port bulunmaz");
    if (serial_probe(SERIAL_COM1_BASE)) note("COM1 var");
    else check(!serial_has_char(), "seri port yokken girdi de yok");
}

/* USB belleğin ham hızı: gerçek kartta yavaşlığın veride mi komutta mı olduğunu gösterir. Sınır koymaz */
static void test_usb_speed(void) {
    static const uint32_t SIZE[] = { 1, 8, 32, 128 };
    blk_dev_t *disk = disk_system();
    if (!usb_msc_device(disk)) { note("sistem diski USB bellek degil, atlandi"); return; }
    uint8_t *buf = kmalloc(128 * 512);
    if (!check(buf != NULL, "tampon")) return;
    bool ok = true;
    for (int s = 0; s < 4; s++) {
        uint64_t t0 = timer_get_ns(), ack = g_usb_ack_ns, worst = 0;
        uint32_t yields = g_usb_yields;
        for (uint32_t i = 0; i < 20 && ok; i++) {
            uint64_t t = timer_get_ns();
            ok = blk_read(disk, 2048 + i * SIZE[s], SIZE[s], buf) == 0;
            t = timer_get_ns() - t;
            if (t > worst) worst = t;
        }
        serial_printf("       %u KB okuma: ortalama %u us, en uzun %u us; onay beklemesi %u us, islemciyi birakma %u\n", (SIZE[s] + 1) / 2,
                      (uint32_t)((uint32_t)((timer_get_ns() - t0) >> 10) / 20u * 1024u / 1000u), (uint32_t)(worst >> 10) * 1024u / 1000u,
                      (uint32_t)((g_usb_ack_ns - ack) >> 10) / 20u * 1024u / 1000u, (g_usb_yields - yields) / 20u);
    }
    check(ok, "80 ham okuma");
    kfree(buf);
}

/* Bilerek bozar: denetleyicinin onayı kaybolur, sonra belleğin portu sıfırlanır. Sistem diski USB değilse atlanır */
static void test_usb_recovery(void) {
    blk_dev_t *disk = disk_system();
    usb_device_t *dev = usb_msc_device(disk);
    if (!dev) { note("sistem diski USB bellek degil, atlandi"); return; }
    uint8_t *one = kmalloc(512), *two = kmalloc(512);
    if (check(one && two, "tampon")) {
        note("sonraki 'list restarted' ve 'port reset' uyarilari bilerek uretiliyor");
        check(blk_read(disk, 2048, 1, one) == 0, "okuma");
        if (usb_lose_ack(dev) == 0) check(blk_read(disk, 2048, 1, two) == 0 && bytes_eq(one, two, 512), "denetleyicinin onayi kaybolunca okuma surer");
        bool ok = true;
        for (int i = 0; i < 3 && ok; i++) ok = usb_msc_test_reset(disk) == 0 && blk_read(disk, 2048, 1, two) == 0 && bytes_eq(one, two, 512);
        check(ok, "port sifirlaninca bellek ayni yerden surer (3 kez)");
        task_sleep_ms(2500);                             /* usbd bütün portlara bir kez bakar: sıfırlamayı çıkarılma sanmamalı */
        check(!disk->gone && usb_msc_device(disk) == dev, "sifirlama cikarilma sayilmadi");
        check(write_file("/disk/fat0/usbtest.tmp", one, 512) == 0 && vfs_unlink("/disk/fat0/usbtest.tmp") == 0, "sifirlamadan sonra yazma");
    }
    if (one) kfree(one);
    if (two) kfree(two);
}

static void test_fat32(void) {
    const uint32_t N = 5000;               /* birden çok cluster'a yayılır */
    vfs_unlink(T_FILE);                    /* yarım kalmış önceki çalıştırma */
    vfs_rmdir(T_DIR);

    check(vfs_mkdir(T_DIR) == 0, "dizin olustur");
    check(vfs_mkdir(T_DIR) == -ZX_EEXIST, "ayni dizin -> EEXIST");

    uint8_t *buf = kmalloc(N), *rd = kmalloc(N);
    if (check(buf && rd, "tampon")) {
        for (uint32_t i = 0; i < N; i++) buf[i] = pattern(i);
        check(write_file(T_FILE, buf, N) == 0, "5000 bayt yaz");
        vfs_node_t *node = vfs_lookup(T_FILE);
        check(node && node->length == N, "dosya boyutu dogru");

        int fd = vfs_open(T_FILE, 0);
        uint32_t got = 0;
        int32_t r;
        while (fd >= 0 && got < N && (r = vfs_read(fd, rd + got, 700)) > 0) got += (uint32_t)r;
        check(got == N && bytes_eq(buf, rd, N), "parca parca okunan veri ayni");
        check(fd >= 0 && vfs_read(fd, rd, 10) == 0, "dosya sonunda 0");
        check(vfs_lseek(fd, 4090, ZX_SEEK_SET) == 4090 && vfs_read(fd, rd, 20) == 20 &&
              bytes_eq(rd, buf + 4090, 20), "lseek + cluster sinirini asan okuma");

        /* Cluster konum önbelleği: ileri/geri atlayarak okuma */
        bool ok = true;
        for (uint32_t i = 0; i < 60 && ok; i++) {
            uint32_t off = i * 1777u % (N - 600);
            ok = vfs_lseek(fd, (int32_t)off, ZX_SEEK_SET) == (int32_t)off &&
                 vfs_read(fd, rd, 600) == 600 && bytes_eq(rd, buf + off, 600);
        }
        check(ok, "ileri/geri atlayarak 60 okuma dogru");

        /* Sonu okunmuş dosya kısaltılıp yeniden yazılınca eski zincir kullanılmamalı */
        int tr = vfs_open(T_FILE, ZX_O_WRONLY | ZX_O_TRUNC);
        ok = tr >= 0;
        for (uint32_t done = 0; ok && done < N; done += 500) ok = vfs_write(tr, buf + N - 500 - done, 500) == 500;
        if (tr >= 0) vfs_close(tr);
        ok = ok && vfs_lseek(fd, 4500, ZX_SEEK_SET) == 4500 && vfs_read(fd, rd, 500) == 500 && bytes_eq(rd, buf, 500);
        check(ok, "O_TRUNC sonrasi eski konum onbellegi kullanilmaz");
        vfs_close(fd);
    }
    kfree(buf);
    kfree(rd);

    /* Yeniden adlandırma ve taşıma; açık fd yeni adla da çalışmalı */
    static const char *const D1 = T_DIR "/ALT", *const F1 = T_DIR "/yeni.txt", *const F2 = T_DIR "/ALT/tasi.txt";
    int fd = vfs_open(T_FILE, 0);
    uint8_t one = 0;
    vfs_node_t *n1;
    check(vfs_mkdir(D1) == 0 && vfs_rename(T_FILE, F1) == 0 && !vfs_lookup(T_FILE) &&
          (n1 = vfs_lookup(F1)) != NULL && n1->length == N, "ayni dizinde yeniden adlandirma");
    check(vfs_rename(F1, F2) == 0 && !vfs_lookup(F1) && (n1 = vfs_lookup(F2)) != NULL && n1->length == N,
          "baska dizine tasima");
    check(fd >= 0 && vfs_lseek(fd, 4096, ZX_SEEK_SET) == 4096 && vfs_read(fd, &one, 1) == 1,
          "acik fd tasimadan sonra okuyor");
    if (fd >= 0) vfs_close(fd);
    check(vfs_rename(D1, T_DIR "/ALT/IC") == -ZX_EINVAL, "dizin kendi altina tasinamaz");
    check(vfs_rename(F1, T_FILE) == -ZX_ENOENT && vfs_rename(F2, D1) == -ZX_EEXIST &&
          vfs_rename(F2, T_DIR "/a?b.txt") == -ZX_EINVAL && vfs_rename(F2, "/live/x") < 0,
          "gecersiz yeniden adlandirmalar reddedilir");
    check(vfs_rename(F2, T_FILE) == 0 && vfs_rmdir(D1) == 0, "dosya geri tasindi, alt dizin bosaldi");

    check(vfs_rmdir(T_DIR) == -ZX_ENOTEMPTY, "dolu dizin silinmez");
    check(vfs_unlink(T_FILE) == 0 && !vfs_lookup(T_FILE), "dosya silindi");

    check(vfs_rmdir(T_DIR) == 0, "bos dizin silindi");
}

static void test_vfs(void) {
    char out[ZX_PATH_MAX];
    check(vfs_path_normalize("/a/b", "../c/./d", out, sizeof(out)) == 0 && bytes_eq(out, "/a/c/d", 7), "yol: ../c/./d");
    check(vfs_path_normalize("/", "../../..", out, sizeof(out)) == 0 && bytes_eq(out, "/", 2), "yol: kokun ustune cikilmaz");
    check(vfs_lookup("/livex/tasks") == NULL, "/livex, /live sanilmaz");
    check(vfs_lookup("/disk/fat0/bin/login.elf") && !vfs_lookup("/disk/fat0/bin/login.elf/x") && vfs_lookup_error() == -ZX_ENOTDIR, "yol: dosyanin altinda ad aranmaz");
    check(vfs_read(9999, out, 1) < 0 && vfs_close(-5) < 0, "gecersiz fd reddedilir");

    static const char *const files[] = {
        "/live/tasks", "/live/meminfo", "/live/version", "/live/cpus", "/live/dmesg", "/live/netstats"
    };
    bool ok = true;
    for (uint32_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        int fd = vfs_open(files[i], 0);
        if (fd < 0 || vfs_read(fd, out, 64) <= 0) ok = false;
        if (fd >= 0) vfs_close(fd);
    }
    check(ok, "/live dosyalari okunuyor");

    int z = vfs_open("/wire/zero", 0), nul = vfs_open("/wire/null", 0);
    out[0] = out[15] = 'x';
    check(z >= 0 && vfs_read(z, out, 16) == 16 && out[0] == 0 && out[15] == 0, "/wire/zero");
    check(nul >= 0 && vfs_read(nul, out, 16) == 0 && vfs_write(nul, "abc", 3) == 3, "/wire/null");
    vfs_close(z);
    vfs_close(nul);

    /* fd tablosu dolunca düzgün hata, boşalınca yeniden kullanılabilir */
    static int32_t fds[VFS_MAX_FDS];
    int n = 0;
    uint32_t fl = irq_save();              /* tablo doluyken baska gorev open() yapmasin */
    while (n < VFS_MAX_FDS && (fds[n] = vfs_open("/wire/null", 0)) >= 0) n++;
    bool full = vfs_open("/wire/null", 0) < 0;
    while (n > 0) vfs_close(fds[--n]);
    irq_restore(fl);
    int fd = vfs_open("/wire/null", 0);
    check(full && fd >= 0, "fd tablosu dolup bosaliyor");
    vfs_close(fd);
}

static void thread_pipe_writer(void) {
    int32_t fd = (int32_t)(uintptr_t)task_get_current()->karg;
    uint8_t chunk[333];
    uint32_t pos = 0;
    while (pos < 20000) {
        uint32_t n = 20000 - pos < sizeof(chunk) ? 20000 - pos : sizeof(chunk);
        for (uint32_t i = 0; i < n; i++) chunk[i] = pattern(pos + i);
        if (vfs_write(fd, chunk, n) != (int32_t)n) task_exit(1);
        pos += n;
    }
    vfs_close(fd);
}

static void thread_pipe_stream(void) {
    static uint8_t block[4096];
    int32_t w = (int32_t)(uintptr_t)task_get_current()->karg;
    for (int i = 0; i < 64; i++) vfs_write(w, block, sizeof(block));
    vfs_close(w);
    task_exit(0);
}

static void test_pipe(void) {
    int32_t r, w;
    if (!check(pipe_create(&r, &w) == 0, "pipe olustur")) return;

    /* Tampon 4 KB: 20000 bayt yazan thread okuyucuyu beklemek zorunda */
    int pid = spawn_thread(thread_pipe_writer, "t-pipe", (void *)(uintptr_t)w);
    if (pid < 0) vfs_close(w);
    uint8_t buf[512];
    uint32_t pos = 0;
    bool ok = true;
    int32_t n;
    while ((n = vfs_read(r, buf, sizeof(buf))) > 0) {
        for (int32_t i = 0; i < n; i++) if (buf[i] != pattern(pos + (uint32_t)i)) ok = false;
        pos += (uint32_t)n;
    }
    check(ok && pos == 20000, "20000 bayt sirali ve eksiksiz gecti");
    check(n == 0, "yazar kapaninca EOF");
    int32_t st = -1;
    check(pid > 0 && wait_child(pid, &st, 3000) && st == 0, "yazar thread bitti");
    vfs_close(r);

    /* Yazan ve okuyan birbirini hemen uyandırır; yoklamayla 256 KB bir saniyeden uzun sürerdi */
    if (check(pipe_create(&r, &w) == 0, "ikinci pipe")) {
        pid = spawn_thread(thread_pipe_stream, "t-stream", (void *)(uintptr_t)w);
        if (pid < 0) vfs_close(w);
        uint32_t t0 = timer_get_uptime_ms();
        for (pos = 0; (n = vfs_read(r, buf, sizeof(buf))) > 0; ) pos += (uint32_t)n;
        uint32_t dt = timer_get_uptime_ms() - t0;
        if (!check(pos == 256 * 1024 && dt < 600, "256 KB 600 ms'den kisa surede gecti"))
            serial_printf("       %u bayt, %u ms\n", pos, dt);
        if (pid > 0) wait_child(pid, &st, 3000);
        vfs_close(r);
    }

    if (pipe_create(&r, &w) == 0) {
        vfs_close(r);
        check(vfs_write(w, "x", 1) < 0, "okuyucusuz pipe'a yazma hata verir");
        vfs_close(w);
    }
}

/* ── Program yükleme ────────────────────────────────────────────────────── */

#define T_ELF "/disk/fat0/ktest.elf"

static int try_elf(const void *data, uint32_t len) {
    const char *argv[] = { "ktest", NULL };
    vfs_unlink(T_ELF);
    if (write_file(T_ELF, data, len) < 0) return 1;
    return elf_spawn(T_ELF, argv, NULL, 0);
}

static void test_elf(void) {
    note("sonraki ELF uyarilari bilerek uretiliyor");
    struct { elf_ehdr_t eh; elf_phdr_t ph; uint8_t code[16]; } __attribute__((packed)) img;

    #define RESET_IMG() do {                                                   \
        kmemset(&img, 0, sizeof(img));                                         \
        *(uint32_t *)img.eh.e_ident = ELF_MAGIC;                               \
        img.eh.e_ident[EI_CLASS] = ELF_CLASS;                                  \
        img.eh.e_ident[EI_DATA]  = ELFDATA2LSB;                                \
        img.eh.e_type = ET_EXEC; img.eh.e_machine = ARCH_ELF_MACHINE;          \
        img.eh.e_phoff = sizeof(img.eh); img.eh.e_phnum = 1;                   \
        img.eh.e_phentsize = sizeof(img.ph);                                   \
        img.eh.e_entry = VMM_USER_BASE + 0x100u;                               \
        img.ph.p_type = PT_LOAD; img.ph.p_flags = PF_R | PF_X;                 \
        img.ph.p_vaddr = VMM_USER_BASE + 0x100u;      \
        img.ph.p_offset = sizeof(img.eh) + sizeof(img.ph);                     \
        img.ph.p_filesz = img.ph.p_memsz = sizeof(img.code);                   \
    } while (0)

    static const char text[] = "Bu bir ELF dosyasi degil, yalnizca duz metin. Baslik uzunlugunu (52 bayt) asiyor.";
    check(try_elf(text, sizeof(text)) == -ZX_ENOEXEC, "duz metin -> ENOEXEC");
    RESET_IMG();
    check(try_elf(&img, 20) == -ZX_ENOEXEC, "kirpik baslik -> ENOEXEC");
    img.eh.e_phoff = 0xFFFFFF00u;
    check(try_elf(&img, sizeof(img)) == -ZX_ENOEXEC, "program basligi dosya disinda");
    RESET_IMG();
    img.ph.p_vaddr = 0x00100000u;
    check(try_elf(&img, sizeof(img)) == -ZX_ENOEXEC, "kernel adresine yuklenmek isteyen segment");
    RESET_IMG();
    img.eh.e_entry = img.ph.p_vaddr = 0x08048100u;
    check(try_elf(&img, sizeof(img)) == -ZX_ENOEXEC, "eski adrese (0x08048000) baglanmis program reddedilir");
    RESET_IMG();
    img.ph.p_filesz = img.ph.p_memsz = 0x7FFFFFF0u;
    check(try_elf(&img, sizeof(img)) == -ZX_ENOEXEC, "dev segment boyutu");
    RESET_IMG();
    img.ph.p_offset = 0xFFFFFFF0u;
    check(try_elf(&img, sizeof(img)) == -ZX_ENOEXEC, "segment verisi dosya disinda");

    /* Geçerli, ama sayfa sınırında başlamayan segment: exit(7) çağırır */
    RESET_IMG();
    static const uint8_t exit7[] = { 0xB8, ZX_SYS_EXIT, 0, 0, 0,    /* mov eax, SYS_EXIT */
                                     0xBB, 7, 0, 0, 0,              /* mov ebx, 7        */
                                     0xCD, 0x80, 0xEB, 0xFE };      /* int 0x80; jmp $   */
    kmemcpy(img.code, exit7, sizeof(exit7));
    int32_t st = 0;
    int pid = try_elf(&img, sizeof(img));
    check(pid > 0 && wait_child(pid, &st, 3000) && st == 7, "sayfa hizasiz segment calisiyor");

    /* Kernel'e erişmeye çalışan program: yalnızca kendisi ölmeli */
    note("sonraki 'process fault' raporu bilerek uretiliyor");
    static const uint8_t peek[] = { 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x40,   /* mov eax, [0x40000000] */
                                    0xEB, 0xFE };
    RESET_IMG();
    kmemcpy(img.code, peek, sizeof(peek));
    st = 0;
    pid = try_elf(&img, sizeof(img));
    check(pid > 0 && wait_child(pid, &st, 3000) && st == -1, "kernel heap'ini okuyan program sonlandirildi");
#ifdef __x86_64__
    /* Aynı program, çalıştırma izni yazılmamış: ilk komutunda durdurulur (NX) */
    RESET_IMG();
    img.ph.p_flags = PF_R | PF_W;
    kmemcpy(img.code, exit7, sizeof(exit7));
    st = 0;
    pid = try_elf(&img, sizeof(img));
    check(pid > 0 && wait_child(pid, &st, 3000) && st == -1, "calistirma izni olmayan sayfadaki kod durduruldu (NX)");

    /* Linux programı (ET_DYN): adresleri 0'dan başlar, kernel kaydırır. Kaydırma taşırılamaz */
    static const uint8_t lexit[] = { 0xB8, 231, 0, 0, 0, 0xBF, 9, 0, 0, 0, 0x0F, 0x05, 0xEB, 0xFE };   /* exit_group(9) */
    #define RESET_DYN() do { RESET_IMG(); img.eh.e_type = ET_DYN; img.eh.e_entry = img.ph.p_vaddr = 0x100; kmemcpy(img.code, lexit, sizeof(lexit)); } while (0)
    RESET_DYN();
    st = 0;
    pid = try_elf(&img, sizeof(img));
    check(pid > 0 && wait_child(pid, &st, 3000) && st == 9, "linux programi kaydirilip calisiyor");
    static const uint64_t FAR[] = { 0ull - VMM_USER_BASE, 0ull - VMM_USER_BASE + 0x100000, 0xFFFF800000000000ull, 0x800000000000ull, USER_HEAP_LIMIT - VMM_USER_BASE };
    int refused = 1;
    for (uint32_t i = 0; i < sizeof(FAR) / sizeof(FAR[0]); i++) {
        RESET_DYN(); img.ph.p_vaddr = FAR[i];
        refused &= try_elf(&img, sizeof(img)) == -ZX_ENOEXEC;
        RESET_DYN(); img.eh.e_entry = FAR[i];
        refused &= try_elf(&img, sizeof(img)) == -ZX_ENOEXEC;
    }
    check(refused, "kernel'e kaydirilmak isteyen linux programi reddedilir");
    RESET_DYN();
    img.ph.p_type = PT_INTERP;
    check(try_elf(&img, sizeof(img)) == -ZX_ENOEXEC, "yukleyicisinin adi bozuk linux programi");
    kmemcpy(img.code, "/yok/ld.so\0\0\0\0\0", 16);
    check(try_elf(&img, sizeof(img)) == -ZX_ENOENT, "yukleyicisi olmayan linux programi -> ENOENT");
    #undef RESET_DYN
#endif
    #undef RESET_IMG

    /* Aşırı uzun / aşırı çok argüman */
    char *big = kmalloc(ZX_ARG_MAX + 16);
    if (big) {
        for (int i = 0; i < ZX_ARG_MAX + 15; i++) big[i] = 'A';
        big[ZX_ARG_MAX + 15] = '\0';
        const char *argv[] = { "ktest", big, NULL };
        check(elf_spawn(T_ELF, argv, NULL, 0) == -ZX_E2BIG, "asiri uzun arguman -> E2BIG");
        kfree(big);
    }
    static const char *many[ZX_ARGV_MAX + 3];
    for (int i = 0; i < ZX_ARGV_MAX + 2; i++) many[i] = "x";
    many[ZX_ARGV_MAX + 2] = NULL;
    check(elf_spawn(T_ELF, many, NULL, 0) == -ZX_E2BIG, "cok fazla arguman -> E2BIG");
    vfs_unlink(T_ELF);
}

/* ── Ağ ─────────────────────────────────────────────────────────────────── */

#define ECHO_PORT  7777
#define ECHO_CONNS 24       /* kabul kuyruğu (16) ve backlog'dan fazla */
#define BIG_LEN    300000u  /* alış tamponundan büyük: halka başa döner */
#define LOOPBACK   0x7F000001u

/* Bağlantı başına: karşı taraf kapatana kadar aldığını geri yollar */
static void thread_echo_server(void) {
    int srv = tcp_socket_open();
    if (srv < 0 || tcp_bind(srv, ECHO_PORT) < 0 || tcp_listen(srv, 4) < 0) task_exit(1);
    g_counter = 1;                                   /* hazır */
    uint8_t *buf = kmalloc(2048);
    if (!buf) task_exit(2);
    for (int i = 0; i < ECHO_CONNS + 1; i++) {
        int c = tcp_accept(srv);
        if (c < 0) task_exit(3);
        int n;
        while ((n = tcp_recv(c, buf, 2048, 0)) > 0) {
            if (tcp_send(c, buf, (uint32_t)n, 0) != n) break;
        }
        tcp_close(c);
    }
    kfree(buf);
    tcp_close(srv);
}

/* BIG_LEN baytı yollayan taraf; alma işini test thread'i yapar (yoksa iki yön
 * birden tıkanıp kilitlenirdi) */
static void thread_big_sender(void) {
    int s = (int)(uintptr_t)task_get_current()->karg;
    uint8_t chunk[1500];
    for (uint32_t pos = 0; pos < BIG_LEN; ) {
        uint32_t n = BIG_LEN - pos < sizeof(chunk) ? BIG_LEN - pos : sizeof(chunk);
        for (uint32_t i = 0; i < n; i++) chunk[i] = pattern(pos + i);
        if (tcp_send(s, chunk, n, 0) != (int)n) task_exit(1);
        pos += n;
    }
}

/* c'den s'ye gidiyormuş gibi bir segment: c'nin sırasından off bayt ileride */
static void inject(const tcp_socket_t *s, const tcp_socket_t *c, uint32_t off, uint32_t n) {
    static uint16_t raw[(sizeof(tcp_hdr_t) + 1000) / 2];
    tcp_hdr_t *h = (tcp_hdr_t *)raw;
    *h = (tcp_hdr_t){ .src_port = htons(c->local_port), .dest_port = htons(s->local_port), .seq_num = htonl(s->rcv_nxt + off),
                      .ack_num = htonl(s->snd_nxt), .data_offset_flags = htons(5 << 12 | TCP_ACK), .window_size = htons(8000) };
    for (uint32_t i = 0; i < n; i++) ((uint8_t *)(h + 1))[i] = pattern(off + i);
    uint32_t len = sizeof(*h) + n, ip = htonl(s->remote_ip), sum = (ip & 0xFFFF) + (ip >> 16) + htons(6) + htons((uint16_t)len);
    ip = htonl(s->local_ip);
    sum += (ip & 0xFFFF) + (ip >> 16);
    for (uint32_t i = 0; i < len / 2; i++) sum += raw[i];
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    h->checksum = (uint16_t)~sum;
    tcp_receive((const uint8_t *)raw, len, s->remote_ip, s->local_ip);
}

/* Karşı uca söylenen boylar ve sırası bozuk gelen veri */
static void tcp_receiver(int id) {
    const tcp_socket_t *s = &g_tcp_sockets[id];
    tcp_socket_t *c = NULL;
    for (int i = 0; i < 100 && !c; i++) {
        for (int k = 0; k < MAX_TCP_SOCKETS; k++) {
            tcp_socket_t *p = &g_tcp_sockets[k];
            if (p->active && p->state == TCP_STATE_ESTABLISHED && p->local_port == ECHO_PORT && p->remote_port == s->local_port) c = p;
        }
        if (!c) task_sleep_ms(10);
    }
    if (!check(c != NULL, "sunucunun soketi bulundu")) return;
    check(c->mss == 1460 && c->snd_wscale && c->snd_wnd >= 60000 && s->mss == 1460 && s->snd_wscale, "iki uca da 1460 baytlik paket ve genis pencere bildirildi");

    static const uint16_t order[] = { 2000, 3000, 2000, 1000, 0, 1000 };      /* ikisi yinelenen */
    static uint8_t got[4100];
    uint32_t fl = irq_save();
    for (uint32_t i = 0; i < 6; i++) inject(s, c, i == 5 ? (uint32_t)-3000 : order[i], 1000);
    c->snd_nxt += 4000;
    c->snd_una += 4000;
    irq_restore(fl);
    bool good = s->rx_len == 4000 && !s->rx_ooo && tcp_recv(id, got, sizeof(got), 0) == 4000;
    for (uint32_t i = 0; good && i < 4000; i++) good = got[i] == pattern(i);
    check(good, "ters sirayla ve iki kez gelen segmentler dogru birlesti");
}

static void test_tcp(void) {
    g_counter = 0;
    int srv = spawn_thread(thread_echo_server, "t-echo", NULL);
    for (int i = 0; i < 100 && !g_counter; i++) task_sleep_ms(10);
    if (!check(srv > 0 && g_counter == 1, "yanki sunucusu dinliyor")) return;

    int ok = 0;
    for (int i = 0; i < ECHO_CONNS; i++) {
        uint8_t msg[8] = { 'z', 'e', 'r', 'u', 'x', (uint8_t)i, 0, 1 }, back[8];
        int s = tcp_socket_open();
        if (s < 0) break;
        if (tcp_connect(s, LOOPBACK, ECHO_PORT) == 0 && tcp_send(s, msg, 8, 0) == 8) {
            int got = 0, n;
            while (got < 8 && (n = tcp_recv(s, back + got, 8 - (uint32_t)got, 0)) > 0) got += n;
            if (got == 8 && bytes_eq(msg, back, 8)) ok++;
        }
        tcp_close(s);
    }
    check(ok == ECHO_CONNS, "24 ardisik loopback baglantisi");
    check(tcp_rto(0) == 1000 && tcp_rto(1) == 200 && tcp_rto(10) == 200 && tcp_rto(300) == 600 && tcp_rto(9000) == 5000 && (tcp_rto(10) << TCP_RETRIES) > 50000,
          "yeniden yollama suresi: en az 200 ms, kisa ag kesintisi baglantiyi bitirmez");

    int s = tcp_socket_open();
    bool good = s >= 0 && tcp_connect(s, LOOPBACK, ECHO_PORT) == 0;
    uint32_t pos = 0, t0 = timer_get_uptime_ms();
    int32_t st = -1;
    if (good) {
        tcp_receiver(s);
        int tx = spawn_thread(thread_big_sender, "t-tcptx", (void *)(uintptr_t)s);
        uint8_t buf[700];
        int n;
        while (pos < BIG_LEN && (n = tcp_recv(s, buf, sizeof(buf), 0)) > 0) {
            for (int i = 0; i < n; i++) if (buf[i] != pattern(pos + (uint32_t)i)) good = false;
            pos += (uint32_t)n;
        }
        if (tx < 0 || !wait_child(tx, &st, 5000)) good = false;
    }
    check(good && pos == BIG_LEN && st == 0, "300000 bayt gidis-donus, veri ayni");
    check(timer_get_uptime_ms() - t0 < 8000, "buyuk aktarim takilmadan bitti");
    if (s >= 0) tcp_close(s);
    check(wait_child(srv, &st, 5000) && st == 0, "sunucu duzgun kapandi");

    s = tcp_socket_open();
    t0 = timer_get_uptime_ms();
    int r = tcp_connect(s, LOOPBACK, 7999);
    check(r < 0 && timer_get_uptime_ms() - t0 < 2000, "kapali port hemen reddediliyor (RST)");
    tcp_close(s);

    /* Kapanan bağlantılar soket tablosunu doldurmamalı */
    int used = 0;
    for (int i = 0; i < 100; i++) {
        used = 0;
        for (int k = 0; k < MAX_TCP_SOCKETS; k++) {
            if (g_tcp_sockets[k].active && (g_tcp_sockets[k].local_port == ECHO_PORT ||
                                            g_tcp_sockets[k].remote_port == ECHO_PORT)) used++;
        }
        if (!used) break;
        task_sleep_ms(100);
    }
    check(used == 0, "kapanan baglantilarin soketleri geri verildi");
}

static void test_firewall(void) {
    const uint32_t ip = 0xC0A80132u;                 /* 192.168.1.50 */
    static const uint8_t mac[6] = { 2, 0, 0, 0, 0, 7 }, other[6] = { 2, 0, 0, 0, 0, 8 };
    bool base = fw_check_packet(ip, other, 6, 4321, false, false);
    int id = fw_add_rule_full(FW_ACTION_DROP, FW_DIR_IN, ip, 0xFFFFFFFFu, NULL, 6, 4000, 5000, "ktest");
    if (!check(id >= 0, "kural eklendi")) return;
    check(!fw_check_packet(ip, other, 6, 4321, false, false), "kurala uyan paket dusuyor");
    check(fw_check_packet(ip, other, 6, 5001, false, false) == base, "aralik disindaki port etkilenmiyor");
    check(fw_check_packet(ip + 1, other, 6, 4321, false, false) == base, "baska adres etkilenmiyor");
    check(fw_check_packet(ip, NULL, 6, 4321, true, false), "giden trafik etkilenmiyor");
    check(fw_del_rule(id) && fw_check_packet(ip, other, 6, 4321, false, false) == base, "kural silinince paket geciyor");

    id = fw_add_rule_full(FW_ACTION_DROP, FW_DIR_IN, 0, 0, mac, 0, 0, 0, "ktest-mac");
    check(id >= 0 && !fw_check_packet(ip, mac, 17, 53, false, false) &&
          fw_check_packet(ip, other, 17, 53, false, false) == base, "MAC filtresi yalnizca o aygiti engelliyor");
    if (id >= 0) fw_del_rule(id);

    fw_action_t policy = fw_get_default_policy();
    fw_set_default_policy(FW_ACTION_DROP);
    bool fresh = fw_check_packet(ip, other, 6, 4321, false, false), known = fw_check_packet(ip, other, 6, 4321, false, true);
    id = fw_add_rule_full(FW_ACTION_DROP, FW_DIR_IN, ip, 0xFFFFFFFFu, NULL, 6, 0, 0, "ktest");
    bool ruled = fw_check_packet(ip, other, 6, 4321, false, true);
    if (id >= 0) fw_del_rule(id);
    fw_set_default_policy(policy);
    check(!fresh && known && !ruled, "varsayilan engelle: yeni baglanti duser, bilinen gecer, kural ikisini de keser");

    /* Komut satırı: firewall.elf bütün işlemlerini bununla yapar */
    char out[512];
    int rules = 0, after = 0;
    for (int i = 0; i < fw_get_max_rules(); i++) rules += fw_get_rule(i) != NULL;
    shell_execute_command_to_buffer("firewall add 10.9.8.7/24 log in udp port=100-200 mac=02:00:00:00:00:07 name=ktest-cmd", out, sizeof(out));
    const fw_rule_t *r = NULL;
    int rid = -1;
    for (int i = 0; i < fw_get_max_rules(); i++)
        if (fw_get_rule(i) && kstrcmp(fw_get_rule(i)->name, "ktest-cmd") == 0) { r = fw_get_rule(i); rid = i; }
    check(r && r->src_ip == 0x0A090800u && r->src_mask == 0xFFFFFF00u && r->action == FW_ACTION_LOG &&
          r->direction == FW_DIR_IN && r->protocol == 17 && r->port_min == 100 && r->port_max == 200 &&
          r->mac_filter_active && r->src_mac[5] == 7, "'firewall add' butun secenekleri okuyor");
    if (rid >= 0) fw_del_rule(rid);
    static const char *const bad[] = {
        "firewall add 1.2.3", "firewall add 1.2.3.256", "firewall add 1.2.3.4/33", "firewall add any port=0",
        "firewall add any port=9-1", "firewall add any port=70000", "firewall add any mac=02:00", "firewall add any dorp",
    };
    for (uint32_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) shell_execute_command_to_buffer(bad[i], out, sizeof(out));
    for (int i = 0; i < fw_get_max_rules(); i++) after += fw_get_rule(i) != NULL;
    check(after == rules, "hatali 'firewall add' kural eklemiyor");
}

/* Kurallar diske yazılıp aynen geri okunuyor mu; bozuk ya da yarım dosya ne yapıyor */
static void test_firewall_cfg(void) {
    static char before[4096], after[4096];
    static const char broken[] = "# aciklama\n\nadd 1.2.3.4/99 drop\nflush\nadd 10.8.0.1 drop in tcp port=5 name=ktest-c\r\nsacma satir";
    char text[sizeof(broken)];
    char out[256] = "";
    shell_execute_command_to_buffer("firewall add 10.9.0.0/16 log both udp port=100-200 mac=02:0a:00:00:00:ff name=ktest-a", out, sizeof(out));
    shell_execute_command_to_buffer("firewall add any drop out icmp name=ktest-b", out, sizeof(out));
    fw_config_format(before, sizeof(before));
    fw_config_wait();
    check(fw_config_saved(), "degisiklik diske yazildi");
    fw_config_load();                                /* bellektekileri silip dosyadan kurar */
    fw_config_format(after, sizeof(after));
    check(kstrcmp(before, after) == 0 && kstrlen(before) > 100, "kurallar dosyadan aynen geri geliyor");

    /* Yer değiştirme sırasında elektrik kesildi: yalnızca firewall.new var */
    bool moved = vfs_rename("/disk/fat0/cfg/firewall.cfg", "/disk/fat0/cfg/firewall.new") == 0;
    fw_config_load();
    fw_config_format(after, sizeof(after));
    check(moved && kstrcmp(before, after) == 0 && vfs_lookup("/disk/fat0/cfg/firewall.cfg"), "yarim kalan kayit tamamlaniyor");

    note("'firewall.cfg: line N skipped' uyarilari bilerek uretiliyor");
    kmemcpy(text, broken, sizeof(broken));
    int bad = fw_config_apply(text), found = 0;
    for (int i = 0; i < fw_get_max_rules(); i++) {
        const fw_rule_t *r = fw_get_rule(i);
        if (!r || kstrncmp(r->name, "ktest-", 6) != 0) continue;
        found++;
        fw_del_rule(i);
    }
    check(bad == 3 && found == 3, "bozuk satirlar atlaniyor, saglam kurallar kaliyor");
}

/* Tablodan çok aygıt: eskiden 16'dan sonrası hiç öğrenilmiyordu */
static void thread_sender(void) {
    static uint8_t data[1400];
    for (int i = 0; i < 5000; i++) eth_send((const uint8_t *)"\xFF\xFF\xFF\xFF\xFF\xFF", 0x88B5, data, sizeof(data));       /* deneme türü: kimse yanıtlamaz */
    task_exit(0);
}

/* Birlikte gönderen görevler kartın yuva sırasını kaydırmamalı: kayarsa son paketler kartta kalır */
static void test_nic(void) {
    if (!rtl8139_link_up()) { note("RTL8139 yok, atlandi"); return; }
    int pid[4], done = 0;
    int32_t st;
    for (int i = 0; i < 4; i++) pid[i] = spawn_thread(thread_sender, "t-send", NULL);
    for (int i = 0; i < 4; i++) done += pid[i] > 0 && wait_child(pid[i], &st, 30000);
    task_sleep_ms(100);
    check(done == 4 && rtl8139_tx_idle(), "4 gorev birlikte 20000 paket yolladi, kartta bekleyen kalmadi");
}

static void test_arp(void) {
    arp_hdr_t a;
    kmemset(&a, 0, sizeof(a));
    a.hw_type = htons(1); a.proto_type = htons(0x0800); a.hw_len = 6; a.proto_len = 4;
    a.opcode = htons(2);
    a.target_ip = htonl(g_local_ip);
    uint8_t ip[4] = { 203, 0, 113, 0 }, mac[6];
    int ok = 0;
    for (int i = 1; i <= 60; i++) {
        a.sender_ip = htonl(0xCB007100u + (uint32_t)i);
        a.sender_mac[5] = ip[3] = (uint8_t)i;
        arp_receive(&a, sizeof(a));
        ok += arp_resolve(ip, mac) && mac[5] == i;
    }
    check(ok == 60, "ARP tablosu dolunca da yeni aygit ogreniliyor");
    a.sender_ip = htonl(0xCB007101u + 100);
    a.target_ip = htonl(g_local_ip + 1);
    arp_receive(&a, sizeof(a));
    ip[3] = 101;
    check(!arp_resolve(ip, mac), "baskasina giden ARP yaniti tabloyu doldurmuyor");
}

static void test_ping(void) {
    note("asagidaki ping satirlari bilerek uretiliyor");
    const uint8_t lo[4] = { 127, 0, 0, 1 };
    uint8_t self[4];
    net_get_ip(self);
    uint32_t sent = 0, got = 0;
    check(net_ping(lo, 2, &sent, &got, NULL, NULL) && sent == 2 && got == 2, "127.0.0.1 yanit veriyor");
    check(net_ping(self, 1, &sent, &got, NULL, NULL) && sent == 1 && got == 1, "kendi adresimiz yanit veriyor");

    char *argv[] = { "ping", "127.0.0.1", NULL }, *one[] = { "ping", "127.0.0.1", "2", NULL };
    static char out[512];
    out[0] = '\0';
    cmd_ping(3, one, out, sizeof(out));
    check(has_text(out, "from 127.0.0.1: icmp_seq=1 ") && has_text(out, "icmp_seq=2 ") && has_text(out, "2 received"),
          "yanit satirlari komutun ciktisinda (terminal ve telnet gorur)");
    out[0] = '\0';
    cmd_lspci(1, one, out, sizeof(out));
    char *net[] = { "ss", NULL };
    out[0] = '\0';
    cmd_ss(1, net, out, sizeof(out));
    check(has_text(out, "Program/pid"), "ss: baslik");
    out[0] = '\0';
    cmd_who(1, net, out, sizeof(out));
    check(has_text(out, "Service"), "who: baslik");
    out[0] = '\0';
    cmd_lspci(1, one, out, sizeof(out));
    check(has_text(out, "00:00.0  8086:"), "lspci listesi de komutun ciktisinda");
    char *boot[] = { "dmesg", "boot", NULL };
    char *log = kmalloc(16384);
    if (check(log, "bellek")) {
        log[0] = '\0';
        cmd_dmesg(2, boot, log, 16384);
        check(has_text(log, " devices found") && has_text(log, "disk     "), "dmesg boot: acilisin satirlari duruyor");
        for (int i = 0; i < 40; i++) kdbg("test", "dmesg satiri %d", i);
        kdbg("test", "dmesg son satir");
        log[0] = '\0';
        cmd_dmesg(1, boot, log, 16384);
        int len = 0;
        while (log[len]) len++;
        check(len > 2000 && has_text(log, "dmesg satiri 0") && has_text(log, "dmesg son satir"), "dmesg: cikti 1 KB'ta kesilmiyor, son satirlar geliyor");
        log[0] = '\0';
        cmd_dmesg(1, boot, log, 300);
        for (len = 0; log[len]; len++) { }
        check(len < 300 && log[0] == '[' && has_text(log, "dmesg son satir"), "dmesg: kucuk tamponda da en son satirlar");
        kfree(log);
    }
    /* Yeniden başlatmadan sağ çıkan halka: diske inmemiş son satırlar */
    klog_ring_t *ring = kmalloc(sizeof(klog_ring_t));
    if (check(ring, "bellek")) {
        static const char TAIL[] = "son satir\x01\n";
        ring->magic = KLOG_MAGIC;
        ring->total = KLOG_RING + 5;                     /* halkanın sonunu aşan metin */
        ring->saved = ring->total - 11;
        ring->check = ~(ring->magic ^ ring->total * 3u ^ ring->saved * 5u);
        for (uint32_t i = 0; i < 11; i++) ring->buf[(ring->saved + i) % KLOG_RING] = TAIL[i];
        char got[12] = { 0 };
        check(klog_recover(ring, got, 11) == 11 && !kstrcmp(got, "son satir?\n"), "log: diske inmemis satirlar RAM'den kurtarilir");
        check(klog_recover(ring, got, 3) == 3 && got[2] == '\n', "log: yer azsa en son satirlar");
        ring->total++;
        check(klog_recover(ring, got, 11) == 0, "log: bozulmus RAM log sanilmaz");
        kfree(ring);
    }
    uint32_t t0 = timer_get_uptime_ms();
    check(cmd_ping(2, argv, NULL, 0) == 0 && timer_get_uptime_ms() - t0 < 10000,
          "konsolda sayi verilmeden de kendiliginden biter");
}

static void test_shell(void) {
    char out[64] = "";
    cmd_printf(out, sizeof(out), "%-6s|%6s|%03d|%s", "abc", "abc", 7, "son");
    check(bytes_eq(out, "abc   |   abc|007|son", 22), "cmd_printf: genislik ve hizalama");

    static char seen[24][VFS_MAX_NAME_LEN];
    uint32_t n = 0;
    bool unique = true;
    int fd = vfs_open("/", 0);
    struct dirent *d;
    while (fd >= 0 && n < 24 && (d = vfs_readdir(fd, n)) != NULL) {
        uint32_t len = str_len(d->name) + 1;
        kmemcpy(seen[n], d->name, len);
        for (uint32_t i = 0; i < n; i++) if (bytes_eq(seen[i], seen[n], len)) unique = false;
        n++;
    }
    if (fd >= 0) vfs_close(fd);
    check(n >= 8 && unique, "kok dizinde her ad bir kez listelenir");
}

static void test_dns(void) {
    /* Başlık + soru (a.bc) + sıkıştırılmış isimli A kaydı = 1.2.3.4 */
    static const uint8_t good[] = {
        0x12, 0x34, 0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0,
        1, 'a', 2, 'b', 'c', 0, 0, 1, 0, 1,
        0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 1, 2, 3, 4
    };
    uint8_t ip[4] = { 0 }, buf[sizeof(good)];
    check(dns_parse_response(good, sizeof(good), 0x1234, ip) == 1 && ip[0] == 1 && ip[3] == 4, "gecerli yanit");
    check(!dns_parse_response(good, sizeof(good), 0x1235, ip), "yanlis islem numarasi reddedilir");

    bool any = false;
    for (uint32_t n = 0; n < sizeof(good); n++) if (dns_parse_response(good, n, 0x1234, ip)) any = true;
    check(!any, "kirpilmis yanitlarin hepsi reddedilir");

    /* Her baytı bozarak dene: sonuç önemsiz, çökmemesi yeterli */
    for (uint32_t i = 2; i < sizeof(good); i++) {
        for (uint32_t v = 0; v < 256; v += 51) {
            kmemcpy(buf, good, sizeof(good));
            buf[i] = (uint8_t)v;
            dns_parse_response(buf, sizeof(buf), 0x1234, ip);
        }
    }
    check(true, "bozuk yanitlar cokertmiyor");

    uint8_t out[300];
    char longname[300];
    for (int i = 0; i < 299; i++) longname[i] = 'a';
    longname[299] = '\0';
    check(dns_encode_name(out, sizeof(out), "zerux.org") == 11 && out[0] == 5 && out[6] == 3, "isim kodlama");
    check(dns_encode_name(out, sizeof(out), longname) < 0, "asiri uzun isim");
    longname[70] = '\0';
    check(dns_encode_name(out, sizeof(out), longname) < 0, "63 karakterden uzun etiket");
    check(dns_encode_name(out, 5, "zerux.org") < 0, "kucuk tampon");
    check(dns_encode_name(out, sizeof(out), "a..b") < 0, "bos etiket");
}

/* ── GUI ve dosya biçimleri (kernel'de kaldıkları sürece) ───────────────── */

static volatile int g_destroyed;
static void on_test_destroy(window_t *win) { (void)win; g_destroyed++; }

/* Scancode dizisini işler, üretilen basma olaylarını out'a yazar */
static int kbd_type(const uint8_t *sc, int n, kbd_event_t *out, int max) {
    kbd_event_t e;
    int got = 0;
    for (int i = 0; i < n; i++) keyboard_feed(sc[i]);
    while (keyboard_get_event(&e)) if (e.pressed && got < max) out[got++] = e;
    return got;
}
#define TYPE(...) kbd_type((const uint8_t[]){ __VA_ARGS__ }, (int)sizeof((const uint8_t[]){ __VA_ARGS__ }), e, 8)

static void test_keyboard(void) {
    kbd_event_t e[8];
    char old[4];
    kstrcpy(old, keyboard_layout());
    uint32_t fl = irq_save();                            /* olayları masaüstü değil bu test okusun */
    while (keyboard_get_event(NULL)) { }
    while (keyboard_has_char()) keyboard_getchar();

    keyboard_set_layout("trq");
    bool tr = TYPE(0x17, 0x97, 0x28, 0xA8, 0x1A, 0x9A, 0x27, 0xA7) == 4 &&
              e[0].ch == 0x131 && e[1].ch == 'i' && e[2].ch == 0x11F && e[3].ch == 0x15F && e[0].code == 0;
    tr = tr && (uint8_t)keyboard_getchar() == 0xC4 && (uint8_t)keyboard_getchar() == 0xB1 && keyboard_getchar() == 'i';
    bool upper = TYPE(0x2A, 0x17, 0x97, 0x28, 0xA8, 0xAA) == 2 && e[0].ch == 'I' && e[1].ch == 0x130;
    bool caps = TYPE(0x3A, 0xBA, 0x28, 0xA8, 0x03, 0x83, 0x3A, 0xBA) == 2 && e[0].ch == 0x130 && e[1].ch == '2';
    bool altgr = TYPE(0xE0, 0x38, 0x10, 0x90, 0x08, 0x88, 0xE0, 0xB8, 0x10, 0x90) == 3 &&
                 e[0].ch == '@' && e[1].ch == '{' && e[2].ch == 'q';
    bool arrows = TYPE(0xE0, 0x48, 0xE0, 0xC8, 0xE0, 0x2A, 0xE0, 0x4B, 0xE0, 0xCB, 0xE0, 0xAA) == 2 &&
                  e[0].code == ZX_KEY_UP && e[1].code == ZX_KEY_LEFT && !e[0].ch && !(keyboard_get_mods() & ZX_MOD_SHIFT);
    bool pad = TYPE(0x47, 0xC7, 0x52, 0xD2, 0x53, 0xD3, 0xE0, 0x35, 0xE0, 0xB5) == 4 &&
               e[0].ch == '7' && e[1].ch == '0' && e[2].ch == '.' && e[3].ch == '/';
    bool nav = TYPE(0x45, 0xC5, 0x48, 0xC8, 0x47, 0xC7, 0x4C, 0xCC, 0x4E, 0xCE, 0x4A, 0xCA, 0x45, 0xC5) == 4 &&
               e[0].code == ZX_KEY_UP && e[1].code == ZX_KEY_HOME && e[2].ch == '+' && e[3].ch == '-';
    bool pause = TYPE(0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5, 0x48, 0xC8) == 1 && e[0].ch == '8' && !(keyboard_get_mods() & ZX_MOD_CTRL);
    bool ctrl = TYPE(0x1D, 0x20, 0xA0, 0x9D) == 1 && e[0].code == 'd' && e[0].ch == 4;
    bool shot = TYPE(0xE0, 0x2A, 0xE0, 0x37, 0xE0, 0xB7, 0xE0, 0xAA) == 1 && e[0].code == ZX_KEY_PRTSC && !e[0].ch &&
                TYPE(0x38, 0x54, 0xD4, 0xB8) == 1 && e[0].code == ZX_KEY_PRTSC && (e[0].mods & ZX_MOD_ALT);
    bool us = !keyboard_set_layout("yok") && keyboard_set_layout("us") && TYPE(0x17, 0x97, 0x27, 0xA7) == 2 &&
              e[0].ch == 'i' && e[1].ch == ';';

    keyboard_set_layout(old);
    keyboard_sync_leds();
    while (keyboard_has_char()) keyboard_getchar();
    irq_restore(fl);
    check(shot, "klavye: PrtSc ve Alt+PrtSc");
    check(tr && upper, "Turkce Q: harfler ve buyuk I/noktali I, konsola UTF-8");
    check(caps && altgr, "Caps Lock yalniz harflere, AltGr @ ve {");
    check(arrows, "ok tuslari (sahte Shift ile birlikte)");
    check(pad && nav && pause, "sayi takimi: Num Lock acikken rakam, kapaliyken ok; Pause bozmaz");
    check(ctrl && us, "Ctrl harfi ve ABD duzeni");
}

static void test_gui(void) {
    g_destroyed = 0;
    bool ok = true;
    for (int i = 0; i < 40; i++) {                   /* pencere tablosu 16 girdili */
        /* Gizli oluştur: masaüstü thread'i bu pencereyi hiç çizmesin */
        uint32_t fl = irq_save();
        int32_t id = wm_create_window("ktest", 10, 10, 200, 120);
        if (id >= 0) {
            wm_set_destroy_handler(id, on_test_destroy);
            wm_show_window(id, false);
        }
        irq_restore(fl);
        if (id < 0 || !wm_get_content_surface(id)) { ok = false; break; }
        fl = irq_save();
        wm_destroy_window(id);
        irq_restore(fl);
    }
    check(ok && g_destroyed == 40, "40 pencere olustur/yok et, on_destroy cagrildi");
    check(wm_get_window(-1) == NULL && wm_get_window(9999) == NULL, "gecersiz pencere numarasi");
    extern void selftest_gui_api(bool (*chk)(bool cond, const char *what));
    selftest_gui_api(check);
}

#define T_PNG "/disk/fat0/ktest.png"

static bool png_rejected(const uint8_t *data, uint32_t len) {
    vfs_unlink(T_PNG);
    if (write_file(T_PNG, data, len) < 0) return false;
    gfx_surface_t *s = png_load(T_PNG);
    if (s) surface_destroy(s);
    return s == NULL;
}

static void test_png(void) {
    note("sonraki png uyarilari bilerek uretiliyor");
    static const uint8_t base[] = {
        0x89, 'P', 'N', 'G', 13, 10, 26, 10,
        0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, 8, 6, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 8, 'I', 'D', 'A', 'T', 0x78, 0x9C, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0,
        0, 0, 0, 0, 'I', 'E', 'N', 'D', 0, 0, 0, 0
    };
    uint8_t png[sizeof(base)];
    kmemcpy(png, base, sizeof(base));
    check(png_load("/disk/fat0/yokboyle.png") == NULL, "olmayan dosya");
    check(png_rejected((const uint8_t *)"PNG olmayan bir dosya", 21), "yanlis imza");
    check(png_rejected(png, 20), "yarim IHDR");
    check(png_rejected(png, sizeof(png)), "bozuk sikistirilmis veri");
    png[16] = 0x7F;                                  /* genişlik ~2 milyar */
    check(png_rejected(png, sizeof(png)), "dev boyut iddiasi");
    png[16] = 0;
    png[8] = png[9] = png[10] = png[11] = 0xFF;      /* chunk uzunluğu 4 GB */
    check(png_rejected(png, sizeof(png)), "dev chunk uzunlugu");
    vfs_unlink(T_PNG);
}

/* ── Grafik ─────────────────────────────────────────────────────────────── */

#define T_BMP "/disk/fat0/ktest.bmp"

static void test_gfx(void) {
    gfx_surface_t *dst = surface_create(16, 16), *img = surface_create(3, 1);
    if (check(dst && img, "yuzeyler")) {
        surface_clear(dst, 0x000000FF);
        img->pixels[0] = 0x00FFFFFF;                 /* tam saydam  */
        img->pixels[1] = 0xFF123456;                 /* opak        */
        img->pixels[2] = 0x80FF0000;                 /* yarı saydam */
        gfx_stretch_blit(dst, 0, 0, 3, 1, img, 0, 0, 3, 1);
        uint32_t m = dst->pixels[2];
        check(dst->pixels[0] == 0x0000FF && dst->pixels[1] == 0x123456 &&
              (m >> 16) == 0x80 && (m & 0xFF) == 0x7F, "piksel basina saydamlik");

        surface_clear(dst, 0x111111);
        gfx_draw_text_over(dst, 0, 0, "A", 0xFFFFFF);
        uint32_t bg = 0, fg = 0;
        for (uint32_t i = 0; i < 256; i++) { bg += dst->pixels[i] == 0x111111; fg += dst->pixels[i] == 0xFFFFFF; }
        check(fg > 0 && bg + fg == 256, "saydam zeminli yazi zemini bozmaz");

        surface_clear(dst, 0);
        surface_set_clip(dst, 4, 4, 4, 4);
        gfx_gradient_rect(dst, -5, -5, 50, 50, 0xFFFFFF, 0xFFFFFF, 1);
        uint32_t n = 0;
        for (uint32_t i = 0; i < 256; i++) n += dst->pixels[i] != 0;
        check(n == 16 && dst->pixels[4 * 16 + 4], "kirpma alani disina cizilmez");
    }
    surface_destroy(dst);
    surface_destroy(img);

    gfx_surface_t *bar = surface_create(SPLASH_BAR_W + 8, SPLASH_CELL + 8);
    if (check(bar != NULL, "acilis cubugu yuzeyi")) {
        const uint32_t row = (4 + SPLASH_CELL / 2) * bar->pitch + 4;
        bool cells_ok = true;
        for (uint32_t n = 0; n <= SPLASH_CELLS; n++) {
            splash_draw_bar(bar, 4, 4, n);
            uint32_t full = 0;
            for (uint32_t i = 0; i < SPLASH_CELLS; i++)
                full += bar->pixels[row + i * (SPLASH_CELL + SPLASH_GAP) + SPLASH_CELL / 2] != THEME_BG_DEEP;
            if (full != n) cells_ok = false;
        }
        check(cells_ok, "acilis cubugu her adimda bir kare doluyor");
        uint32_t stray = 0;
        for (uint32_t i = 0; i < bar->width; i++) stray += bar->pixels[i] != 0;
        check(stray == 0 && bar->pixels[row + SPLASH_CELL] == 0 && bar->pixels[row + SPLASH_BAR_W] == 0,
              "acilis cubugu alaninin disina tasmiyor");
        surface_destroy(bar);
    }
    if (g_vbe_enabled) {
        splash_goodbye(0, 0);
        uint32_t text = 0, stray = 0;
        for (uint32_t i = 0; i < (uint32_t)g_vbe_width * g_vbe_height; i++) {
            if (g_vbe_shadow[i] == THEME_BLACK) continue;
            uint32_t y = i / g_vbe_width;
            if (y > g_vbe_height / 3u && y < g_vbe_height * 2u / 3u) text++; else stray++;
        }
        int held = splash_frame();
        splash_goodbye_end();
        check(held && text > 500 && !stray && !splash_frame(), "kapanis ekrani: yazi ortada, bitince masaustu geri gelir");
    }

    /* 2x1, 24 bit BMP: mavi, kırmızı (satır 8 bayta tamamlanır) */
    static const uint8_t bmp[62] = {
        'B', 'M', 62, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 1, 0, 24, 0,
        [54] = 0xFF, 0, 0, 0, 0, 0xFF
    };
    vfs_unlink(T_BMP);
    gfx_surface_t *b = write_file(T_BMP, bmp, sizeof(bmp)) == 0 ? bmp_load(T_BMP) : NULL;
    check(b && b->width == 2 && b->pixels[0] == 0xFF0000FF && b->pixels[1] == 0xFFFF0000,
          "BMP opak yuklenir (olceklenince gorunmez olmaz)");
    surface_destroy(b);
    vfs_unlink(T_BMP);

    dirty_rect_t d[DAMAGE_MAX];
    uint32_t n = damage_add(d, 0, 0, 0, 100, 36);
    n = damage_add(d, n, 900, 700, 20, 20);
    check(n == 2, "hasar: uzak bolgeler birlesmez");
    n = damage_add(d, n, 50, 20, 860, 690);
    check(n == 1 && d[0].x == 0 && d[0].y == 0 && d[0].w == 920 && d[0].h == 720, "hasar: degen bolgeler birlesir");
    n = 0;
    for (int32_t i = 0; i < 100; i++) n = damage_add(d, n, (i % 10) * 50, (i / 10) * 50, 10, 10);
    bool covered = n <= DAMAGE_MAX;
    for (int32_t i = 0; i < 100 && covered; i++) {
        bool in = false;
        for (uint32_t k = 0; k < n; k++)
            in |= d[k].x <= (i % 10) * 50 && d[k].y <= (i / 10) * 50 &&
                  d[k].x + d[k].w >= (i % 10) * 50 + 10 && d[k].y + d[k].h >= (i / 10) * 50 + 10;
        covered = in;
    }
    check(covered, "hasar: liste tasinca hicbir bolge kaybolmaz");

    if (g_vbe_enabled) {
        uint32_t wc = vmm_write_combining_flag(), page;
        vmm_page(vmm_get_kernel_page_directory(), (uintptr_t)g_vbe_buffer, &page);
        check((page & VMM_FLAG_WRITETHROUGH) == wc,
              wc ? "ekran bellegi write-combining" : "PAT yok: ekran bellegi normal eslenmis");
    }

    static const struct { const char *path; uint32_t w, h; } art[] = {
        { "/disk/fat0/images/wallpaper.png", 1024, 768 }, { "/disk/fat0/images/boot.png", 1024, 768 },
        { "/disk/fat0/images/logo.png", 28, 28 }, { "/disk/fat0/images/taskmgr.png", 64, 64 },
    };
    bool ok = true;
    for (uint32_t i = 0; i < sizeof(art) / sizeof(art[0]); i++) {
        gfx_surface_t *s = png_load(art[i].path);
        if (!s || s->width != art[i].w || s->height != art[i].h) {
            serial_printf("       %s: %ux%u\n", art[i].path, s ? s->width : 0, s ? s->height : 0);
            ok = false;
        }
        surface_destroy(s);
    }
    check(ok, "tema: duvar kagidi, acilis ekrani, logo ve simge aciliyor");
}

/* ── Çok çekirdek ───────────────────────────────────────────────────────── */

#define SMP_ROUNDS 20000u

static spinlock_t        g_t_lock;
static volatile uint32_t g_t_sum;
static volatile int      g_t_seen[SMP_MAX_CPUS];

static void smp_t_who(void *arg) { *(volatile int *)arg = smp_cpu_index(); }

static void smp_t_count(void *arg) {
    (void)arg;
    for (uint32_t i = 0; i < SMP_ROUNDS; i++) {
        uint32_t fl = spin_lock_irqsave(&g_t_lock);
        g_t_sum = g_t_sum + 1;             /* kilitsiz olsaydı artışlar kaybolurdu */
        spin_unlock_irqrestore(&g_t_lock, fl);
    }
}

static bool hex_is(const uint8_t *p, const char *hex) {
    for (; *hex; hex += 2, p++)
        for (int k = 0; k < 2; k++) {
            int d = k ? *p & 15 : *p >> 4;
            if (hex[k] != "0123456789abcdef"[d]) return false;
        }
    return true;
}

static void test_random(void) {
    static uint8_t in[200], out[8192];
    uint8_t h[64];
    uint32_t key[8];
    for (uint32_t i = 0; i < sizeof(in); i++) in[i] = (uint8_t)i;
    for (uint32_t i = 0; i < 32; i++) ((uint8_t *)key)[i] = (uint8_t)i;
    blake2s(h, "abc", 3);
    bool ok = hex_is(h, "508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982");
    blake2s(h, in, 200);
    ok = ok && hex_is(h, "6d244e1a06ce4ef578dd0f63aff0936706735119ca9c8d22d86c801414ab9741");
    blake2s(h, "", 0);
    check(ok && hex_is(h, "69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9"), "BLAKE2s: bilinen ozetler");
    chacha20_block(h, key, 1, (const uint32_t[3]){ 0x09000000, 0x4A000000, 0 });
    check(hex_is(h, "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4ed2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e"),
          "ChaCha20: RFC 8439 ornegi");

    uint32_t t0 = timer_get_uptime_ms(), ones = 0, same = 0;
    random_wait();
    note(random_ready() ? "hazir" : "HAZIR DEGIL");
    check(timer_get_uptime_ms() - t0 < 30000, "belirsizlik toplandi");
    static uint32_t seen[1024];
    for (int i = 0; i < 1024; i++) seen[i] = random_u32();
    for (int i = 0; i < 1024; i++) for (int k = 0; k < i; k++) if (seen[i] == seen[k]) same++;
    /* 65536 bitte beklenen 32768, standart sapma 128: on sapma pay */
    uint32_t count[256] = { 0 }, far = 0;
    random_bytes(out, sizeof(out));
    for (uint32_t i = 0; i < sizeof(out); i++) { count[out[i]]++; for (int b = 0; b < 8; b++) ones += out[i] >> b & 1; }
    for (int i = 0; i < 256; i++) if (count[i] == 0 || count[i] > 90) far++;            /* beklenen 32 */
    check(same <= 2 && ones > 31488 && ones < 34048 && !far, "cikti yinelenmiyor, bitler ve baytlar dengeli");
    uint8_t guard[40];
    ok = true;
    for (uint32_t n = 0; n <= 34; n++) {                     /* istenenden fazlası yazılmaz */
        for (uint32_t i = 0; i < sizeof(guard); i++) guard[i] = 0xA5;
        random_bytes(guard + 2, n);
        for (uint32_t i = 0; i < sizeof(guard); i++) if ((i < 2 || i >= 2 + n) && guard[i] != 0xA5) ok = false;
    }
    check(ok, "tampon disina yazilmaz");
}

static void test_acpi(void) {
    uint8_t typ[2] = { 9, 9 };
    static const uint8_t H55[] = { 0x10, 0x00, 0x08, '\\', '_', 'S', '5', '_', 0x12, 0x0A, 0x04, 0x0A, 0x07, 0x0A, 0x07, 0x00, 0x00 };
    static const uint8_t ZERO[] = { 0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t WIDE[] = { 0x08, '_', 'S', '5', '_', 0x12, 0x4A, 0x01, 0x02, 0x0A, 0x05, 0x01, 0x00, 0x00, 0x00 };
    static const uint8_t REF[]  = { 0x70, '_', 'S', '5', '_', 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    bool ok = acpi_parse_s5(H55, sizeof(H55), typ) == 0 && typ[0] == 7 && typ[1] == 7;
    ok = ok && acpi_parse_s5(ZERO, sizeof(ZERO), typ) == 0 && typ[0] == 0 && typ[1] == 1;
    ok = ok && acpi_parse_s5(WIDE, sizeof(WIDE), typ) == 0 && typ[0] == 5 && typ[1] == 1;
    check(ok, "ACPI: kapali durumun kodu DSDT'den okunuyor");
    ok = acpi_parse_s5(REF, sizeof(REF), typ) < 0;
    for (uint32_t n = 0; n < 11; n++) ok = ok && acpi_parse_s5(ZERO, n < 10 ? n : 0, typ) < 0;
    check(ok, "ACPI: baglanti ve yarim tablo reddedilir");
}

static void test_smp(void) {
    int n = smp_cpu_found();
    check(spin_trylock(&g_t_lock) && !spin_trylock(&g_t_lock), "spinlock ikinci kez alinamaz");
    spin_unlock(&g_t_lock);
    check(smp_cpu_index() == 0 && smp_call(0, smp_t_who, NULL) < 0 && smp_call(n, smp_t_who, NULL) < 0,
          "gorevler ilk cekirdekte, gecersiz cekirdege is verilmez");
    if (n > 1 && !boot_cfg_int("smp", 1)) return;
    if (!check(smp_cpu_online() == n, "bulunan butun cekirdekler calisiyor")) return;
    if (n == 1) { note("tek cekirdek: paralel testler atlandi (make test TEST_SMP=4)"); return; }

    /* Birçok tur: uyuyan çekirdeğe gönderilen kesme hiç kaybolmamalı */
    bool ok = true;
    for (int round = 0; round < 200 && ok; round++) {
        for (int i = 1; i < n; i++) {
            g_t_seen[i] = -1;
            ok = ok && smp_call(i, smp_t_who, (void *)&g_t_seen[i]) == 0;
        }
        for (int i = 1; i < n; i++) ok = ok && smp_wait(i, 2000) == 0 && g_t_seen[i] == i;
    }
    check(ok, "her cekirdek kendisine verilen isi yapiyor (200 tur)");

    g_t_sum = 0;
    ok = true;
    for (int i = 1; i < n; i++) ok = smp_call(i, smp_t_count, NULL) == 0 && ok;
    smp_t_count(NULL);
    for (int i = 1; i < n; i++) ok = smp_wait(i, 20000) == 0 && ok;
    check(ok && g_t_sum == (uint32_t)n * SMP_ROUNDS, "cekirdekler ayni sayaci spinlock ile hatasiz artiriyor");
}

/* ── Çalıştırıcı ────────────────────────────────────────────────────────── */

typedef struct {
    const char *name;
    void (*fn)(void);
} test_group_t;

/* Kural tablosu; gerçek programlarla denemesi: systest ve sectest */
static void test_net_config(void) {
    static const char *const BAD[] = {
        "DHCP=0\nMASK=255.255.255.0\n", "DHCP=0\nIP=192.168.1.5\n", "DHCP=0\nIP=192.168.1.0\nMASK=255.255.255.0\n",
        "DHCP=0\nIP=192.168.1.255\nMASK=255.255.255.0\n", "DHCP=0\nIP=192.168.1.5\nMASK=255.0.255.0\n", "DHCP=0\nIP=192.168.1.5\nMASK=255.255.255.255\n",
        "DHCP=0\nIP=127.0.0.1\nMASK=255.0.0.0\n", "DHCP=0\nIP=230.1.1.1\nMASK=255.255.255.0\n", "DHCP=0\nIP=192.168.1.5\nMASK=255.255.255.0\nGW=10.0.0.1\n",
        "DHCP=0\nIP=192.168.1.500\nMASK=255.255.255.0\n",
    };
    net_config_t c;
    bool ok = net_config_parse("", &c) && c.dhcp && net_config_parse("DHCP=1\nIP=1\n", &c) && c.dhcp;
    for (uint32_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) ok = ok && !net_config_parse(BAD[i], &c) && c.dhcp;
    check(ok, "net.cfg: bos dosya DHCP, gecersiz sabit adres reddedilir");
    check(net_config_parse("DHCP=0\r\nIP=192.168.1.50\r\nMASK=255.255.255.0\r\nGW=192.168.1.1\r\nDNS=8.8.4.4", &c) && !c.dhcp && c.ip == 0xC0A80132 &&
          c.mask == 0xFFFFFF00 && c.gw == 0xC0A80101 && c.dns == 0x08080404, "net.cfg: sabit adres okunuyor");
}

/* ── Uzun görev listesi ─────────────────────────────────────────────────── */

#define MANY 70
static volatile int g_many_stop;
static void many_thread(void) { while (!g_many_stop) task_sleep_ms(20); }

static void test_tasks_text(void) {
    int pids[MANY], made = 0, lines = 0, init = 0;
    char *text = kmalloc(ZX_TASKS_TEXT);
    if (!text) { check(false, "bellek"); return; }
    g_many_stop = 0;
    while (made < MANY && (pids[made] = spawn_thread(many_thread, "kalabalik", NULL)) > 0) made++;
    int fd = vfs_open("/live/tasks", 0), n = fd < 0 ? 0 : vfs_read(fd, (uint8_t *)text, ZX_TASKS_TEXT - 1);
    if (fd >= 0) vfs_close(fd);
    text[n > 0 ? n : 0] = '\0';
    for (int i = 0; i < n; i++) {
        if (!kstrncmp(text + i, "Name: kalabalik ", 16)) lines++;
        if (!kstrncmp(text + i, "Name: console ", 14)) init++;
    }
    g_many_stop = 1;
    for (int i = 0; i < made; i++) wait_child(pids[i], NULL, 3000);
    kfree(text);
    check(made == MANY && lines == MANY && init == 1, "/live/tasks 70 ek gorevle de eksiksiz");
}

static void test_security(void) {
    #define SBIN "/disk/fat0/bin/"
    #define SCFG "/disk/fat0/cfg/"
    check(sec_image_caps(SBIN "terminal.elf") == ZX_CAP_ALL && sec_image_caps("/disk/fat0/BIN/TaskMgr.ELF") == (ZX_CAP_PROCESS | ZX_CAP_USERS) &&
          sec_image_caps(SBIN "firewall.elf") == ZX_CAP_NETWORK, "sistem programlarinin izni taniniyor");
    check(!sec_image_caps(SBIN "aurora.elf") && !sec_image_caps(SBIN "yok.elf") && !sec_image_caps(SBIN) &&
          !sec_image_caps("/disk/fat0/terminal.elf") && !sec_image_caps(SBIN "alt/terminal.elf") &&
          !sec_image_caps("/user/terminal.elf") && !sec_image_caps(SBIN "terminal.elf2") && !sec_image_caps("/disk/fat0/bin2/terminal.elf"),
          "listede olmayan ya da baska yerdeki program izinsiz");
    check(sec_path_need(SBIN "ls.elf", 1) == ZX_CAP_SYSFILES && !sec_path_need(SBIN "ls.elf", 0) &&
          sec_path_need("/disk/fat0/Cfg", 1) == ZX_CAP_SYSFILES && sec_path_need(SCFG "login.cfg", 0) == ZX_CAP_SECRETS &&
          sec_path_need(SCFG "LOGIN~1.CFG", 1) == ZX_CAP_SECRETS && sec_path_need(SCFG "boot.cfg", 0) && sec_path_need(SCFG "yeni.cfg", 0) && sec_path_need(SCFG "console.cfg", 0) &&
          sec_path_need(SCFG "console.cfg", 1) == (ZX_CAP_SYSFILES | ZX_CAP_USERS) && sec_path_foreign("ali", SCFG "hostname.cfg", 0) == 0 && sec_path_need(SCFG "hostname.cfg", 1) == (ZX_CAP_SYSFILES | ZX_CAP_USERS) && !sec_path_need(SCFG "Theme.cfg", 0) && !sec_path_need("/disk/fat0/cfg", 0),
          "bin ve cfg korunuyor, cfg icinde yalnizca listedekiler okunur");
    check(sec_path_need("/disk/fat0/binary.txt", 1) == ZX_CAP_FILES && sec_path_need("/disk/fat0/cfgx/login.cfg", 1) == ZX_CAP_FILES &&
          !sec_path_need("/disk/fat0/binary.txt", 0) && sec_path_need("/disk/usb0/x", 1) == ZX_CAP_FILES && !sec_path_need("/disk/usb0/x", 0) && !sec_path_need("/diskx/x", 1) && !sec_path_need("/user/x", 1) &&
          sec_path_need("/linux/etc", 0) == ZX_CAP_FILES && sec_path_foreign("ali", "/linux/etc", 1) && !sec_path_foreign("ali", "/linux/etc", 0) &&
          !sec_path_need("/live/tasks", 0) && !sec_path_need("/wire/null", 1), "diskte okuma serbest, yazma izinli");
    check(sec_path_need("/live/ctl", 0) && sec_path_need("/live/pcap", 0) == ZX_CAP_MONITOR &&
          sec_path_need("/wire/kbd", 1) == ZX_CAP_MONITOR && sec_path_need("/wire/serial0", 1) == ZX_CAP_CONTROL, "kontrol, paket ve klavye aygitlari korunuyor");
    const char *home = kenv_get("HOME"), *user = kenv_get("USER");
    check(home && user && !kstrcmp(home, KENV_HOME) && !kstrcmp(user, KENV_USER) && vfs_lookup(KENV_HOME "/desktop") &&
          sec_path_need(KENV_HOME "/a.txt", 1) == ZX_CAP_FILES && !sec_path_need(KENV_HOME "/a.txt", 0),
          "kullanici: system, klasoru ve masaustu acilista hazir");
    const char *au = SBIN "aurora.elf";
    char dir[40];
    check(sec_path_need("/disk/fat0/data", 0) == ZX_CAP_FILES && sec_path_need("/disk/fat0/DATA/aurora/x", 0) == ZX_CAP_FILES,
          "veri klasorleri okumaya da kapali");
    check(sec_owns_path("ali", au, "/disk/fat0/users/ali/downloads/a.zip") && !sec_owns_path("ali", au, "/disk/fat0/users/ali/documents/a") &&
          !sec_owns_path("ali", au, "/disk/fat0/users/veli/downloads/a") && !sec_owns_path("ali", au, "/disk/fat0/users/ali/downloads2/a") &&
          !sec_owns_path("ali", SBIN "wget.elf", "/disk/fat0/users/ali/downloads/a"), "tarayici yalnizca kullanicisinin indirilenler klasorune yazar");
    check(sec_owns_path(KENV_USER, au, "/disk/fat0/data/aurora") && sec_owns_path(KENV_USER, SBIN "Aurora.ELF", "/disk/fat0/Data/AURORA/a/b") &&
          !sec_owns_path(KENV_USER, au, "/disk/fat0/data") && !sec_owns_path(KENV_USER, au, "/disk/fat0/data/aurora2/x") &&
          !sec_owns_path(KENV_USER, au, "/disk/fat0/data/auror") && !sec_owns_path(KENV_USER, au, "/disk/fat0/data/resim/x") &&
          !sec_owns_path(KENV_USER, "/disk/fat0/aurora.elf", "/disk/fat0/data/aurora") && !sec_owns_path(KENV_USER, SBIN ".elf", "/disk/fat0/data/") &&
          !sec_owns_path(KENV_USER, SBIN "alt/aurora.elf", "/disk/fat0/data/aurora"), "her program yalnizca kendi veri klasorunun sahibi");
    check(sec_data_dir(KENV_USER, SBIN "Aurora.elf", dir, sizeof(dir)) == 22 && !kstrcmp(dir, "/disk/fat0/data/aurora") &&
          sec_data_dir(KENV_USER, au, dir, 22) == -ZX_ERANGE && sec_data_dir(KENV_USER, "/user/aurora.elf", dir, sizeof(dir)) == -ZX_EPERM,
          "veri klasorunun yolu");
    check(sec_data_dir("ali", au, dir, sizeof(dir)) > 0 && !kstrcmp(dir, "/disk/fat0/users/ali/data/aurora") &&
          sec_owns_path("ali", au, "/disk/fat0/users/ali/data/aurora/x") && !sec_owns_path("ali", au, "/disk/fat0/data/aurora/x") &&
          !sec_owns_path("ali", au, "/disk/fat0/users/veli/data/aurora") &&
          sec_path_need("/disk/fat0/users/ali/data/resim", 0) == ZX_CAP_FILES && !sec_path_need("/disk/fat0/users/ali/database", 0),
          "program klasoru kullaniciya gore ayri");
    #define UDIR "/disk/fat0/users/"
    check(!sec_path_foreign("ali", UDIR "ali/a", 1) && !sec_path_foreign("ali", UDIR "Ali", 1) && sec_path_foreign("ali", UDIR "veli/a", 0) == 1 &&
          sec_path_foreign("ali", UDIR "alix", 0) == 1 && sec_path_foreign("ali", UDIR "al", 0) == 1 && !sec_path_foreign("ali", UDIR, 0) &&
          sec_path_foreign("ali", UDIR "system/a", 0) == 1 && sec_path_foreign("ali", UDIR "system/a", 1) == 2 &&
          !sec_path_foreign(KENV_USER, UDIR "system/a", 1) && sec_path_foreign(KENV_USER, UDIR "ali/a", 1) == 1, "kullanici klasorleri: baskasininki ve system");
    check(sec_path_foreign("ali", "/disk/fat0/a.txt", 1) == 1 && !sec_path_foreign("ali", "/disk/fat0/a.txt", 0) && !sec_path_foreign("ali", "/disk/usb0/a", 1) &&
          sec_path_foreign("ali", "/disk/fat0/var/a", 0) == 1 && !sec_path_foreign(KENV_USER, "/disk/fat0/var/a", 1) && sec_path_need("/disk/fat0/var/log/boot.log", 0) == ZX_CAP_USERS &&
          sec_path_need("/live/dmesg", 0) && sec_path_foreign("ali", "/disk/fat0/data/aurora", 0) == 1 && sec_path_foreign("ali", UDIR "yeni", 1) == 1,
          "ortak yerler: herkes okur, system yazar; var ve kernel gunlugu kapali");
    check(sec_path_need(SCFG "parola/ali", 0) == ZX_CAP_ACCOUNT && sec_path_need(SCFG "PAROLA", 0) == ZX_CAP_ACCOUNT && sec_path_foreign("ali", SCFG "parola/ali", 1) == 1 && sec_path_foreign("ali", SCFG "parola/ali", 0) == 1 && !sec_path_foreign(KENV_USER, SCFG "parola/system", 1) &&
          sec_path_foreign("ali", SCFG "parola/veli", 0) == 1 && sec_path_foreign("ali", SCFG "parola/system", 1) == 2 && sec_path_foreign("ali", SCFG "parola", 0) == 1 &&
          sec_path_need(SCFG "users.cfg", 1) == ZX_CAP_ACCOUNT && sec_path_foreign("ali", SCFG "Users.cfg", 1) == 1 && !sec_path_need(SCFG "users.cfg", 0) &&
          !sec_path_need(SCFG "lang.cfg", 0) && sec_path_need(SCFG "lang.cfg", 1) == (ZX_CAP_SYSFILES | ZX_CAP_USERS) && !sec_path_need(SCFG "lang/tr.txt", 0) && sec_path_need(SCFG "lang/tr.txt", 1) == ZX_CAP_SYSFILES && sec_path_need(SCFG "language.cfg", 0),
          "parola ve hesap dosyalari");
    check(sec_path_need(SCFG "anahtar/system", 0) == ZX_CAP_ACCOUNT && sec_path_need(SCFG "Anahtar", 1) == ZX_CAP_ACCOUNT && sec_path_foreign("ali", SCFG "anahtar/system", 0) == 1 &&
          sec_path_foreign("ali", SCFG "anahtar/ali", 0) == 1 && sec_path_foreign("ali", SCFG "ANAHTAR/ali", 1) == 1 && !sec_path_foreign(KENV_USER, SCFG "anahtar/system", 1),
          "uzaktan giris anahtarlarini yalnizca system okur ve yazar");
    check(sec_path_need(SCFG "uzak.cfg", 1) == (ZX_CAP_SYSFILES | ZX_CAP_NETWORK) && !sec_path_need(SCFG "uzak.cfg", 0) && sec_path_need(SCFG "giris.cfg", 1) == ZX_CAP_ACCOUNT &&
          sec_path_foreign("ali", SCFG "GIRIS.CFG", 1) == 2 && !sec_path_foreign("ali", SCFG "giris.cfg", 0) && !sec_path_foreign(KENV_USER, SCFG "giris.cfg", 1),
          "uzak baglanti ve otomatik giris dosyalari");
    bool ok;
    static process_t pp, cp;                  /* yığına konmayacak kadar büyük */
    static task_t p = { .proc = &pp }, c = { .proc = &cp };
    p.is_user = c.is_user = 1;
    pp.caps = ZX_CAP_PROCESS;
    sec_set_identity(&c, SBIN "terminal.elf", &p);
    bool cut = cp.caps == ZX_CAP_PROCESS && !kstrcmp(cp.app, SBIN "terminal.elf");
    sec_set_identity(&c, SBIN "ls.elf", &p);
    check(cut && cp.caps == 0 && !kstrcmp(cp.user, pp.user), "yetki = programin izni ile baslatanin yetkisinin kesisimi");
    sec_set_identity(&p, SBIN "terminal.elf", NULL);
    ok = !kstrcmp(pp.user, KENV_USER) && pp.caps == ZX_CAP_ALL && sec_login(&p, "Ali", ZX_CAP_ALL) == -ZX_EINVAL && sec_login(&p, "", ZX_CAP_ALL) == -ZX_EINVAL &&
         sec_login(&p, "a/b", ZX_CAP_ALL) == -ZX_EINVAL && sec_login(&p, "onaltiharfuzunad", ZX_CAP_ALL) == -ZX_EINVAL &&
         sec_login(&p, "ali", ZX_CAP_FILES | ZX_CAP_USERS) == (ZX_CAP_FILES | ZX_CAP_USERS);
    sec_set_identity(&c, SBIN "terminal.elf", &p);
    check(ok && !kstrcmp(cp.user, "ali") && cp.caps == (ZX_CAP_FILES | ZX_CAP_USERS), "giris yapan kullanici ve kalan yetki cocuklara gecer");
    check(sec_login(&p, KENV_USER, ZX_CAP_ALL) == -ZX_EPERM && !kstrcmp(pp.user, "ali"), "baska kullanici system olamaz");
    pp.caps = 0;
    sec_set_identity(&c, SBIN "sudo.elf", &p);
    ok = cp.caps == ZX_CAP_ALL && !kstrcmp(cp.user, "ali") && sec_login(&c, KENV_USER, ZX_CAP_ALL) == ZX_CAP_ALL && !kstrcmp(cp.user, KENV_USER);
    sec_set_identity(&c, "/disk/fat0/users/ali/sudo.elf", &p);
    ok = ok && cp.caps == 0;
    kstrcpy(pp.user, KENV_USER);
    sec_set_identity(&c, SBIN "sudo.elf", &p);
    check(ok && cp.caps == 0, "SUID: yalnizca bin/sudo.elf; system'in yetkisiz programina guc vermez");
    check(sec_can_exec("ali", SBIN "ls.elf") && sec_can_exec("ali", UDIR "ali/a.elf") && !sec_can_exec("ali", UDIR "veli/a.elf") && !sec_can_exec("ali", "/disk/usb0/a.elf") &&
          !sec_can_exec("ali", "/disk/fat0/var/a.elf") && !sec_can_exec("ali", "/disk/fat0/a.elf") && !sec_can_exec("ali", SBIN "Init.elf") && !sec_can_exec("ali", SBIN "httpd.elf") &&
          sec_can_exec(KENV_USER, SBIN "init.elf") && !sec_can_exec(KENV_USER, "/disk/usb0/a.elf") && !sec_can_exec(KENV_USER, "/disk/fat0/var/a.elf"), "calistirma: bin ve kendi klasoru");
    char who[ZX_USER_MAX];
    ok = sec_mode(SBIN "sudo.elf", 0, who) == 04755 && !kstrcmp(who, KENV_USER) && sec_mode(SBIN "init.elf", 0, who) == 0744 && sec_mode(SCFG "boot.cfg", 0, who) == 0600 &&
         sec_mode(SCFG "users.cfg", 0, who) == 0644 && sec_mode("/disk/usb0/a.txt", 0, who) == 0666;
    check(ok && sec_mode(UDIR "Ali/a.elf", 0, who) == 0700 && !kstrcmp(who, "ali") && sec_mode(SCFG "parola", 1, who) == 0700 && !kstrcmp(who, KENV_USER), "stat: rwx bitleri ve sahibi kurallarla ayni");
    ok = true;
    for (int i = 0; i < 5; i++) ok = ok && !sec_attempt("sinama", 0, 1000);
    ok = ok && sec_attempt("sinama", 0, 1000) == 5000 && sec_attempt("sinama", 0, 5999) == 1 && !sec_attempt("baska", 0, 1000) && !sec_attempt("sinama", 0, 6000) &&
         sec_attempt("sinama", 0, 6000) == 10000;
    for (uint32_t now = 100000, i = 0; i < 10; i++, now += 60000) ok = ok && !sec_attempt("sinama", 0, now);
    check(ok && sec_attempt("sinama", 0, 640000) == 60000 && !sec_attempt("sinama", 1, 640000) && !sec_attempt("sinama", 0, 640000) && !sec_attempt("sinama", 1, 0) && !sec_attempt("baska", 1, 0),
          "parola denemeleri: bes yanlistan sonra artan bekleme, dogru parola sifirlar");
}

/* Bu thread'i geçici olarak bir kullanıcının programı gibi gösterir; NULL = yeniden kernel */
static void act_as(const char *user) {
    task_t *t = task_get_current();
    uint32_t n = 0;
    for (; user && user[n] && n < ZX_USER_MAX - 1; n++) t->proc->user[n] = user[n];
    t->proc->user[n] = '\0';
    t->is_user = user != NULL;
    t->lookup_mark = 0;                    /* öncekinin "çağrısı" bitti: syscall_enter() gibi */
}

static int open_null(int32_t *fds, int max)   { int n = 0; while (n < max && (fds[n] = vfs_open("/wire/null", 0)) >= 0) n++; return n; }
static int open_events(int32_t *fds, int max) { int n = 0; while (n < max && (fds[n] = event_open(0)) >= 0) n++; return n; }
static int open_socks(int32_t *fds, int max)  { int n = 0; while (n < max && (fds[n] = socket(AF_INET, SOCK_DGRAM, 0)) >= 0) n++; return n; }

static int open_unix(int32_t *fds, int max)   { int n = 0; while (n < max && (fds[n] = unix_socket(SOCK_STREAM)) >= 0) n++; return n; }

/* İki kullanıcı alabildiğini alır: ilki payında durur, ikisi birlikte ortak sınırda; system'e yer kalır */
static bool quota_holds(int (*open)(int32_t *, int), int mine, int all) {
    static int32_t fds[VFS_MAX_FDS + 1];
    int32_t extra;
    uint32_t fl = irq_save();              /* öteki görevler dolu tabloyu görmesin */
    act_as("t-ali");
    int a = open(fds, VFS_MAX_FDS);
    act_as("t-veli");
    int b = open(fds + a, VFS_MAX_FDS - a);
    act_as(KENV_USER);
    int sys = open(&extra, 1);
    if (sys) vfs_close(extra);
    act_as(NULL);
    int n = a + b;
    while (n > 0) vfs_close(fds[--n]);
    act_as("t-ali");
    int again = open(&extra, 1);
    if (again) vfs_close(extra);
    act_as(NULL);
    irq_restore(fl);
    if (a == mine && a + b == all && sys == 1 && again == 1) return true;
    serial_printf("       ali %d/%d, ikisi %d/%d, system %d, yeniden %d\n", a, mine, a + b, all, sys, again);
    return false;
}

static void test_quota(void) {
    check(quota_holds(open_null, SEC_USER_FILES, SEC_ALL_FILES), "acik dosya siniri: bir kullanici tabloyu dolduramaz");
    check(quota_holds(open_events, SEC_USER_EVENTS, SEC_ALL_EVENTS), "olay dinleyicisi siniri");
    check(quota_holds(open_socks, SEC_USER_SOCKETS, SEC_ALL_SOCKETS), "soket siniri");
    check(quota_holds(open_unix, SEC_USER_UNIX, SEC_ALL_UNIX), "yerel soket siniri");

    /* Biten ama beklenmeyen işlem de sayılır, bu yüzden hemen bitmeleri sonucu değiştirmez */
    static const char *const av[] = { "cat", "/wire/null", NULL };
    int pid[3], left = 0;
    g_user_procs_max = 3;                  /* bu thread de o sırada t-ali'nin işlemi sayılır */
    act_as("t-ali");
    for (int i = 0; i < 3; i++) pid[i] = elf_spawn(SBIN "cat.elf", av, NULL, 0);
    act_as(NULL);
    g_user_procs_max = SEC_USER_PROCS;
    check(pid[0] > 0 && pid[1] > 0 && pid[2] == -ZX_EAGAIN && task_count_user("t-ali", 0) == 2, "islem siniri: ucuncu program baslamadi");
    for (int i = 0; i < 3; i++) {
        int32_t st;
        if (pid[i] <= 0) continue;
        task_kill(pid[i]);
        if (!wait_child(pid[i], &st, 3000)) left++;
    }
    check(!left && task_count_user("t-ali", 0) == 0, "islem siniri: bitenler sayidan dustu");
}

static void test_ext2(void) {
    extern void selftest_ext2(bool (*chk)(bool cond, const char *what));
    selftest_ext2(check);
}

static void test_events(void) {
    extern void selftest_events(bool (*chk)(bool cond, const char *what));
    selftest_events(check);
}

static void test_linuxfs(void) {
    extern void selftest_linuxfs(bool (*chk)(bool cond, const char *what), void (*act)(const char *user));
    selftest_linuxfs(check, act_as);
}

static void test_unix(void) {
    extern void selftest_unix(bool (*chk)(bool cond, const char *what));
    selftest_unix(check);
}

static void test_watchdog(void) {
    extern void selftest_watchdog(bool (*chk)(bool cond, const char *what));
    selftest_watchdog(check);
}

static const test_group_t g_groups[] = {
    { "pmm",      test_pmm      },
    { "ram",      test_ram      },
    { "vmm",      test_vmm      },
    { "ortak",    test_shared_frames },
    { "bolge",    test_regions  },
    { "dosyamap", test_filemap  },
    { "filelock", test_filelock },
    { "heap",     test_heap     },
    { "gorev",    test_tasks    },
    { "fpu",      test_fpu      },
    { "sync",     test_sync     },
    { "smp",      test_smp      },
    { "rastgele", test_random   },
    { "acpi",     test_acpi     },
    { "oops",     test_oops     },
    { "vfs",      test_vfs      },
    { "pipe",     test_pipe     },
    { "olay",     test_events   },
    { "linuxfs",  test_linuxfs  },
    { "unix",     test_unix     },
    { "panik",    test_panic_text },
    { "bekci",    test_watchdog },
    { "disk",     test_disk     },
    { "blok",     test_blk      },
    { "usb",      test_usb      },
    { "ses",      test_sound    },
    { "fat32",    test_fat32    },
    { "adlar",    test_names    },
    { "ext2",     test_ext2     },
    { "elf",      test_elf      },
    { "yetki",    test_security },
    { "sinir",    test_quota    },
    { "gorevler", test_tasks_text },
    { "ag-ayari", test_net_config },
    { "tcp",      test_tcp      },
    { "nic", test_nic },
    { "arp", test_arp },
    { "firewall", test_firewall },
    { "firewall-cfg", test_firewall_cfg },
    { "ping",     test_ping     },
    { "dns",      test_dns      },
    { "shell",    test_shell    },
    { "klavye",   test_keyboard },
    { "gui",      test_gui      },
    { "png",      test_png      },
    { "grafik",   test_gfx      },
    { "disk-ortak", test_disk_shared },
    { "seri",     test_serial },
    { "usb-hiz",  test_usb_speed },
    { "usb-hata", test_usb_recovery },   /* sonda: basarisiz olursa otekileri etkilemesin */
};

/* Grup bittiğinde bellek başlangıçtaki düzeye inmeli. Arka plan thread'leri
 * (ağ, log) kısa süreli bellek kullanabildiğinden birkaç saniye tanınır. Bilerek çökertilen program için
 * masaüstü 5 saniyelik bir bildirim penceresi açar: süre ondan uzun olmalı. */
/* Yeniden kullanım için elde tutulan kernel yığınları sızıntı değildir */
static uint32_t avail_pages(void) { return pmm_get_free_blocks() + kstack_cached_pages(); }

static bool leaked(uint32_t free_pages, uint32_t heap_used) {
    for (int i = 0; i < 160; i++) {
        if (avail_pages() >= free_pages && kheap_get_used_size() <= heap_used) return false;
        task_sleep_ms(50);
    }
    return true;
}

/* Masaüstü bir sayfaya ilk kez dokunduysa (ilk çökme bildirimi) o sayfa geri gelmez ama ikinci turda yenisi de gitmez;
 * gerçek sızıntı her turda yinelenir. Bu yüzden eksik çıkan grup bir kez daha çalıştırılır. */
static void check_leak(void (*fn)(void), uint32_t free_pages, uint32_t heap_used) {
    bool bad = leaked(free_pages, heap_used);
    for (int turn = 0; turn < 2 && bad; turn++) {
        uint32_t pages = avail_pages(), used = kheap_get_used_size();
        serial_printf("       sayfa: %d, heap: %d bayt eksik%s\n", (int)(free_pages - pages), (int)(used - heap_used), turn ? "" : ", grup yineleniyor");
        if (turn) break;
        free_pages = pages;
        heap_used = used;
        fn();
        bad = leaked(free_pages, heap_used);
    }
    check(!bad, "bellek sizintisi yok");
}

int selftest_run(void) {
    if (task_get_current()->is_user) return -1;   /* /live/ctl: kullanici adres alaninda calisamaz, selftest_start kullanilir */
    uint32_t fl = irq_save();
    bool busy = g_running;
    g_running = true;
    irq_restore(fl);
    if (busy) return -1;

    g_pass = g_fail = 0;
    serial_printf("\n=== ZeruX kernel testleri ===\n");
    for (uint32_t i = 0; i < sizeof(g_groups) / sizeof(g_groups[0]); i++) {
        g_group = g_groups[i].name;
        uint32_t pages = avail_pages(), used = kheap_get_used_size();
        g_groups[i].fn();
        check_leak(g_groups[i].fn, pages, used);
    }
    serial_printf("=== SONUC: %d/%d kernel testi basarili ===\n\n", g_pass, g_pass + g_fail);

    int fails = g_fail;
    g_running = false;
    return fails;
}

static void background_thread(void) { selftest_run(); }

int selftest_start(void) {
    if (g_running) return -1;
    return kthread_create(background_thread, "selftest") ? 0 : -1;
}

/* ── Test modu (make test) ──────────────────────────────────────────────── */

/* isa-debug-exit: porta v yazılınca QEMU (v << 1) | 1 koduyla kapanır.
 * tools/test_report.py ile aynı değerler: 16 = başarılı, 17+n = n hata, 126 = panic.
 * (0 kullanılmaz: QEMU'nun kendi hata kodu 1 ile karışırdı.) */
#define QEMU_EXIT_PORT 0xF4
#define EXIT_PASS      16
#define EXIT_PANIC     126

static void qemu_exit(uint8_t v) { outb(QEMU_EXIT_PORT, v); }

void selftest_on_panic(void) {
    if (g_test_mode) qemu_exit(EXIT_PANIC);
}

/* Kullanıcı alanı test programını çalıştırır; çıkış kodu = başarısız test sayısı */
static int run_program(const char *path, const char *name) {
    const char *argv[] = { name, NULL };
    g_group = "program";
    int pid = elf_spawn(path, argv, NULL, 0);
    int32_t st = -1;
    uint32_t limit = usb_msc_device(disk_system()) ? 600000 : 240000;            /* USB bellekte yüzlerce küçük dosya yavaş */
    bool done = pid > 0 && wait_child(pid, &st, limit);
    if (done && st == 0) { check(true, name); return 0; }

    check(false, name);
    serial_printf("       %s: pid=%d, %s, cikis kodu %d\n", path, pid, done ? "bitti" : "baslamadi/zaman asimi", st);
    return (done && st > 0) ? st : 1;
}

static void test_mode_thread(void) {
    /* Servisler ve DHCP otursun: adres testin ortasında değişirse loopback
     * bağlantıları kopar, açılıştaki ayırmalar da sızıntı gibi görünürdü. */
    for (int i = 0; i < 50 && !dhcp_is_bound(); i++) task_sleep_ms(100);

    /* Masaüstü de resimlerini yüklemiş olsun */
    for (int i = 0; i < 200 && !wm_has_user_layer(ZX_WIN_LAYER_DESKTOP); i++) task_sleep_ms(100);
    task_sleep_ms(3000);

    int fails = selftest_run();
    fails += run_program("/disk/fat0/bin/abitest.elf", "abitest");
    fails += run_program("/disk/fat0/bin/systest.elf", "systest");

    serial_printf("\n=== TEST BITTI: %d basarisiz ===\n", fails);
    qemu_exit((uint8_t)(EXIT_PASS + (fails > 100 ? 100 : fails)));

    /* Gerçek makinede (aygıt yok) normal çalışmaya devam edilir */
    g_test_mode = false;
}

void selftest_start_test_mode(void) {
    g_test_mode = true;
    if (!kthread_create(test_mode_thread, "selftest")) {
        kerr("test", "cannot start selftest thread");
        qemu_exit(EXIT_PASS + 1);
    }
}
