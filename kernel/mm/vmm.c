/* =============================================================================
 * ZeruX OS — Sanal bellek: adres düzeni, kullanıcı aralığı denetimi, kernel yığınları
 * File: kernel/mm/vmm.c
 * =============================================================================
 *
 * Sayfa tablolarının biçimi mimariye özgüdür: kernel/arch/<mimari>/paging.c
 * =============================================================================
 */

#include "klog.h"
#include "vmm.h"
#include "filemap.h"
#include "pmm.h"
#include "serial.h"
#include "cpu.h"
#include "task.h"
#include <stddef.h>

extern uint8_t _kernel_start[], _kernel_ro_end[];        /* linker.ld */

static page_directory_t *g_kernel_pdir = NULL;

/* =============================================================================
 * vmm_init() — Sanal Bellek Yöneticisini Başlat & Identity Mapping Kur
 * =============================================================================
 */
void vmm_init(const boot_info_t *boot_info) {

    if (!boot_info || boot_info->magic != BOOT_INFO_MAGIC) {
        kerr("mem", "VMM: invalid boot_info, paging not enabled");
        return;
    }

    /* 1. Kernel Page Directory için PMM'den 4 KB fiziki sayfa ayır */
    g_kernel_pdir = vmm_new_dir();
    if (!g_kernel_pdir) {
        kerr("mem", "VMM: cannot allocate kernel page directory");
        return;
    }

    /* 2. IDENTITY MAPPING: PMM'in yönettiği RAM'i birebir bağla (düzen: vmm.h).
     * Böylece PMM'den dönen herhangi bir fiziksel adrese (örneğin yeni Page Table'lara)
     * doğrudan erişebiliriz. */
    uintptr_t top = (uintptr_t)pmm_get_total_blocks() * VMM_PAGE_SIZE, low = 0x04000000;   /* ilk 64 MB her zaman */
    int bad = vmm_map_ram(g_kernel_pdir, 0, low) < 0;
    const e820_entry_t *map = (const e820_entry_t *)(uintptr_t)boot_info->e820_addr;
    for (uint32_t i = 0; i < boot_info->e820_count && !bad; i++) {
        uint64_t from = map[i].base_addr, to = from + map[i].length;
        if (map[i].type != E820_TYPE_USABLE) continue;
        if (from < low) from = low;
        if (to > top)   to = top;
        if (from < to) bad = vmm_map_ram(g_kernel_pdir, (uintptr_t)from & ~(uintptr_t)0xFFF, (uintptr_t)to) < 0;
    }
    if (bad) { kerr("mem", "VMM: out of memory for the page tables, paging not enabled"); return; }

    /* Kernel yığını bölgesinin tabloları şimdiden ayrılır: kullanıcı dizinleri
     * girdileri oluşturulurken kopyalar, sonradan eklenen tabloyu göremezdi. */
    for (uintptr_t a = KSTACK_BASE; a < KSTACK_END; a += ARCH_TABLE_SPAN) {
        if (vmm_map_page(g_kernel_pdir, a, 0, VMM_FLAG_PRESENT) == 0) vmm_unmap_page(g_kernel_pdir, a);
    }

    /* 3. CR3 Yazmacına Page Directory Fiziki Adresini Yükle */
    vmm_switch_page_directory(g_kernel_pdir);

    /* 4. Sayfalamayı aç */
    vmm_enable_paging();

    uint32_t cr0 = cpu_read_cr0();
    if (cr0 & 0x80000000) {
        pmm_enable_high();                              /* haritası olmayan sayfa verilemezdi */
        kdbg("mem", "paging on: identity map 0-%u MB, CR3=%p", (uint32_t)(top >> 20), (void*)g_kernel_pdir);
    } else {
        kerr("mem", "paging could not be enabled (CR0=0x%x)", cr0);
    }
}

/* =============================================================================
 * vmm_get_kernel_page_directory()
 * =============================================================================
 */
page_directory_t* vmm_get_kernel_page_directory(void) {
    return g_kernel_pdir;
}

/* =============================================================================
 * vmm_write_combining_flag() — PAT'ın 1. girdisini (PWT biti) WC yapar
 * =============================================================================
 * Açılışta bu girdi write-through'dur ve kernel'de hiçbir sayfa onu kullanmaz.
 */
#define MSR_PAT 0x277u

static bool g_pat_wc = false;

static void pat_enable_wc(void) {
    uint32_t lo, hi, fl = irq_save();
    __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(MSR_PAT));
    lo = (lo & ~0x0000FF00u) | 0x00000100u;                   /* PA1 = 01h (WC) */
    __asm__ __volatile__("wbinvd" ::: "memory");
    __asm__ __volatile__("wrmsr" : : "a"(lo), "d"(hi), "c"(MSR_PAT) : "memory");
    __asm__ __volatile__("wbinvd" ::: "memory");
    cpu_flush_tlb();
    irq_restore(fl);
}

/* PAT çekirdek başınadır: hepsinde aynı olmazsa aynı sayfa farklı türde önbelleklenir */
void vmm_init_cpu(void) {
    if (g_pat_wc) pat_enable_wc();
}

uint32_t vmm_write_combining_flag(void) {
    uintptr_t a = 1, b, c = 0, d;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(d & (1u << 5)) || !(d & (1u << 16))) return 0;      /* MSR ve PAT */

    if (!g_pat_wc) {
        pat_enable_wc();
        g_pat_wc = true;
    }
    return VMM_FLAG_WRITETHROUGH;
}

/* Aygıt belleğini aynı adrese, önbelleksiz haritalar. Kullanıcı görevleri kernel tablolarını
 * açılırken kopyalar: yalnızca açılışta çağrılmalı. NULL = bellek yok */
volatile void *vmm_map_mmio(uintptr_t phys, uint32_t size) {
    page_directory_t *pdir = vmm_get_kernel_page_directory();
    for (uintptr_t p = phys & ~(uintptr_t)0xFFF, end = phys + size - 1; p <= end; p += VMM_PAGE_SIZE) {
        if (vmm_map_page(pdir, p, p, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_CACHE_DISABLE | VMM_FLAG_NOEXEC) != 0) return NULL;
        vmm_flush_tlb_entry(p);
    }
    return (volatile void *)phys;
}

uintptr_t vmm_get_physical_address(page_directory_t *pdir, uintptr_t virt_addr) {
    uint32_t flags;
    uintptr_t page = pdir ? vmm_page(pdir, virt_addr, &flags) : 0;
    return pdir && (flags & VMM_FLAG_PRESENT) ? page | (virt_addr & (VMM_PAGE_SIZE - 1)) : 0;
}

/* =============================================================================
 * vmm_user_range_ok() — Ring 3 işaretçi denetimi (tüm syscall'lar bunu kullanır)
 * =============================================================================
 */
#define FORKED (VMM_FLAG_PRESENT | VMM_FLAG_USER | VMM_FLAG_LAZY)

/* vmm_page() bitleri; yığının henüz dokunulmamış yeri de söz verilmiş sayılır */
static uint32_t user_flags(page_directory_t *pdir, uintptr_t va) {
    uint32_t flags;
    vmm_page(pdir, va, &flags);
    if (!flags && va >= USER_STACK_LIMIT && va < USER_STACK_TOP)
        flags = VMM_FLAG_LAZY | VMM_FLAG_USER | VMM_FLAG_WRITABLE | VMM_FLAG_NOEXEC;
    if ((flags & FORKED) == FORKED) flags |= VMM_FLAG_WRITABLE;
    return flags;
}

/* Programın adres alanı: program bölgesi ve mmap bölgesi. İkisine birden taşan aralık olmaz */
static int user_space(uintptr_t addr, uintptr_t len) {
    return (addr >= VMM_USER_BASE && addr < VMM_USER_END && len <= VMM_USER_END - addr) ||
           (addr >= VMM_MMAP_BASE && addr < VMM_MMAP_END && len <= VMM_MMAP_END - addr);
}

int vmm_user_range_ok(page_directory_t *pdir, uintptr_t addr, uintptr_t len, int write) {
    if (!pdir || len == 0 || !user_space(addr, len)) return 0;

    uint32_t need = VMM_FLAG_USER | (write ? VMM_FLAG_WRITABLE : 0);
    uintptr_t last = (addr + len - 1) & ~(uintptr_t)0xFFF;
    int slept = 0;
    for (uintptr_t p = addr & ~(uintptr_t)0xFFF; p <= last || slept; p += VMM_PAGE_SIZE) {
        if (p > last) { p = (addr & ~(uintptr_t)0xFFF) - VMM_PAGE_SIZE; slept = 0; continue; }      /* dosya okunurken öncekiler değişmiş olabilir */
        uint32_t have = user_flags(pdir, p);
        if ((have & need) != need || !(have & (VMM_FLAG_PRESENT | VMM_FLAG_LAZY | VMM_FLAG_FILE))) return 0;
        if (ARCH_LINUX && (have & VMM_FLAG_FILE)) {                      /* kernel dokunmadan önce gelsin */
            if (filemap_fault(pdir, p) <= 0) return 0;
            slept = 1;
        }
    }
    return 1;
}

/* =============================================================================
 * İlk dokunuşta ayrılan sayfalar
 * =============================================================================
 */
static volatile uint32_t g_lazy = 0;

void vmm_lazy_count(int n) { __atomic_fetch_add(&g_lazy, (uint32_t)n, __ATOMIC_RELAXED); }
uint32_t vmm_lazy_pages(void) { return g_lazy; }

uint32_t vmm_pages_available(void) {
    uint32_t left = pmm_get_free_blocks(), owed = g_lazy;
    return left > owed ? left - owed : 0;
}

int vmm_has_room(uintptr_t pages) {
    return pages + VMM_USER_RESERVE <= vmm_pages_available() || (filemap_reclaim() && pages + VMM_USER_RESERVE <= vmm_pages_available());
}

static void *zero_frame(void) {
    uint32_t *p = pmm_alloc_block();
    for (uint32_t i = 0; p && i < VMM_PAGE_SIZE / 4; i++) p[i] = 0;
    return p;
}

void *vmm_new_user_frame(void) {
    return vmm_has_room(1) ? zero_frame() : NULL;
}

int vmm_fault_in(page_directory_t *pdir, uintptr_t virt_addr) {
    if (!pdir || !user_space(virt_addr, 1)) return 0;
    uint32_t flags = user_flags(pdir, virt_addr);
    if ((flags & (VMM_FLAG_LAZY | VMM_FLAG_PRESENT)) != VMM_FLAG_LAZY) return 0;
    /* Yığının 8 MB'ı hesaba yazılmaz: başkasına söz verilen bellekten alınamaz */
    void *frame = (flags & VMM_FLAG_UNCOUNTED) || (virt_addr >= USER_STACK_LIMIT && virt_addr < USER_STACK_TOP) ? vmm_new_user_frame() : zero_frame();
    if (!frame) return -1;
    if (vmm_map_page(pdir, virt_addr & ~(uintptr_t)0xFFF, (uintptr_t)frame, (flags & ~(uint32_t)VMM_FLAG_LAZY) | VMM_FLAG_PRESENT) == 0) return 1;
    pmm_free_block(frame);
    return -1;
}

int vmm_unshare(page_directory_t *pdir, uintptr_t virt_addr) {
    uint32_t flags, fl = irq_save();
    int r = 0;
    uintptr_t phys = pdir && user_space(virt_addr, 1) ? vmm_page(pdir, virt_addr, &flags) : 0;
    if (phys && (flags & (VMM_FLAG_USER | VMM_FLAG_WRITABLE)) == (VMM_FLAG_USER | VMM_FLAG_WRITABLE)) r = 1;   /* bu arada başka bir thread açtı */
    else if (phys && (flags & FORKED) == FORKED) {
        uint32_t *copy = pmm_block_shared((void *)phys) ? pmm_alloc_block() : (uint32_t *)phys;
        if (copy && copy != (uint32_t *)phys) for (uint32_t i = 0; i < VMM_PAGE_SIZE / 4; i++) copy[i] = ((const uint32_t *)phys)[i];
        r = copy && vmm_map_page(pdir, virt_addr & ~(uintptr_t)0xFFF, (uintptr_t)copy, (flags & ~(uint32_t)VMM_FLAG_LAZY) | VMM_FLAG_WRITABLE) == 0 ? 1 : -1;
        if (r > 0 && copy != (uint32_t *)phys) pmm_free_block((void *)phys);          /* ortaklıktaki pay */
    }
    irq_restore(fl);
    return r;
}

/* =============================================================================
 * Kernel'in kendini koruması
 * =============================================================================
 */
void vmm_protect_kernel(void) {
    if (!g_kernel_pdir) return;
    for (uintptr_t a = (uintptr_t)_kernel_start & ~(uintptr_t)0xFFF; a < (uintptr_t)_kernel_ro_end; a += VMM_PAGE_SIZE)
        vmm_map_page(g_kernel_pdir, a, a, VMM_FLAG_PRESENT);
}

void vmm_guard_null(void) {
    vmm_unmap_page(g_kernel_pdir, 0);
}

/* Boşalan yığın haritada kalır ve sıradaki göreve verilir; KSTACK_KEEP'ten fazlası geri verilir, yoksa bir kez
 * 256 thread açan program RAM'i kalıcı olarak azaltırdı. Öteki çekirdek her görevi yeni CR3 ile başlatır
 * (run_user), genel (PGE) sayfa kullanılmaz: TLB'sinde eski adres kalmaz. */
_Static_assert(TASK_STACK_SIZE < KSTACK_SLOT, "yigin yuvaya sigmali");
#define KSTACK_GUARD (KSTACK_SLOT - TASK_STACK_SIZE)

static uint8_t  g_kstack_used[KSTACK_MAX], g_kstack_mapped[KSTACK_MAX];
static uint32_t g_kstack_cached = 0;

static void kstack_drop(uintptr_t base, uint32_t len) {
    while (len) {
        len -= VMM_PAGE_SIZE;
        uintptr_t phys = vmm_get_physical_address(g_kernel_pdir, base + len);
        vmm_unmap_page(g_kernel_pdir, base + len);
        pmm_free_block((void *)phys);
    }
}

void *kstack_alloc(void) {
    uint32_t fl = irq_save();
    int slot = -1;
    for (uint32_t i = 0; i < KSTACK_MAX; i++) {
        if (g_kstack_used[i]) continue;
        if (g_kstack_mapped[i]) { slot = (int)i; break; }
        if (slot < 0) slot = (int)i;
    }
    if (slot < 0) { irq_restore(fl); return NULL; }

    uintptr_t base = KSTACK_BASE + (uintptr_t)slot * KSTACK_SLOT + KSTACK_GUARD;
    if (g_kstack_mapped[slot]) {
        g_kstack_cached--;
    } else {
        for (uint32_t off = 0; off < TASK_STACK_SIZE; off += VMM_PAGE_SIZE) {
            void *f = pmm_alloc_block();
            if (!f || vmm_map_page(g_kernel_pdir, base + off, (uintptr_t)f, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NOEXEC) < 0) {
                if (f) pmm_free_block(f);
                kstack_drop(base, off);            /* yarım kalanı geri ver */
                irq_restore(fl);
                return NULL;
            }
        }
        g_kstack_mapped[slot] = 1;
    }
    g_kstack_used[slot] = 1;
    irq_restore(fl);
    return (void *)base;
}

void kstack_free(void *base) {
    uintptr_t a = (uintptr_t)base;
    if (a < KSTACK_BASE || a >= KSTACK_END) return;
    uint32_t fl = irq_save();
    uint32_t slot = (uint32_t)(a - KSTACK_BASE) / KSTACK_SLOT;
    if (g_kstack_used[slot]) {
        g_kstack_used[slot] = 0;
        if (g_kstack_cached < KSTACK_KEEP) g_kstack_cached++;
        else {
            g_kstack_mapped[slot] = 0;
            kstack_drop(KSTACK_BASE + (uintptr_t)slot * KSTACK_SLOT + KSTACK_GUARD, TASK_STACK_SIZE);
        }
    }
    irq_restore(fl);
}

uint32_t kstack_cached_pages(void) { return g_kstack_cached * (TASK_STACK_SIZE / VMM_PAGE_SIZE); }

int kstack_is_guard(uintptr_t addr) {
    return addr >= KSTACK_BASE && addr < KSTACK_END && (addr - KSTACK_BASE) % KSTACK_SLOT < KSTACK_GUARD;
}
