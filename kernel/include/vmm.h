/* =============================================================================
 * ZeruX OS — Sanal bellek
 * File: kernel/include/vmm.h
 * =============================================================================
 *
 * Sanal adresleri (Virtual Address) fiziksel adreslere (Physical Address)
 * haritalar ve donanımsal bellek korumasını (CR0.PG = 1, CR3) aktif eder.
 * =============================================================================
 */

#ifndef VMM_H
#define VMM_H

#include <stdint.h>
#include "arch.h"
#include "boot_info.h"

/* x86 Paging Bayrakları (Page Directory Entry & Page Table Entry Bits) */
#define VMM_FLAG_PRESENT        (1 << 0)  /* 1 = Sayfa fiziki bellekte mevcut */
#define VMM_FLAG_WRITABLE       (1 << 1)  /* 1 = Okunabilir & Yazılabilir, 0 = Read Only */
#define VMM_FLAG_SHARED        0x200   /* yazılıma ayrılmış bit: çerçeve başkasının, serbest bırakma */
#define VMM_FLAG_NOEXEC        0x400   /* bu sayfadan kod çalışmaz (işlemci desteklemiyorsa etkisiz) */
#define VMM_FLAG_LAZY          0x800   /* girdi boş ama sayfa programa söz verildi: ilk dokunuşta ayrılır.
                                        * PRESENT ile birlikte: çerçeve programın, ama erişimi kapalı (ZX_PROT_NONE) */
#define VMM_FLAG_COMMON        0x1000  /* MAP_SHARED sayfası: fork'ta da ortak kalır (yalnızca 64 bitte tutulur) */
#define VMM_FLAG_UNCOUNTED     0x2000  /* sözde: RAM hesabına yazılmaz, dokunulduğunda yer yoksa program ölür (yalnızca 64 bitte) */
#define VMM_FLAG_FILE          0x4000  /* girdi boş, izinleri yazılı: ilk dokunuşta dosyadan gelir (filemap.c; yalnızca 64 bitte) */
/* PRESENT, USER ve LAZY birlikte: fork'tan beri başkasıyla ortak sayfa. Okunur; ilk yazan kendi kopyasını alır */
#define VMM_FLAG_USER           (1 << 2)  /* 1 = User Mode (Ring 3), 0 = Kernel (Ring 0) */
#define VMM_FLAG_WRITETHROUGH   (1 << 3)  /* Write-Through Caching */
#define VMM_FLAG_CACHE_DISABLE  (1 << 4)  /* Cache Disable */
#define VMM_FLAG_ACCESSED       (1 << 5)  /* CPU Okuma/Yazmada 1 yapar */
#define VMM_FLAG_DIRTY          (1 << 6)  /* CPU Yazma işleminde 1 yapar */
#define VMM_PAGE_SIZE           4096      /* 4 KB */

typedef struct page_directory page_directory_t;      /* en üst düzey tablo; içini yalnızca paging.c bilir */

/* Public API Bildirimleri */
void             vmm_init(const boot_info_t *boot_info);
page_directory_t* vmm_get_kernel_page_directory(void);
volatile void*    vmm_map_mmio(uintptr_t phys, uint32_t size);

/* Framebuffer için sayfa bayrağı: PAT varsa write-combining, yoksa 0 */
uint32_t vmm_write_combining_flag(void);
void     vmm_init_cpu(void);          /* sonradan uyanan çekirdek: aynı PAT ayarı */
void             vmm_protect_kernel(void);   /* kod + sabitler salt okunur */
void             vmm_guard_null(void);       /* 0. sayfa haritadan çıkar: NULL erişimi hata verir */

/* Kernel yığınları: yuvanın altı boş bırakılır (koruma),
 * taşan yığın komşu belleği bozamadan hata verir. */
void            *kstack_alloc(void);         /* yığının tabanı | NULL */
void             kstack_free(void *base);
uint32_t         kstack_cached_pages(void);  /* yeniden kullanım için elde tutulan sayfa */
int              kstack_is_guard(uintptr_t addr);

uintptr_t        vmm_get_physical_address(page_directory_t *pdir, uintptr_t virt_addr);

/* ── Mimariye özgü: kernel/arch/<mimari>/paging.c ─────────────────────────── */
page_directory_t *vmm_new_dir(void);                 /* boş dizin | NULL */
page_directory_t *vmm_create_user_dir(void);         /* kernel tablolarını paylaşan dizin | NULL */
void             vmm_free_dir(page_directory_t *pdir);
void             vmm_switch_page_directory(page_directory_t *pdir);
void             vmm_enable_paging(void);
int              vmm_map_page(page_directory_t *pdir, uintptr_t virt_addr, uintptr_t phys_addr, uint32_t flags);
int              vmm_map_ram(page_directory_t *pdir, uintptr_t start, uintptr_t end);   /* birebir, yazılabilir; büyük sayfa kullanabilir */
int              vmm_unmap_page(page_directory_t *pdir, uintptr_t virt_addr);
int              vmm_reserve_page(page_directory_t *pdir, uintptr_t virt_addr, uint32_t flags);   /* çerçevesiz söz: VMM_FLAG_LAZY ya da FILE */
/* Haritalı sayfanın fiziksel adresi ve VMM_FLAG_* bitleri (her düzeyde geçerli olanlar); haritada yoksa ikisi de 0.
 * Söz verilmiş sayfada adres 0, bitlerde PRESENT yerine LAZY vardır */
uintptr_t        vmm_page(page_directory_t *pdir, uintptr_t virt_addr, uint32_t *flags);
arch_dir_entry_t *vmm_dir_entry(page_directory_t *pdir, uintptr_t virt_addr);

/* Sanal adres düzeni (bütün işlemlerde aynı; sayılar arch.h'de):
 *   0 .. VMM_RAM_LIMIT            : RAM, birebir harita (yalnızca kernel)
 *   HEAP_START_VIRT_ADDR ..       : kernel heap'i (kheap.h)
 *   KSTACK_BASE ..                : koruma sayfalı kernel yığınları
 *   VMM_USER_BASE .. VMM_USER_END : kullanıcı programı, heap'i ve yığını
 *   VMM_MMAP_BASE .. VMM_MMAP_END : mmap bölgeleri (32 bitte program alanının içinde)
 *   aygıt belleği                 : birebir (framebuffer, ağ kartı)
 * Kernel her çerçeveye birebir haritadan eriştiği için VMM_RAM_LIMIT'in
 * üstündeki RAM kullanılmaz. */
#define VMM_RAM_LIMIT     ARCH_RAM_LIMIT
#define VMM_USER_BASE     ARCH_USER_BASE    /* program yükleme adresi (user_apps/linker.ld) */
#define VMM_USER_END      ARCH_USER_END
#define VMM_MMAP_BASE     ARCH_MMAP_BASE
#define VMM_MMAP_END      ARCH_MMAP_END
#define KSTACK_BASE       ARCH_KSTACK_BASE
#define KSTACK_SLOT       ARCH_STACK_SLOT
#define KSTACK_MAX        1024u         /* aynı anda en çok görev */
#define KSTACK_KEEP       32u           /* boşta tutulan en çok yığın */
#define KSTACK_END        (KSTACK_BASE + KSTACK_MAX * KSTACK_SLOT)

/* Söz verilen sayfalar (VMM_FLAG_LAZY). Toplamları boş RAM'i aşamaz: bellek yetmezliği
 * programa ayırırken söylenir, dokunurken öldürerek değil. */
#define VMM_USER_RESERVE  64u           /* kernel'in kendi işlerine kalan çerçeve payı */
void             vmm_lazy_count(int n);              /* paging.c: söz verildi (+1) / tutuldu ya da bırakıldı (-1) */
uint32_t         vmm_lazy_pages(void);
int              vmm_has_room(uintptr_t pages);      /* kernel'in payından sonra bu kadar yer var mı; yoksa boştaki dosya önbelleği bırakılır */
uint32_t         vmm_pages_available(void);          /* boş ve kimseye söz verilmemiş çerçeve */
void            *vmm_new_user_frame(void);           /* sıfırlı; söz verilenlere dokunmaz | NULL */
int              vmm_unshare(page_directory_t *pdir, uintptr_t virt_addr);    /* ortak sayfaya yazma: 1: artık yazılır, 0: hakkı yok, -1: RAM bitti */
page_directory_t *vmm_fork_dir(page_directory_t *pdir);                       /* programın kopyası (ARCH_LINUX) | NULL: bellek yok */
int              vmm_fault_in(page_directory_t *pdir, uintptr_t virt_addr);   /* 1: dolduruldu, 0: söz yok, -1: RAM bitti */

/* [addr, addr+len) aralığının tamamı Ring 3'e açık mı (write: yazılabilir mi)?
 * Taşan ve boş (len == 0) aralıklar için 0. Söz verilmiş sayfa
 * geçerlidir: kernel dokununca da dolar. */
int              vmm_user_range_ok(page_directory_t *pdir, uintptr_t addr, uintptr_t len, int write);

/* ── Bölgeler: kernel/mm/region.c ─────────────────────────────────────────── */
struct filemap;
typedef struct {
    uintptr_t start, end;
    uint32_t  kind;                         /* VMM_REGION_* */
    struct filemap *file;                   /* VMM_REGION_FILE: bölgenin tuttuğu pay, yoksa NULL */
    uint64_t  offset;                       /* start'ın dosyadaki yeri */
} vm_region_t;
#define VMM_REGION_KEEP      1u         /* içeriği dosyadan ya da ortak: madvise atamaz */
#define VMM_REGION_UNCOUNTED 2u         /* MAP_NORESERVE: sözleri VMM_FLAG_UNCOUNTED */
#define VMM_REGION_FILE      4u         /* sayfalar dokunuldukça dosyadan gelir (filemap.c) */
#define VMM_REGION_READONLY  8u         /* dosyanın MAP_SHARED eşlemesi: yazma izni verilemez */
typedef struct { vm_region_t *r; uint32_t count, cap; } vm_regions_t;      /* sıfırlanmış hâli boş listedir */
#define VMM_REGIONS_MAX 8192u           /* işlem başına; liste kernel heap'indedir */

/* Aralığın sayfalarını bırakır (paylaşılan pencere yüzeyi dışında) */
void             vmm_user_unmap(page_directory_t *pdir, uintptr_t start, uintptr_t end);
/* Boş aralığın sayfalarını söz verir (sıfırlı çerçeve ilk dokunuşta gelir); hepsi ya da hiçbiri. 0 | -1 (bellek yok) */
int              vmm_user_map(page_directory_t *pdir, uintptr_t start, uintptr_t end, uint32_t flags);

/* [lo, hi): bölgelerin konabileceği yer; prot ve flags: ZX_PROT_*, ZX_MAP_*. Kesmeler kapalı çağrılır. adres | 0 | -errno */
intptr_t         vmm_mmap(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi,
                          uintptr_t addr, uintptr_t len, uint32_t prot, uint32_t flags);
/* Disk dosyasını eşler, okumaz: flags'te MAP_SHARED varsa yalnızca okunur. file'ın payı her durumda çağıranda kalır */
intptr_t         vmm_mmap_file(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len,
                               uint32_t prot, uint32_t flags, struct filemap *file, uint64_t offset);
const vm_region_t *vmm_region_at(const vm_regions_t *g, uintptr_t addr);      /* NULL: ayrılmamış */
/* Paylaşılan bellek dosyasını (shm.h) eşler: çerçeveler dosyanındır, her eşleme pay tutar */
struct vfs_node;
intptr_t         vmm_mmap_shared(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len,
                                 uint32_t prot, uint32_t flags, struct vfs_node *file, uint64_t offset);
int              vmm_munmap(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len);
/* Tek bölgedeki aralığın boyunu değiştirir; yanı doluysa ve may_move ise taşır. Yeni adresi | -errno */
intptr_t         vmm_mremap(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t old, uintptr_t len, int may_move);
int              vmm_mprotect(page_directory_t *pdir, vm_regions_t *g, uintptr_t addr, uintptr_t len, uint32_t prot);
int              vmm_set_access(page_directory_t *pdir, uintptr_t start, uintptr_t end, uint32_t prot);   /* bölge sormaz; sayfa sınırında */
int              vmm_madvise(page_directory_t *pdir, vm_regions_t *g, uintptr_t addr, uintptr_t len, uint32_t advice);
int              vmm_regions_copy(vm_regions_t *to, const vm_regions_t *from);      /* 0 | -1 */
int              vmm_regions_hit(const vm_regions_t *g, uintptr_t start, uintptr_t end);    /* aralıkta bölge var mı */
void             vmm_regions_free(vm_regions_t *g);      /* yalnızca listeyi: sayfalar dizinle gider */

static inline void vmm_flush_tlb_entry(uintptr_t virt_addr) {
    __asm__ __volatile__("invlpg (%0)" : : "r"(virt_addr) : "memory");
}

#endif /* VMM_H */
