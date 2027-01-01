/* =============================================================================
 * ZeruX OS — Sayfa tabloları: iki düzey, 32 bit girdiler
 * File: kernel/arch/x86/paging.c
 * =============================================================================
 * Üst 10 bit dizin girdisini, sonraki 10 bit tablo girdisini seçer. Tablolara
 * fiziksel adresleriyle erişilir (RAM birebir haritalıdır, bkz. vmm.h).
 */
#include "vmm.h"
#include "klog.h"
#include "pmm.h"
#include "smp.h"
#include <stddef.h>

typedef uint32_t pt_entry_t;           /* arch_dir_entry_t: arch.h */

typedef struct {
    pt_entry_t entries[1024];
} page_table_t;

struct page_directory {
    arch_dir_entry_t entries[1024];
};

page_directory_t *vmm_new_dir(void) {
    page_directory_t *d = pmm_alloc_block();
    for (int i = 0; d && i < 1024; i++) d->entries[i] = 0;
    return d;
}

arch_dir_entry_t *vmm_dir_entry(page_directory_t *pdir, uintptr_t virt_addr) {
    return &pdir->entries[virt_addr >> 22];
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
    arch_dir_entry_t k = vmm_get_kernel_page_directory()->entries[pd_idx], p = pdir->entries[pd_idx];
    return (k & VMM_FLAG_PRESENT) && (p & VMM_FLAG_PRESENT) && ((k ^ p) & 0xFFFFF000u) == 0;
}

int vmm_map_ram(page_directory_t *pdir, uintptr_t start, uintptr_t end) {
    for (uintptr_t a = start; a < end; a += VMM_PAGE_SIZE)
        if (vmm_map_page(pdir, a, a, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE) < 0) return -1;
    return 0;
}

static int is_lazy(pt_entry_t e) { return (e & (VMM_FLAG_LAZY | VMM_FLAG_PRESENT)) == VMM_FLAG_LAZY; }

/* Sayfa girdisini yazar; eski girdi bir sözse sayıdan düşer */
static void set_leaf(const page_directory_t *pdir, pt_entry_t *e, uintptr_t virt, pt_entry_t value) {
    pt_entry_t old = *e;
    if (is_lazy(*e)) vmm_lazy_count(-1);
    if (is_lazy(value)) vmm_lazy_count(1);
    *e = value;
    vmm_flush_tlb_entry(virt);
    if (old & VMM_FLAG_PRESENT) smp_recall_space(pdir);      /* öteki çekirdeklerin TLB'si */
}

/* Sayfanın girdisi; tablo yoksa oluşturulur. NULL: bellek yok ya da kernel'in ortak tablosu */
static pt_entry_t *leaf(page_directory_t *pdir, uintptr_t virt_addr, uint32_t flags) {
    if (!pdir) return NULL;

    uint32_t pd_idx = virt_addr >> 22;          /* Üst 10 bit → Directory Index */
    uint32_t pt_idx = (virt_addr >> 12) & 0x3FF;/* Orta 10 bit → Table Index */

    arch_dir_entry_t *pde = &pdir->entries[pd_idx];
    page_table_t *pt = NULL;

    /* Page Table mevcut değilse PMM'den yeni bir 4 KB sayfa al ve oluştur */
    if (!(*pde & VMM_FLAG_PRESENT)) {
        pt = (page_table_t*)pmm_alloc_block();
        if (!pt) return NULL; /* Out of memory */

        for (int i = 0; i < 1024; i++) {
            pt->entries[i] = 0;
        }

        /* PDE kaydını oluştur */
        *pde = ((uint32_t)pt & 0xFFFFF000) | VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | (flags & VMM_FLAG_USER);
    } else {
        /* Kullanıcı sayfası kernel'in ortak tablosuna yazılamaz: bütün işlemleri etkilerdi */
        if ((flags & VMM_FLAG_USER) && vmm_pde_shared(pdir, pd_idx)) return NULL;
        pt = (page_table_t*)(*pde & 0xFFFFF000);
        *pde |= (flags & VMM_FLAG_USER);
    }

    return &pt->entries[pt_idx];
}

int vmm_reserve_page(page_directory_t *pdir, uintptr_t virt_addr, uint32_t flags) {
    pt_entry_t *e = leaf(pdir, virt_addr, flags);
    if (!e) return -1;
    set_leaf(pdir, e, virt_addr, (flags & 0xFFFu & ~(uint32_t)VMM_FLAG_PRESENT) | VMM_FLAG_LAZY);
    return 0;
}

int vmm_map_page(page_directory_t *pdir, uintptr_t virt_addr, uintptr_t phys_addr, uint32_t flags) {
    pt_entry_t *e = leaf(pdir, virt_addr, flags);
    if (!e) return -1;
    set_leaf(pdir, e, virt_addr, (phys_addr & 0xFFFFF000) | (flags & 0xFFFu) | VMM_FLAG_PRESENT);
    return 0;
}

/* =============================================================================
 * vmm_unmap_page() — Sanal Adres Haritasını Kaldırır
 * =============================================================================
 */
int vmm_unmap_page(page_directory_t *pdir, uintptr_t virt_addr) {
    if (!pdir) return -1;

    uint32_t pd_idx = virt_addr >> 22;
    uint32_t pt_idx = (virt_addr >> 12) & 0x3FF;

    arch_dir_entry_t pde = pdir->entries[pd_idx];
    if (!(pde & VMM_FLAG_PRESENT)) return -1;

    page_table_t *pt = (page_table_t*)(pde & 0xFFFFF000);
    set_leaf(pdir, &pt->entries[pt_idx], virt_addr, 0);
    return 0;
}

uintptr_t vmm_page(page_directory_t *pdir, uintptr_t virt_addr, uint32_t *flags) {
    *flags = 0;
    arch_dir_entry_t pde = pdir->entries[virt_addr >> 22];
    if (!(pde & VMM_FLAG_PRESENT)) return 0;
    pt_entry_t pte = ((page_table_t*)(pde & 0xFFFFF000u))->entries[(virt_addr >> 12) & 0x3FF];
    if (!(pte & VMM_FLAG_PRESENT) && !is_lazy(pte)) return 0;
    /* İzin bitleri iki düzeyde de açıksa geçerlidir; öteki bitler yalnızca sayfanındır */
    *flags = (uint32_t)(pte & 0xFFFu & (pde | ~(arch_dir_entry_t)(VMM_FLAG_USER | VMM_FLAG_WRITABLE)));
    return pte & 0xFFFFF000u;            /* söz verilmiş sayfada 0 */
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
        new_dir->entries[i] = vmm_get_kernel_page_directory()->entries[i];
    }

    return new_dir;
}

/* =============================================================================
 * vmm_free_dir() - Free a Page Directory and all its user-space pages
 * =============================================================================
 */
void vmm_free_dir(page_directory_t *pdir) {
    if (!pdir || pdir == vmm_get_kernel_page_directory()) return;

    /* Iterate over all 1024 Page Directory Entries */
    for (int i = 0; i < 1024; i++) {
        if (vmm_pde_shared(pdir, (uint32_t)i)) continue;   /* tablo kernel'in: dokunma */
        
        if (pdir->entries[i] & VMM_FLAG_PRESENT) {
            uintptr_t pt_phys = pdir->entries[i] & 0xFFFFF000;
            page_table_t *pt = (page_table_t*)pt_phys; /* Assuming Identity Mapping for PT access */
            
            /* Free all physical frames mapped by this Page Table */
            for (int j = 0; j < 1024; j++) {
                if (is_lazy(pt->entries[j])) vmm_lazy_count(-1);
                /* Yalnızca bu işleme ayrılmış (USER ya da erişimi kapatılmış) ve paylaşılmayan sayfalar bizimdir */
                if ((pt->entries[j] & VMM_FLAG_PRESENT) && (pt->entries[j] & (VMM_FLAG_USER | VMM_FLAG_LAZY)) &&
                    (pt->entries[j] & VMM_FLAG_SHARED) == 0) {
                    uintptr_t frame_phys = pt->entries[j] & 0xFFFFF000;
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
