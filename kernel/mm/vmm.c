/* =============================================================================
 * ZeruX OS — Virtual Memory Manager (VMM / 32-bit Paging) Implementasyonu
 * File: kernel/mm/vmm.c
 * =============================================================================
 *
 * Bu dosya x86 32-bit Paging mimarisini kurar. Sanal adresleri fiziksel sayfalara
 * bağlar, Page Directory & Page Table yönetimi yapar ve CR3 / CR0.PG yazmaçları
 * ile donanımsal sayfalama korumasını aktif eder.
 * =============================================================================
 */

#include "klog.h"
#include "vmm.h"
#include "pmm.h"
#include "serial.h"
#include "cpu.h"
#include "task.h"
#include <stddef.h>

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
    g_kernel_pdir = (page_directory_t*)pmm_alloc_block();
    if (!g_kernel_pdir) {
        kerr("mem", "VMM: cannot allocate kernel page directory");
        return;
    }

    /* Page Directory girdilerini sıfırla (Not Present) */
    for (int i = 0; i < 1024; i++) {
        g_kernel_pdir->entries[i] = 0;
    }

    /* 2. IDENTITY MAPPING: PMM'in yönettiği RAM'i birebir bağla (düzen: vmm.h).
     * Böylece PMM'den dönen herhangi bir fiziksel adrese (örneğin yeni Page Table'lara)
     * doğrudan erişebiliriz. */
    uint32_t max_ram_addr = pmm_get_total_blocks() * VMM_PAGE_SIZE;   /* PMM'in verebileceği en üst adres */
    if (max_ram_addr < 0x04000000) max_ram_addr = 0x04000000; /* Min 64MB */

    for (uint32_t addr = 0; addr < max_ram_addr; addr += VMM_PAGE_SIZE) {
        vmm_map_page(g_kernel_pdir, addr, addr, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE);
    }

    /* Kernel yığını bölgesinin tabloları şimdiden ayrılır: kullanıcı dizinleri
     * girdileri oluşturulurken kopyalar, sonradan eklenen tabloyu göremezdi. */
    for (uint32_t a = KSTACK_BASE; a < KSTACK_END; a += 0x400000u) {
        if (vmm_map_page(g_kernel_pdir, a, 0, VMM_FLAG_PRESENT) == 0) vmm_unmap_page(g_kernel_pdir, a);
    }

    /* 3. CR3 Yazmacına Page Directory Fiziki Adresini Yükle */
    vmm_switch_page_directory(g_kernel_pdir);

    /* 4. CR0.PG (Bit 31) Açarak 32-bit Donanımsal Paging'i Aktif Et */
    vmm_enable_paging();

    uint32_t cr0 = cpu_read_cr0();
    if (cr0 & 0x80000000) {
        kdbg("mem", "paging on: identity map 0-%u MB, CR3=%p", max_ram_addr / (1024 * 1024), (void*)g_kernel_pdir);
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
 * vmm_switch_page_directory() — CR3 Yazmacına Yeni Page Directory Yükler
 * =============================================================================
 */
void vmm_switch_page_directory(page_directory_t *pdir) {
    if (!pdir) return;
    __asm__ __volatile__("mov %0, %%cr3" : : "r"((uint32_t)pdir) : "memory");
}

/* PG: sayfalama. WP: salt okunur sayfaya kernel de yazamaz (yoksa ring 0 korumayı
 * görmez). Diğer çekirdekler CR0'ı BSP'den alır (smp.c). */
void vmm_enable_paging(void) {
    __asm__ __volatile__(
        "mov %%cr0, %%eax\n"
        "or  $0x80010000, %%eax\n"
        "mov %%eax, %%cr0\n"
        : : : "eax", "memory"
    );
}

/* Bir dizin girdisinin sayfa tablosu kernel ile ortak mı? vmm_create_user_dir()
 * girdileri kopyaladığından ortaklığın ölçütü tablonun ADRESİDİR: girdinin
 * tamamı karşılaştırılamaz, çünkü CPU "erişildi" bitini her kopyada ayrı yazar. */
static int vmm_pde_shared(const page_directory_t *pdir, uint32_t pd_idx) {
    pd_entry_t k = g_kernel_pdir->entries[pd_idx], p = pdir->entries[pd_idx];
    return (k & VMM_FLAG_PRESENT) && (p & VMM_FLAG_PRESENT) && ((k ^ p) & 0xFFFFF000u) == 0;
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
    __asm__ __volatile__("wbinvd; mov %%cr3, %%eax; mov %%eax, %%cr3" ::: "eax", "memory");
    irq_restore(fl);
}

/* PAT çekirdek başınadır: hepsinde aynı olmazsa aynı sayfa farklı türde önbelleklenir */
void vmm_init_cpu(void) {
    if (g_pat_wc) pat_enable_wc();
}

uint32_t vmm_write_combining_flag(void) {
    uint32_t a = 1, b, c = 0, d;
    __asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(d & (1u << 5)) || !(d & (1u << 16))) return 0;      /* MSR ve PAT */

    if (!g_pat_wc) {
        pat_enable_wc();
        g_pat_wc = true;
    }
    return VMM_FLAG_WRITETHROUGH;
}

/* =============================================================================
 * vmm_map_page() — Sanal Adresi Fiziksel Adrese Haritalar
 * =============================================================================
 */
int vmm_map_page(page_directory_t *pdir, uint32_t virt_addr, uint32_t phys_addr, uint32_t flags) {
    if (!pdir) return -1;

    uint32_t pd_idx = virt_addr >> 22;          /* Üst 10 bit → Directory Index */
    uint32_t pt_idx = (virt_addr >> 12) & 0x3FF;/* Orta 10 bit → Table Index */

    pd_entry_t *pde = &pdir->entries[pd_idx];
    page_table_t *pt = NULL;

    /* Page Table mevcut değilse PMM'den yeni bir 4 KB sayfa al ve oluştur */
    if (!(*pde & VMM_FLAG_PRESENT)) {
        pt = (page_table_t*)pmm_alloc_block();
        if (!pt) return -1; /* Out of memory */

        for (int i = 0; i < 1024; i++) {
            pt->entries[i] = 0;
        }

        /* PDE kaydını oluştur */
        *pde = ((uint32_t)pt & 0xFFFFF000) | VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | (flags & VMM_FLAG_USER);
    } else {
        /* Kullanıcı sayfası kernel'in ortak tablosuna yazılamaz: bütün işlemleri etkilerdi */
        if ((flags & VMM_FLAG_USER) && vmm_pde_shared(pdir, pd_idx)) return -1;
        pt = (page_table_t*)(*pde & 0xFFFFF000);
        *pde |= (flags & VMM_FLAG_USER);
    }

    /* Page Table Entry kaydını yaz */
    pt->entries[pt_idx] = (phys_addr & 0xFFFFF000) | flags | VMM_FLAG_PRESENT;

    /* TLB Önbelleğini Temizle */
    vmm_flush_tlb_entry(virt_addr);
    return 0;
}

/* =============================================================================
 * vmm_unmap_page() — Sanal Adres Haritasını Kaldırır
 * =============================================================================
 */
int vmm_unmap_page(page_directory_t *pdir, uint32_t virt_addr) {
    if (!pdir) return -1;

    uint32_t pd_idx = virt_addr >> 22;
    uint32_t pt_idx = (virt_addr >> 12) & 0x3FF;

    pd_entry_t pde = pdir->entries[pd_idx];
    if (!(pde & VMM_FLAG_PRESENT)) return -1;

    page_table_t *pt = (page_table_t*)(pde & 0xFFFFF000);
    pt->entries[pt_idx] = 0;

    vmm_flush_tlb_entry(virt_addr);
    return 0;
}

/* Aygıt belleğini aynı adrese, önbelleksiz haritalar. Kullanıcı görevleri kernel tablolarını
 * açılırken kopyalar: yalnızca açılışta çağrılmalı. NULL = bellek yok */
volatile void *vmm_map_mmio(uint32_t phys, uint32_t size) {
    page_directory_t *pdir = vmm_get_kernel_page_directory();
    for (uint32_t p = phys & ~0xFFFu, end = phys + size - 1; p <= end; p += VMM_PAGE_SIZE) {
        if (vmm_map_page(pdir, p, p, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_CACHE_DISABLE) != 0) return NULL;
        vmm_flush_tlb_entry(p);
    }
    return (volatile void *)phys;
}

/* =============================================================================
 * vmm_get_physical_address() — Sanal Adresin Karşılığı Olan Fiziki Adresi Döner
 * =============================================================================
 */
uint32_t vmm_get_physical_address(page_directory_t *pdir, uint32_t virt_addr) {
    if (!pdir) return 0;

    uint32_t pd_idx = virt_addr >> 22;
    uint32_t pt_idx = (virt_addr >> 12) & 0x3FF;
    uint32_t offset = virt_addr & 0xFFF;

    pd_entry_t pde = pdir->entries[pd_idx];
    if (!(pde & VMM_FLAG_PRESENT)) return 0;

    page_table_t *pt = (page_table_t*)(pde & 0xFFFFF000);
    pt_entry_t pte = pt->entries[pt_idx];
    if (!(pte & VMM_FLAG_PRESENT)) return 0;

    return (pte & 0xFFFFF000) | offset;
}

/* =============================================================================
 * vmm_user_range_ok() — Ring 3 işaretçi denetimi (tüm syscall'lar bunu kullanır)
 * =============================================================================
 */
int vmm_user_range_ok(page_directory_t *pdir, uint32_t addr, uint32_t len, int write) {
    if (!pdir || len == 0) return 0;
    if (addr < VMM_USER_BASE || addr >= VMM_USER_END || len > VMM_USER_END - addr) return 0;

    uint32_t need = VMM_FLAG_PRESENT | VMM_FLAG_USER | (write ? VMM_FLAG_WRITABLE : 0);
    uint32_t last = (addr + len - 1) & ~0xFFFu;
    for (uint32_t p = addr & ~0xFFFu; p <= last; p += VMM_PAGE_SIZE) {
        pd_entry_t pde = pdir->entries[p >> 22];
        if ((pde & need) != need) return 0;
        pt_entry_t pte = ((page_table_t*)(pde & 0xFFFFF000u))->entries[(p >> 12) & 0x3FF];
        if ((pte & need) != need) return 0;
    }
    return 1;
}

/* =============================================================================
 * vmm_create_user_dir() — Create a new Page Directory cloned from Kernel
 * =============================================================================
 */
page_directory_t* vmm_create_user_dir(void) {
    /* 1. Allocate a 4KB-aligned physical page for the new Page Directory */
    page_directory_t *new_dir = (page_directory_t*)pmm_alloc_block();
    if (!new_dir) {
        kwarn("mem", "out of memory: new page directory");
        return 0;
    }

    /* 2. Copy the Kernel's Page Directory Entries (Shared Kernel Space) */
    /* Note: We share the Page Tables for Kernel space. User space PDEs are 0 in kernel_dir */
    for (int i = 0; i < 1024; i++) {
        new_dir->entries[i] = g_kernel_pdir->entries[i];
    }

    return new_dir;
}

/* =============================================================================
 * vmm_free_dir() - Free a Page Directory and all its user-space pages
 * =============================================================================
 */
void vmm_free_dir(page_directory_t *pdir) {
    if (!pdir || pdir == g_kernel_pdir) return;

    /* Iterate over all 1024 Page Directory Entries */
    for (int i = 0; i < 1024; i++) {
        if (vmm_pde_shared(pdir, (uint32_t)i)) continue;   /* tablo kernel'in: dokunma */
        
        if (pdir->entries[i] & VMM_FLAG_PRESENT) {
            uint32_t pt_phys = pdir->entries[i] & 0xFFFFF000;
            page_table_t *pt = (page_table_t*)pt_phys; /* Assuming Identity Mapping for PT access */
            
            /* Free all physical frames mapped by this Page Table */
            for (int j = 0; j < 1024; j++) {
                /* Yalnızca bu işleme ayrılmış (USER) ve paylaşılmayan sayfalar bizimdir */
                if ((pt->entries[j] & (VMM_FLAG_PRESENT | VMM_FLAG_USER)) == (VMM_FLAG_PRESENT | VMM_FLAG_USER) &&
                    (pt->entries[j] & VMM_FLAG_SHARED) == 0) {
                    uint32_t frame_phys = pt->entries[j] & 0xFFFFF000;
                    pmm_free_block((void*)frame_phys);
                }
            }
            /* Free the Page Table itself */
            pmm_free_block((void*)pt_phys);
        }
    }
    
    /* Finally, free the Page Directory itself */
    pmm_free_block((void*)pdir);
}

/* =============================================================================
 * Kernel'in kendini koruması
 * =============================================================================
 */
extern uint8_t _kernel_start[], _kernel_ro_end[];

void vmm_protect_kernel(void) {
    if (!g_kernel_pdir) return;
    for (uint32_t a = (uint32_t)_kernel_start & ~0xFFFu; a < (uint32_t)_kernel_ro_end; a += VMM_PAGE_SIZE)
        vmm_map_page(g_kernel_pdir, a, a, VMM_FLAG_PRESENT);
}

void vmm_guard_null(void) {
    vmm_unmap_page(g_kernel_pdir, 0);
}

/* Bir kez haritalanan yığın haritadan çıkarılmaz, sıradaki göreve verilir: hem
 * hızlıdır hem de öteki çekirdeklerin TLB'sinde eski adres kalması sorunu doğmaz. */
_Static_assert(TASK_STACK_SIZE < KSTACK_SLOT, "yigin yuvaya sigmali");
#define KSTACK_GUARD (KSTACK_SLOT - TASK_STACK_SIZE)

static uint8_t  g_kstack_used[KSTACK_MAX], g_kstack_mapped[KSTACK_MAX];
static uint32_t g_kstack_cached = 0;

void *kstack_alloc(void) {
    uint32_t fl = irq_save();
    int slot = -1;
    for (uint32_t i = 0; i < KSTACK_MAX; i++) {
        if (g_kstack_used[i]) continue;
        if (g_kstack_mapped[i]) { slot = (int)i; break; }
        if (slot < 0) slot = (int)i;
    }
    if (slot < 0) { irq_restore(fl); return NULL; }

    uint32_t base = KSTACK_BASE + (uint32_t)slot * KSTACK_SLOT + KSTACK_GUARD;
    if (g_kstack_mapped[slot]) {
        g_kstack_cached--;
    } else {
        for (uint32_t off = 0; off < TASK_STACK_SIZE; off += VMM_PAGE_SIZE) {
            void *f = pmm_alloc_block();
            if (!f || vmm_map_page(g_kernel_pdir, base + off, (uint32_t)f, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE) < 0) {
                if (f) pmm_free_block(f);
                while (off) {                      /* yarım kalanı geri ver */
                    off -= VMM_PAGE_SIZE;
                    uint32_t phys = vmm_get_physical_address(g_kernel_pdir, base + off);
                    vmm_unmap_page(g_kernel_pdir, base + off);
                    pmm_free_block((void *)phys);
                }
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
    uint32_t a = (uint32_t)base;
    if (a < KSTACK_BASE || a >= KSTACK_END) return;
    uint32_t fl = irq_save();
    uint32_t slot = (a - KSTACK_BASE) / KSTACK_SLOT;
    if (g_kstack_used[slot]) { g_kstack_used[slot] = 0; g_kstack_cached++; }
    irq_restore(fl);
}

uint32_t kstack_cached_pages(void) { return g_kstack_cached * (TASK_STACK_SIZE / VMM_PAGE_SIZE); }

int kstack_is_guard(uint32_t addr) {
    return addr >= KSTACK_BASE && addr < KSTACK_END && (addr - KSTACK_BASE) % KSTACK_SLOT < KSTACK_GUARD;
}
