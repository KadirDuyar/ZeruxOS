/* =============================================================================
 * ZeruX OS — Virtual Memory Manager (VMM / 32-bit Paging) Header
 * File: kernel/include/vmm.h
 * =============================================================================
 *
 * x86 32-bit Two-Tier Paging (İki Seviyeli Sayfalama Mimari) Sürücüsüdür.
 * Sanal adresleri (Virtual Address) fiziksel adreslere (Physical Address)
 * haritalar ve donanımsal bellek korumasını (CR0.PG = 1, CR3) aktif eder.
 * =============================================================================
 */

#ifndef VMM_H
#define VMM_H

#include <stdint.h>
#include "boot_info.h"

/* x86 Paging Bayrakları (Page Directory Entry & Page Table Entry Bits) */
#define VMM_FLAG_PRESENT        (1 << 0)  /* 1 = Sayfa fiziki bellekte mevcut */
#define VMM_FLAG_WRITABLE       (1 << 1)  /* 1 = Okunabilir & Yazılabilir, 0 = Read Only */
#define VMM_FLAG_SHARED        0x200   /* yazılıma ayrılmış bit: çerçeve başkasının, serbest bırakma */
#define VMM_FLAG_USER           (1 << 2)  /* 1 = User Mode (Ring 3), 0 = Kernel (Ring 0) */
#define VMM_FLAG_WRITETHROUGH   (1 << 3)  /* Write-Through Caching */
#define VMM_FLAG_CACHE_DISABLE  (1 << 4)  /* Cache Disable */
#define VMM_FLAG_ACCESSED       (1 << 5)  /* CPU Okuma/Yazmada 1 yapar */
#define VMM_FLAG_DIRTY          (1 << 6)  /* CPU Yazma işleminde 1 yapar */
#define VMM_PAGE_SIZE           4096      /* 4 KB */

/* Page Directory & Page Table Yapıları */
typedef uint32_t pd_entry_t;
typedef uint32_t pt_entry_t;

typedef struct {
    pt_entry_t entries[1024];
} __attribute__((aligned(4096))) page_table_t;

typedef struct {
    pd_entry_t entries[1024];
} __attribute__((aligned(4096))) page_directory_t;

/* Public API Bildirimleri */
void             vmm_init(const boot_info_t *boot_info);
page_directory_t* vmm_get_kernel_page_directory(void);
volatile void*    vmm_map_mmio(uint32_t phys, uint32_t size);

/* Framebuffer için sayfa bayrağı: PAT varsa write-combining, yoksa 0 */
uint32_t vmm_write_combining_flag(void);
void     vmm_init_cpu(void);          /* sonradan uyanan çekirdek: aynı PAT ayarı */
page_directory_t* vmm_create_user_dir(void);
void             vmm_free_dir(page_directory_t *pdir);
void             vmm_switch_page_directory(page_directory_t *pdir);
void             vmm_enable_paging(void);
void             vmm_protect_kernel(void);   /* kod + sabitler salt okunur */
void             vmm_guard_null(void);       /* 0. sayfa haritadan çıkar: NULL erişimi hata verir */

/* Kernel yığınları: her yuva 32 KB'dir; alttaki 16 KB boş bırakılır (koruma),
 * taşan yığın komşu belleği bozamadan hata verir. */
void            *kstack_alloc(void);         /* yığının tabanı | NULL */
void             kstack_free(void *base);
uint32_t         kstack_cached_pages(void);  /* yeniden kullanım için elde tutulan sayfa */
int              kstack_is_guard(uint32_t addr);

int              vmm_map_page(page_directory_t *pdir, uint32_t virt_addr, uint32_t phys_addr, uint32_t flags);
int              vmm_unmap_page(page_directory_t *pdir, uint32_t virt_addr);
uint32_t         vmm_get_physical_address(page_directory_t *pdir, uint32_t virt_addr);

/* Sanal adres düzeni (bütün işlemlerde aynı):
 *   0x00000000 .. VMM_RAM_LIMIT : RAM, birebir harita (yalnızca kernel)
 *   0x40000000 ..               : kernel heap'i (kheap.h)
 *   KSTACK_BASE ..              : koruma sayfalı kernel yığınları
 *   VMM_USER_BASE .. VMM_USER_END: kullanıcı programı, heap'i ve yığını
 *   0x80000000 ..               : aygıt belleği (framebuffer, ağ kartı), birebir
 * Kernel her çerçeveye birebir haritadan eriştiği için VMM_RAM_LIMIT'in
 * üstündeki RAM kullanılmaz. */
#define VMM_RAM_LIMIT     0x40000000u   /* 1 GB */
#define VMM_USER_BASE     0x50000000u   /* program yükleme adresi (user_apps/linker.ld) */
#define VMM_USER_END      0x80000000u
#define KSTACK_BASE       0x48000000u
#define KSTACK_SLOT       0x8000u       /* 16 KB koruma + 16 KB yığın */
#define KSTACK_MAX        1024u         /* aynı anda en çok görev */
#define KSTACK_END        (KSTACK_BASE + KSTACK_MAX * KSTACK_SLOT)

/* [addr, addr+len) aralığının tamamı Ring 3'e açık mı (write: yazılabilir mi)?
 * Taşan ve boş (len == 0) aralıklar için 0. */
int              vmm_user_range_ok(page_directory_t *pdir, uint32_t addr, uint32_t len, int write);

static inline void flush_tlb_single(uint32_t addr) {
    asm volatile("invlpg (%0)" ::"r" (addr) : "memory");
}

/* TLB Invalidate Assembly Primitive */
static inline void vmm_flush_tlb_entry(uint32_t virt_addr) {
    __asm__ __volatile__("invlpg (%0)" : : "r"(virt_addr) : "memory");
}

/* Adım 2.2 Doğrulama Testi */

#endif /* VMM_H */
