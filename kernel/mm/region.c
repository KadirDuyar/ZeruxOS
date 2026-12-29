/* =============================================================================
 * ZeruX OS — Programın bellek bölgeleri: mmap, munmap, mprotect, madvise
 * File: kernel/mm/region.c
 * =============================================================================
 * Bölge listesi hangi adres aralıklarının ayrıldığını ve içeriğin atılıp atılamayacağını
 * tutar; sayfanın izni sayfa tablosundadır. Erişilebilen sayfanın girdisi ya bir çerçeve ya da sözdür
 * (VMM_FLAG_LAZY). Erişilemeyen (ZX_PROT_NONE) sayfaya dokunulmamışsa hiç girdisi
 * yoktur: 16 GB'lık boş ayırma ne RAM ne de tablo harcar.
 * =============================================================================
 */
#include "vmm.h"
#include "pmm.h"
#include "cpu.h"
#include "kheap.h"
#include "shm.h"
#include "zerux/abi.h"
#include <stddef.h>

#define PAGE_UP(a) (((a) + 0xFFFu) & ~(uintptr_t)0xFFFu)

/* 256 KB'ta bir: GB'larca bellek isteyen program sistemi dondurmasın */
static void breathe(uintptr_t va) { if ((va & 0x3FFFFu) == 0) cpu_irq_window(); }

/* va'nın tablosu yoksa boş alanın sonu, varsa va: boş alan sayfa sayfa dolaşılmaz */
static uintptr_t skip_empty(page_directory_t *pdir, uintptr_t va, uintptr_t end) {
    const arch_dir_entry_t *d = vmm_dir_entry(pdir, va);
    if (d && (*d & VMM_FLAG_PRESENT)) return va;
    uintptr_t span = d ? ARCH_TABLE_SPAN : ARCH_DIR_SPAN, next = (va & ~(span - 1)) + span;
    return next < end ? next : end;
}

/* Bu kadar yeni söz (ve tabloları) boş RAM'e sığıyor mu? */
static int affordable(uintptr_t pages) {
    return pages + pages / (ARCH_TABLE_SPAN / VMM_PAGE_SIZE) + 4 + VMM_USER_RESERVE <= vmm_pages_available();
}

/* ── Sayfalar ───────────────────────────────────────────────────────────── */

void vmm_user_unmap(page_directory_t *pdir, uintptr_t start, uintptr_t end) {
    for (uintptr_t va = start, next; va < end; va = next) {
        breathe(va);
        next = skip_empty(pdir, va, end);
        if (next != va) continue;
        next = va + VMM_PAGE_SIZE;
        uint32_t flags;
        uintptr_t phys = vmm_page(pdir, va, &flags);
        if (!(flags & (VMM_FLAG_USER | VMM_FLAG_LAZY)) || (flags & VMM_FLAG_SHARED)) continue;   /* boş ya da paylaşılan pencere yüzeyi */
        vmm_unmap_page(pdir, va);
        if (flags & VMM_FLAG_PRESENT) pmm_free_block((void *)phys);
    }
}

int vmm_user_map(page_directory_t *pdir, uintptr_t start, uintptr_t end, uint32_t flags) {
    if (!affordable((end - start) / VMM_PAGE_SIZE)) return -1;
    for (uintptr_t va = start; va < end; va += VMM_PAGE_SIZE) {
        breathe(va);
        if (vmm_reserve_page(pdir, va, flags) == 0) continue;
        vmm_user_unmap(pdir, start, va);
        return -1;
    }
    return 0;
}

/* ZX_PROT_* -> sayfa bitleri; 0: erişilemez. Yazılabilen ya da çalıştırılabilen sayfa okunur da */
static uint32_t page_bits(uint32_t prot) {
    if (!prot) return 0;
    return VMM_FLAG_USER | (prot & ZX_PROT_WRITE ? VMM_FLAG_WRITABLE : 0) | (prot & ZX_PROT_EXEC ? 0 : VMM_FLAG_NOEXEC);
}

/* Aralığın iznini değiştirir, içerik korunur. 0 | -1: bellek yok (hiçbir sayfa değişmedi) */
static int set_access(page_directory_t *pdir, uintptr_t start, uintptr_t end, uint32_t bits) {
    uintptr_t fresh = 0, next;
    uint32_t flags;
    for (uintptr_t va = start; bits && va < end; va = next) {
        breathe(va);
        next = skip_empty(pdir, va, end);
        if (next != va) { fresh += (next - va) / VMM_PAGE_SIZE; continue; }
        next = va + VMM_PAGE_SIZE;
        vmm_page(pdir, va, &flags);
        if (!flags) fresh++;
    }
    if (fresh && !affordable(fresh)) return -1;

    for (uintptr_t va = start; va < end; va = next) {
        breathe(va);
        if (!bits && (next = skip_empty(pdir, va, end)) != va) continue;
        next = va + VMM_PAGE_SIZE;
        uintptr_t phys = vmm_page(pdir, va, &flags);
        int r = 0;
        /* Kapatılan dolu sayfa çerçevesini korur: kernel'inki gibi haritalı kalır, program giremez */
        if (flags & VMM_FLAG_PRESENT) r = vmm_map_page(pdir, va, phys, VMM_FLAG_PRESENT | (bits ? bits : VMM_FLAG_LAZY | VMM_FLAG_NOEXEC));
        else if (bits)                r = vmm_reserve_page(pdir, va, bits);
        else if (flags)               r = vmm_unmap_page(pdir, va);
        if (r < 0) return -1;
    }
    return 0;
}

/* ── Bölge listesi: başlangıca göre sıralı, değen aralıklar yalnızca türü farklıysa ayrı ── */

/* Sonu 'at'ten büyük olan ilk bölgenin sırası */
static uint32_t find(const vm_regions_t *g, uintptr_t at) {
    uint32_t lo = 0, hi = g->count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g->r[mid].end > at) hi = mid; else lo = mid + 1;
    }
    return lo;
}

int vmm_regions_hit(const vm_regions_t *g, uintptr_t start, uintptr_t end) {
    uint32_t i = find(g, start);
    return i < g->count && g->r[i].start < end;
}

/* Aralığın tamamı ayrılmış mı? */
static int covered(const vm_regions_t *g, uintptr_t start, uintptr_t end) {
    for (uint32_t i = find(g, start); i < g->count && g->r[i].start <= start; i++) {
        if (g->r[i].end >= end) return 1;
        start = g->r[i].end;
    }
    return 0;
}

/* Liste en çok 'more' büyüyecek: yer önceden ayrılır, sayfalara dokunulduktan sonra hata çıkmaz */
static int make_room(vm_regions_t *g, uint32_t more) {
    if (g->count + more <= g->cap) return 0;
    uint32_t cap = g->cap ? g->cap * 2 : 8;
    vm_region_t *r = cap > VMM_REGIONS_MAX ? NULL : kmalloc(cap * sizeof(*r));
    if (!r) return -1;
    for (uint32_t i = 0; i < g->count; i++) r[i] = g->r[i];
    if (g->r) kfree(g->r);
    g->r = r;
    g->cap = cap;
    return 0;
}

/* [i, i+gone) bölgelerinin yerine n tane koyar */
static void splice(vm_regions_t *g, uint32_t i, uint32_t gone, const vm_region_t *put, uint32_t n) {
    uint32_t tail = g->count - i - gone;
    if (n < gone) for (uint32_t k = 0; k < tail; k++) g->r[i + n + k] = g->r[i + gone + k];
    if (n > gone) for (uint32_t k = tail; k-- > 0; )  g->r[i + n + k] = g->r[i + gone + k];
    for (uint32_t k = 0; k < n; k++) g->r[i + k] = put[k];
    g->count = i + n + tail;
}

static void region_cut(vm_regions_t *g, uintptr_t start, uintptr_t end) {
    uint32_t i = find(g, start), j = i, n = 0;
    vm_region_t keep[2];
    while (j < g->count && g->r[j].start < end) j++;
    if (i == j) return;
    if (g->r[i].start < start)  keep[n++] = (vm_region_t){ g->r[i].start, start, g->r[i].keep };
    if (g->r[j - 1].end > end)  keep[n++] = (vm_region_t){ end, g->r[j - 1].end, g->r[j - 1].keep };
    splice(g, i, j - i, keep, n);
}

/* Aralıkta ne varsa yerine geçer; aynı türden komşularla birleşir. Liste en çok iki büyür */
static void region_set(vm_regions_t *g, uintptr_t start, uintptr_t end, uint32_t keep) {
    region_cut(g, start, end);
    uint32_t i = find(g, start), gone = 0;
    vm_region_t all = { start, end, keep };
    if (i < g->count && g->r[i].start == end && g->r[i].keep == keep) { all.end = g->r[i].end; gone++; }
    if (i > 0 && g->r[i - 1].end == start && g->r[i - 1].keep == keep) { all.start = g->r[--i].start; gone++; }
    splice(g, i, gone, &all, 1);
}

/* En üstteki yeterli boşluk | 0 */
static uintptr_t find_gap(const vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t len) {
    for (uint32_t i = g->count; i-- > 0 && g->r[i].end > lo; ) {
        if (g->r[i].end <= hi && hi - g->r[i].end >= len) return hi - len;
        if (g->r[i].start < hi) hi = g->r[i].start;
    }
    return hi > lo && hi - lo >= len ? hi - len : 0;
}

void vmm_regions_free(vm_regions_t *g) {
    if (g->r) kfree(g->r);
    *g = (vm_regions_t){ NULL, 0, 0 };
}

/* ── İşlemler ───────────────────────────────────────────────────────────── */

static int inside(uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len) {
    return addr >= lo && addr < hi && len <= hi - addr;
}

intptr_t vmm_mmap(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi,
                  uintptr_t addr, uintptr_t len, uint32_t prot, uint32_t flags) {
    int fixed = (flags & (ZX_MAP_FIXED | ZX_MAP_FIXED_NOREPLACE)) != 0;
    if (!len || (prot & ~(uint32_t)ZX_PROT_ALL)) return -ZX_EINVAL;
    if (len >= hi - lo) return -ZX_ENOMEM;
    len = PAGE_UP(len);
    if (fixed) {
        if ((addr & 0xFFFu) || !inside(lo, hi, addr, len)) return -ZX_EINVAL;
        if ((flags & ZX_MAP_FIXED_NOREPLACE) && vmm_regions_hit(g, addr, addr + len)) return -ZX_EEXIST;
    } else {
        addr &= ~(uintptr_t)0xFFFu;                      /* öneri: boşsa orası */
        if (!inside(lo, hi, addr, len) || vmm_regions_hit(g, addr, addr + len)) addr = find_gap(g, lo, hi, len);
        if (!addr) return -ZX_ENOMEM;
    }
    uint32_t bits = page_bits(prot);
    /* Eskisi silinmeden önce bakılır: yetmezse üzerine yazılacak bölge yerinde kalır */
    uint32_t keep = !(flags & ZX_MAP_ANONYMOUS) || (flags & ZX_MAP_SHARED), i = find(g, addr);
    int known = i < g->count && g->r[i].start <= addr && g->r[i].end >= addr + len && g->r[i].keep == keep;   /* liste değişmez */
    if ((!known && make_room(g, 2) < 0) || (bits && !affordable(len / VMM_PAGE_SIZE))) return -ZX_ENOMEM;
    vmm_user_unmap(pdir, addr, addr + len);
    if (bits && vmm_user_map(pdir, addr, addr + len, bits) < 0) return -ZX_ENOMEM;   /* tabloya yer kalmadı: eski bölge erişilemez durur */
    if (!known) region_set(g, addr, addr + len, keep);
    return (intptr_t)addr;
}

intptr_t vmm_mmap_shared(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len,
                         uint32_t prot, uint32_t flags, vfs_node_t *file, uint64_t offset) {
    uint64_t size = PAGE_UP((uint64_t)file->length);
    if (!len || (offset & 0xFFFu) || (prot & ~(uint32_t)ZX_PROT_ALL) || offset >= size || len > size - offset) return -ZX_EINVAL;
    len = PAGE_UP(len);
    uint32_t first = (uint32_t)(offset / VMM_PAGE_SIZE), bits = page_bits(prot);
    /* Çerçeveler önce ayrılır: RAM yetmezse üzerine yazılacak bölge yerinde kalır */
    for (uintptr_t at = 0; at < len; at += VMM_PAGE_SIZE) {
        breathe(at);
        if (!shm_frame(file, first + (uint32_t)(at / VMM_PAGE_SIZE))) return -ZX_ENOMEM;
    }
    intptr_t base = vmm_mmap(pdir, g, lo, hi, addr, len, ZX_PROT_NONE, flags);
    if (base <= 0) return base;
    for (uintptr_t at = 0; at < len; at += VMM_PAGE_SIZE) {
        breathe(at);
        uintptr_t frame = shm_frame(file, first + (uint32_t)(at / VMM_PAGE_SIZE));      /* bu arada küçülmüş olabilir */
        int ok = frame && pmm_ref_block((void *)frame) == 0;
        if (ok && vmm_map_page(pdir, (uintptr_t)base + at, frame, VMM_FLAG_PRESENT | (bits ? bits : VMM_FLAG_LAZY | VMM_FLAG_NOEXEC)) == 0) continue;
        if (ok) pmm_free_block((void *)frame);
        vmm_munmap(pdir, g, lo, hi, (uintptr_t)base, len);
        return -ZX_ENOMEM;
    }
    return base;
}

int vmm_munmap(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len) {
    if (!len || (addr & 0xFFFu) || !inside(lo, hi, addr, len)) return -ZX_EINVAL;
    uintptr_t end = PAGE_UP(addr + len);
    /* Liste yalnızca bir bölgenin ortası silinirken büyür; doluyken de geri verilebilmeli */
    uint32_t i = find(g, addr);
    if (i < g->count && g->r[i].start < addr && g->r[i].end > end && make_room(g, 1) < 0) return -ZX_ENOMEM;
    vmm_user_unmap(pdir, addr, end);
    region_cut(g, addr, end);
    return 0;
}

int vmm_mprotect(page_directory_t *pdir, vm_regions_t *g, uintptr_t addr, uintptr_t len, uint32_t prot) {
    if ((addr & 0xFFFu) || (prot & ~(uint32_t)ZX_PROT_ALL)) return -ZX_EINVAL;
    if (!len) return 0;
    if (len > ~(uintptr_t)0xFFFu - addr || !covered(g, addr, PAGE_UP(addr + len))) return -ZX_ENOMEM;
    return set_access(pdir, addr, PAGE_UP(addr + len), page_bits(prot)) < 0 ? -ZX_ENOMEM : 0;
}

/* Dolu sayfaları yeniden söze çevirir: izin kalır, çerçeve gider, sonraki dokunuş sıfır görür */
static void discard(page_directory_t *pdir, uintptr_t start, uintptr_t end) {
    for (uintptr_t va = start, next; va < end; va = next) {
        breathe(va);
        next = skip_empty(pdir, va, end);
        if (next != va) continue;
        next = va + VMM_PAGE_SIZE;
        uint32_t flags;
        uintptr_t phys = vmm_page(pdir, va, &flags);
        if (!(flags & VMM_FLAG_PRESENT) || (flags & VMM_FLAG_SHARED)) continue;
        int r = flags & VMM_FLAG_USER ? vmm_reserve_page(pdir, va, flags & (VMM_FLAG_USER | VMM_FLAG_WRITABLE | VMM_FLAG_NOEXEC))
                                      : vmm_unmap_page(pdir, va);        /* erişimi kapalı sayfa: söz de gerekmez */
        if (r == 0) pmm_free_block((void *)phys);
    }
}

int vmm_madvise(page_directory_t *pdir, vm_regions_t *g, uintptr_t addr, uintptr_t len, uint32_t advice) {
    if (addr & 0xFFFu) return -ZX_EINVAL;
    switch (advice) {
        case ZX_MADV_NORMAL: case ZX_MADV_RANDOM: case ZX_MADV_SEQUENTIAL: case ZX_MADV_WILLNEED: case ZX_MADV_DONTNEED: case ZX_MADV_FREE:
        case ZX_MADV_HUGEPAGE: case ZX_MADV_NOHUGEPAGE: case ZX_MADV_DONTDUMP: case ZX_MADV_DODUMP: break;
        default: return -ZX_EINVAL;
    }
    if (!len) return 0;
    if (len > ~(uintptr_t)0xFFFu - addr) return -ZX_ENOMEM;
    uintptr_t end = PAGE_UP(addr + len);
    if (!covered(g, addr, end)) return -ZX_ENOMEM;
    if (advice != ZX_MADV_DONTNEED && advice != ZX_MADV_FREE) return 0;     /* yalnızca ipucu */
    for (uint32_t i = find(g, addr); i < g->count && g->r[i].start < end; i++) {      /* liste mm_lock ile sabittir */
        if (g->r[i].keep) continue;
        discard(pdir, g->r[i].start > addr ? g->r[i].start : addr, g->r[i].end < end ? g->r[i].end : end);
    }
    return 0;
}
