/* =============================================================================
 * ZeruX OS — Sayfa tabloları: dört düzey, 64 bit girdiler
 * File: kernel/arch/x86_64/paging.c
 * =============================================================================
 * Program, RAM haritası, heap ve kernel yığınları en üst tablonun ayrı girdilerindedir
 * (arch.h). Kullanıcı dizini kernel'in girdilerini kopyalar, programınki kendinindir.
 */
#include "vmm.h"
#include "cpu.h"
#include "klog.h"
#include "pmm.h"
#include "smp.h"
#include <stddef.h>

typedef struct { uint64_t e[512]; } table_t;
struct page_directory { arch_dir_entry_t e[512]; };
_Static_assert(sizeof(page_directory_t) == sizeof(table_t), "dizin de bir tablodur");

#define ADDR(x)    ((x) & 0x000FFFFFFFFFF000ull)
#define TABLE(x)   ((table_t *)ADDR(x))
#define INDEX(v, level) (((uint64_t)(v) >> (12 + 9 * (level))) & 511)        /* 3: en üst düzey, 0: sayfa */
#define NX_BIT     (1ull << 63)
#define UNCOUNTED_BIT (1ull << 53)                                           /* VMM_FLAG_UNCOUNTED */
#define FILE_BIT   (1ull << 54)                                              /* VMM_FLAG_FILE: yalnızca PRESENT olmayan girdide */
#define COMMON_BIT (1ull << 52)                                              /* VMM_FLAG_COMMON: işlemcinin bakmadığı bitlerden */
#define BIG_BIT    0x80ull                                                   /* dizin girdisi 2 MB'lık sayfadır */
#define BIG_SIZE   0x200000ull
#define SLOT(v)    ((v) >> 39)
_Static_assert(SLOT(VMM_RAM_LIMIT - 1) < SLOT(VMM_USER_BASE) && SLOT(VMM_USER_END - 1) < SLOT(VMM_MMAP_BASE) && SLOT(VMM_MMAP_END - 1) < SLOT(1ull << 47), "adres duzeni");

static int has_nx(void) {
    static int s_has = -1;
    if (s_has < 0) {
        uint32_t lo, hi;
        __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));  /* EFER.NXE: start_asm.asm açar */
        s_has = (lo >> 11) & 1;
    }
    return s_has;
}

static table_t *new_table(const table_t *from) {
    table_t *t = pmm_alloc_block();
    for (int i = 0; t && i < 512; i++) t->e[i] = from ? from->e[i] : 0;
    return t;
}

page_directory_t *vmm_new_dir(void) { return (page_directory_t *)new_table(NULL); }

/* 2 MB'lık sayfayı aynı izinli 512 sayfaya böler */
static int split(uint64_t *e, uintptr_t virt) {
    table_t *t = new_table(NULL);
    if (!t) return -1;
    uint64_t base = ADDR(*e) & ~(BIG_SIZE - 1), flags = (*e & (0xFFFull | NX_BIT)) & ~BIG_BIT;
    for (uint64_t i = 0; i < 512; i++) t->e[i] = (base + i * VMM_PAGE_SIZE) | flags;
    *e = (uintptr_t)t | VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE;
    vmm_flush_tlb_entry(virt);
    return 0;
}

/* virt'in 'last' düzeyindeki girdisi; yol eksikse create ile tamamlanır. Kullanıcı sayfası
 * kernel'in ortak tablosuna konamaz (bütün işlemleri etkilerdi): NULL */
static uint64_t *walk(page_directory_t *pdir, uintptr_t virt, int last, int create, int user) {
    table_t *t = (table_t *)pdir, *k = (table_t *)vmm_get_kernel_page_directory();
    for (int level = 3; level > last; level--) {
        uint64_t *e = &t->e[INDEX(virt, level)], ke = k ? k->e[INDEX(virt, level)] : 0;
        if (!(*e & VMM_FLAG_PRESENT)) {
            table_t *n = create ? new_table(NULL) : NULL;
            if (!n) return NULL;
            *e = (uintptr_t)n | VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE;
        } else if (user && (ke & VMM_FLAG_PRESENT) && ADDR(ke) == ADDR(*e)) return NULL;
        if (level == 1 && (*e & BIG_BIT) && split(e, virt) < 0) return NULL;
        if (user) *e |= VMM_FLAG_USER;
        t = TABLE(*e);
        k = ke & VMM_FLAG_PRESENT ? TABLE(ke) : NULL;
    }
    return &t->e[INDEX(virt, last)];
}

arch_dir_entry_t *vmm_dir_entry(page_directory_t *pdir, uintptr_t virt_addr) { return walk(pdir, virt_addr, 1, 0, 0); }

void vmm_switch_page_directory(page_directory_t *pdir) {
    if (pdir) __asm__ volatile ("mov %0, %%cr3" : : "r"(pdir) : "memory");
}

/* Sayfalama zaten açıktır (start_asm.asm). WP: salt okunur sayfaya kernel de yazamaz */
void vmm_enable_paging(void) {
    uint64_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("mov %0, %%cr0" : : "r"(cr0 | 0x10000u) : "memory");
}

static int is_lazy(uint64_t e) { return (e & (VMM_FLAG_LAZY | VMM_FLAG_PRESENT)) == VMM_FLAG_LAZY; }
static int is_counted(uint64_t e) { return is_lazy(e) && !(e & UNCOUNTED_BIT); }

/* Sayfa girdisini yazar; eski girdi bir sözse sayıdan düşer */
static void set_leaf(const page_directory_t *pdir, uint64_t *e, uintptr_t virt, uint64_t value) {
    uint64_t old = *e;
    if (is_counted(*e)) vmm_lazy_count(-1);
    if (is_counted(value)) vmm_lazy_count(1);
    *e = value;
    vmm_flush_tlb_entry(virt);
    if (old & VMM_FLAG_PRESENT) smp_recall_space(pdir);      /* öteki çekirdeklerin TLB'si */
}

int vmm_reserve_page(page_directory_t *pdir, uintptr_t virt_addr, uint32_t flags) {
    uint64_t *e = pdir ? walk(pdir, virt_addr, 0, 1, (flags & VMM_FLAG_USER) != 0) : NULL;
    if (!e) return -1;
    set_leaf(pdir, e, virt_addr, (flags & 0xFFFu & ~(uint32_t)(VMM_FLAG_PRESENT | VMM_FLAG_LAZY)) |
             (flags & VMM_FLAG_FILE ? FILE_BIT : VMM_FLAG_LAZY | (flags & VMM_FLAG_UNCOUNTED ? UNCOUNTED_BIT : 0)));
    return 0;
}

int vmm_map_page(page_directory_t *pdir, uintptr_t virt_addr, uintptr_t phys_addr, uint32_t flags) {
    uint64_t *e = pdir ? walk(pdir, virt_addr, 0, 1, (flags & VMM_FLAG_USER) != 0) : NULL;
    if (!e) return -1;
    set_leaf(pdir, e, virt_addr, ADDR(phys_addr) | (flags & 0xFFFu) | VMM_FLAG_PRESENT |
             ((flags & VMM_FLAG_NOEXEC) && has_nx() ? NX_BIT : 0) | (flags & VMM_FLAG_COMMON ? COMMON_BIT : 0));
    return 0;
}

/* Kernel'in kodu ve 0. sayfa sonradan ayrı ayrı korunur (vmm.c): ilk 16 MB küçük sayfayla */
int vmm_map_ram(page_directory_t *pdir, uintptr_t start, uintptr_t end) {
    extern uint8_t _kernel_ro_end[];                                         /* linker.ld */
    for (uintptr_t a = start; a < end; ) {
        uint64_t nx = has_nx() ? NX_BIT : 0;
        if (a >= 0x1000000u && a % BIG_SIZE == 0 && end - a >= BIG_SIZE) {
            uint64_t *e = walk(pdir, a, 1, 1, 0);
            if (!e) return -1;
            if (!(*e & VMM_FLAG_PRESENT)) {
                *e = a | VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | BIG_BIT | nx;
                a += BIG_SIZE;
                continue;
            }
        }
        if (vmm_map_page(pdir, a, a, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | (a < (uintptr_t)_kernel_ro_end ? 0 : VMM_FLAG_NOEXEC)) < 0) return -1;
        a += VMM_PAGE_SIZE;
    }
    return 0;
}

int vmm_unmap_page(page_directory_t *pdir, uintptr_t virt_addr) {
    uint64_t *e = pdir ? walk(pdir, virt_addr, 0, 0, 0) : NULL;
    if (!e) return -1;
    set_leaf(pdir, e, virt_addr, 0);
    return 0;
}

uintptr_t vmm_page(page_directory_t *pdir, uintptr_t virt_addr, uint32_t *flags) {
    const table_t *t = (const table_t *)pdir;
    uint64_t every = VMM_FLAG_USER | VMM_FLAG_WRITABLE, e = 0;               /* her düzeyde açıksa geçerli olan izinler */
    *flags = 0;
    for (int level = 3; level >= 0; level--) {
        e = t->e[INDEX(virt_addr, level)];
        if (!(e & VMM_FLAG_PRESENT)) {
            if (level == 0 && e)
                *flags = (uint32_t)((e & 0xFFFu & ~(uint64_t)(VMM_FLAG_USER | VMM_FLAG_WRITABLE)) | (every & e)) | (e & UNCOUNTED_BIT ? VMM_FLAG_UNCOUNTED : 0) |
                         (e & FILE_BIT ? VMM_FLAG_FILE : 0);
            return 0;
        }
        every &= e;
        if (level == 1 && (e & BIG_BIT)) {
            e += virt_addr & (BIG_SIZE - VMM_PAGE_SIZE);
            break;
        }
        t = TABLE(e);
    }
    *flags = (uint32_t)((e & 0xFFFu & ~(uint64_t)(VMM_FLAG_USER | VMM_FLAG_WRITABLE)) | every) | (e & COMMON_BIT ? VMM_FLAG_COMMON : 0);
    return ADDR(e);
}

page_directory_t *vmm_create_user_dir(void) {
    table_t *top = new_table((const table_t *)vmm_get_kernel_page_directory());
    if (!top) kwarn("mem", "out of memory: new page directory");
    return (page_directory_t *)top;
}

/* Tabloyu ve yalnızca bu dizine ait alt tablolarla sayfaları bırakır; k: kernel'in aynı yerdeki tablosu */
static void free_table(table_t *t, const table_t *k, int level) {
    for (int i = 0; i < 512; i++) {
        uint64_t e = t->e[i], ke = k ? k->e[i] : 0;
        if (level == 0 && is_counted(e)) vmm_lazy_count(-1);
        if (!(e & VMM_FLAG_PRESENT)) continue;
        if (level == 0) {
            if ((e & (VMM_FLAG_USER | VMM_FLAG_LAZY)) && !(e & VMM_FLAG_SHARED)) pmm_free_block(TABLE(e));
            continue;
        }
        if ((ke & VMM_FLAG_PRESENT) && ADDR(ke) == ADDR(e)) continue;        /* kernel'in: dokunma */
        free_table(TABLE(e), ke & VMM_FLAG_PRESENT ? TABLE(ke) : NULL, level - 1);
    }
    pmm_free_block(t);
}

void vmm_free_dir(page_directory_t *pdir) {
    page_directory_t *k = vmm_get_kernel_page_directory();
    if (pdir && pmm_block_shared(pdir)) { pmm_free_block(pdir); return; }    /* ödünç alınmış (task_clone): yalnızca pay düşer */
    if (pdir && pdir != k) free_table((table_t *)pdir, (const table_t *)k, 3);
}

/* ── fork ─────────────────────────────────────────────────────────────────
 * Çerçeveler kopyalanmaz: iki dizin de aynı çerçeveyi gösterir, yazılabilen sayfa ikisinde de
 * "ilk yazışta kopya" olur (vmm_unshare). Söz verilen sayfa çocuğa da söz verilir ve sayılır. */
static int fork_table(table_t *to, table_t *from, const table_t *k, int level) {
    for (int i = 0; i < 512; i++) {
        uint64_t *e = &from->e[i], ke = k ? k->e[i] : 0;
        if (level == 0) {
            if (is_lazy(*e)) {
                if (is_counted(*e) && vmm_pages_available() <= VMM_USER_RESERVE) return -1;
                if (is_counted(*e)) vmm_lazy_count(1);
                to->e[i] = *e;
            }
            if (!(*e & VMM_FLAG_PRESENT) && (*e & FILE_BIT)) to->e[i] = *e;
            if (!(*e & VMM_FLAG_PRESENT) || !(*e & (VMM_FLAG_USER | VMM_FLAG_LAZY)) || (*e & VMM_FLAG_SHARED)) continue;
            if (pmm_ref_block(TABLE(*e)) < 0) return -1;
            if ((*e & VMM_FLAG_WRITABLE) && !(*e & COMMON_BIT)) *e = (*e & ~(uint64_t)VMM_FLAG_WRITABLE) | VMM_FLAG_LAZY;
            to->e[i] = *e;
            continue;
        }
        if (!(*e & VMM_FLAG_PRESENT) || ((ke & VMM_FLAG_PRESENT) && ADDR(ke) == ADDR(*e))) continue;       /* boş ya da kernel'in */
        table_t *n = new_table(NULL);
        if (!n) return -1;
        to->e[i] = (uintptr_t)n | (*e & 0xFFFu);
        if (fork_table(n, TABLE(*e), ke & VMM_FLAG_PRESENT ? TABLE(ke) : NULL, level - 1) < 0) return -1;
    }
    return 0;
}

page_directory_t *vmm_fork_dir(page_directory_t *pdir) {
    page_directory_t *k = vmm_get_kernel_page_directory(), *n = vmm_create_user_dir();
    if (!n) return NULL;
    smp_recall_space(pdir);                                  /* öteki çekirdekler eski yazma iznini tutmasın */
    int r = fork_table((table_t *)n, (table_t *)pdir, (const table_t *)k, 3);
    cpu_flush_tlb();
    if (r == 0) return n;
    vmm_free_dir(n);
    return NULL;
}
