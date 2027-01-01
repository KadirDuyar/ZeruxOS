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
#include "filemap.h"
#include "kheap.h"
#include "shm.h"
#include "zerux/abi.h"
#include <stddef.h>

#define LATER(a, b)   ((a) > (b) ? (a) : (b))
#define EARLIER(a, b) ((a) < (b) ? (a) : (b))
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
    uintptr_t need = pages + pages / (ARCH_TABLE_SPAN / VMM_PAGE_SIZE) + 4;
    return vmm_has_room(need);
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
    if (!(flags & (VMM_FLAG_UNCOUNTED | VMM_FLAG_FILE)) && !affordable((end - start) / VMM_PAGE_SIZE)) return -1;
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

/* Aralıkta erişim açılınca söz verilecek yeni sayfalar */
static uintptr_t fresh_pages(page_directory_t *pdir, uintptr_t start, uintptr_t end) {
    uintptr_t fresh = 0, next;
    for (uintptr_t va = start; va < end; va = next) {
        breathe(va);
        next = skip_empty(pdir, va, end);
        if (next != va) { fresh += (next - va) / VMM_PAGE_SIZE; continue; }
        next = va + VMM_PAGE_SIZE;
        uint32_t flags;
        vmm_page(pdir, va, &flags);
        if (!flags) fresh++;
    }
    return fresh;
}

/* Bölgenin dokunulmamış sayfalarının girdisine eklenen bit */
static uint32_t kind_flag(uint32_t kind) { return kind & VMM_REGION_FILE ? VMM_FLAG_FILE : kind & VMM_REGION_UNCOUNTED ? VMM_FLAG_UNCOUNTED : 0; }

/* Aralığın iznini değiştirir, içerik korunur. extra: kind_flag(). 0 | -1: tabloya yer yok */
static int set_access(page_directory_t *pdir, uintptr_t start, uintptr_t end, uint32_t bits, uint32_t extra) {
    uint32_t flags;
    for (uintptr_t va = start, next; va < end; va = next) {
        breathe(va);
        if (!bits && (next = skip_empty(pdir, va, end)) != va) continue;
        next = va + VMM_PAGE_SIZE;
        uintptr_t phys = vmm_page(pdir, va, &flags);
        int r = 0;
        uint32_t give = bits | (flags & VMM_FLAG_COMMON);
        /* fork'tan ya da dosyadan gelen ortaklık: yazma izni şimdi değil, ilk yazışta kopyayla gelir */
        if (ARCH_LINUX && (bits & VMM_FLAG_WRITABLE) && (flags & VMM_FLAG_PRESENT) && !(flags & VMM_FLAG_COMMON) && pmm_block_shared((void *)phys))
            give = (give & ~(uint32_t)VMM_FLAG_WRITABLE) | VMM_FLAG_LAZY;
        /* Kapatılan dolu sayfa çerçevesini korur: kernel'inki gibi haritalı kalır, program giremez */
        if (flags & VMM_FLAG_PRESENT) r = vmm_map_page(pdir, va, phys, VMM_FLAG_PRESENT | (bits ? give : give | VMM_FLAG_LAZY | VMM_FLAG_NOEXEC));
        else if (bits)                r = vmm_reserve_page(pdir, va, bits | extra);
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

const vm_region_t *vmm_region_at(const vm_regions_t *g, uintptr_t addr) {
    uint32_t i = find(g, addr);
    return i < g->count && g->r[i].start <= addr ? &g->r[i] : NULL;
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

int vmm_regions_copy(vm_regions_t *to, const vm_regions_t *from) {
    *to = (vm_regions_t){ NULL, 0, 0 };
    if (!from->count) return 0;
    to->r = kmalloc(from->cap * sizeof(*to->r));
    if (!to->r) return -1;
    for (uint32_t i = 0; i < from->count; i++) {
        to->r[i] = from->r[i];
        if (to->r[i].file) filemap_ref(to->r[i].file);
    }
    to->count = from->count;
    to->cap = from->cap;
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

/* r'nin [start, end) parçası; dosyadaki pay r'ninkidir */
static vm_region_t piece(const vm_region_t *r, uintptr_t start, uintptr_t end) {
    return (vm_region_t){ start, end, r->kind, r->file, r->offset + (start - r->start) };
}

static void region_cut(vm_regions_t *g, uintptr_t start, uintptr_t end) {
    uint32_t i = find(g, start), j = i, n = 0;
    vm_region_t keep[2];
    while (j < g->count && g->r[j].start < end) j++;
    if (i == j) return;
    if (g->r[i].start < start)  keep[n++] = piece(&g->r[i], g->r[i].start, start);
    if (g->r[j - 1].end > end)  keep[n++] = piece(&g->r[j - 1], end, g->r[j - 1].end);
    for (uint32_t k = 0; k < n; k++) if (keep[k].file) filemap_ref(keep[k].file);
    for (uint32_t k = i; k < j; k++) if (g->r[k].file) filemap_drop(g->r[k].file);
    splice(g, i, j - i, keep, n);
}

/* b, a'nın hemen ardından gelen ve onunla tek bölge olabilecek parça mı? */
static int follows(const vm_region_t *a, const vm_region_t *b) {
    return a->end == b->start && a->kind == b->kind && a->file == b->file && (!a->file || a->offset + (a->end - a->start) == b->offset);
}

/* Aralıkta ne varsa yerine geçer; aynı türden komşularla birleşir. Liste en çok iki büyür. Dosyanın payı alınır */
static void region_set(vm_regions_t *g, vm_region_t all) {
    region_cut(g, all.start, all.end);
    uint32_t i = find(g, all.start), gone = 0;
    if (all.file) filemap_ref(all.file);
    if (i < g->count && follows(&all, &g->r[i])) { all.end = g->r[i].end; gone++; }
    if (i > 0 && follows(&g->r[i - 1], &all)) { i--; all.start = g->r[i].start; all.offset = g->r[i].offset; gone++; }
    for (uint32_t k = 0; all.file && k < gone; k++) filemap_drop(all.file);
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
    for (uint32_t i = 0; i < g->count; i++) if (g->r[i].file) filemap_drop(g->r[i].file);
    if (g->r) kfree(g->r);
    *g = (vm_regions_t){ NULL, 0, 0 };
}

/* ── İşlemler ───────────────────────────────────────────────────────────── */

static int inside(uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len) {
    return addr >= lo && addr < hi && len <= hi - addr;
}

static intptr_t place(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi,
                      uintptr_t addr, uintptr_t len, uint32_t prot, uint32_t flags, filemap_t *file, uint64_t offset) {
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
    uint32_t kind = file ? VMM_REGION_FILE | (flags & ZX_MAP_SHARED ? VMM_REGION_READONLY : 0) : (!(flags & ZX_MAP_ANONYMOUS) || (flags & ZX_MAP_SHARED) ? VMM_REGION_KEEP : 0) | (flags & ZX_MAP_NORESERVE ? VMM_REGION_UNCOUNTED : 0);
    uint32_t extra = kind_flag(kind), i = find(g, addr);
    int known = !file && i < g->count && g->r[i].start <= addr && g->r[i].end >= addr + len && g->r[i].kind == kind;   /* liste değişmez */
    if ((!known && make_room(g, 2) < 0) || (bits && !extra && !affordable(len / VMM_PAGE_SIZE))) return -ZX_ENOMEM;
    vmm_user_unmap(pdir, addr, addr + len);
    if (bits && vmm_user_map(pdir, addr, addr + len, bits | extra) < 0) return -ZX_ENOMEM;   /* tabloya yer kalmadı: eski bölge erişilemez durur */
    if (!known) region_set(g, (vm_region_t){ addr, addr + len, kind, file, offset });
    return (intptr_t)addr;
}

intptr_t vmm_mmap(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi,
                  uintptr_t addr, uintptr_t len, uint32_t prot, uint32_t flags) {
    return place(pdir, g, lo, hi, addr, len, prot, flags, NULL, 0);
}

intptr_t vmm_mmap_file(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t len,
                       uint32_t prot, uint32_t flags, filemap_t *file, uint64_t offset) {
    if (offset & 0xFFFu) return -ZX_EINVAL;
    if ((flags & ZX_MAP_SHARED) && (prot & ZX_PROT_WRITE)) return -ZX_EACCES;
    return place(pdir, g, lo, hi, addr, len, prot, flags, file, offset);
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
        if (ok && vmm_map_page(pdir, (uintptr_t)base + at, frame, VMM_FLAG_PRESENT | VMM_FLAG_COMMON | (bits ? bits : VMM_FLAG_LAZY | VMM_FLAG_NOEXEC)) == 0) continue;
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

/* Dolu ya da söz verilmiş sayfa, izni ve çerçevesiyle yeni yerine geçer. 'to'nun tablosu hazır olmalı */
static void move_page(page_directory_t *pdir, uintptr_t from, uintptr_t to) {
    uint32_t flags;
    uintptr_t phys = vmm_page(pdir, from, &flags);
    if (flags) vmm_unmap_page(pdir, from);
    if (flags & VMM_FLAG_PRESENT) vmm_map_page(pdir, to, phys, flags);
    else if (flags)               vmm_reserve_page(pdir, to, flags);
    else                          vmm_unmap_page(pdir, to);
}

intptr_t vmm_mremap(page_directory_t *pdir, vm_regions_t *g, uintptr_t lo, uintptr_t hi, uintptr_t addr, uintptr_t old, uintptr_t len, int may_move) {
    if ((addr & 0xFFFu) || !old || !len) return -ZX_EINVAL;
    if (old >= hi - lo || len >= hi - lo) return -ZX_ENOMEM;
    old = PAGE_UP(old); len = PAGE_UP(len);
    const vm_region_t *at = vmm_region_at(g, addr);
    if (!at || old > at->end - addr) return -ZX_EFAULT;
    if (len < old) { int r = vmm_munmap(pdir, g, lo, hi, addr + len, old - len); return r < 0 ? r : (intptr_t)addr; }
    if (len == old) return (intptr_t)addr;
    if (at->kind & VMM_REGION_KEEP) return -ZX_ENOMEM;            /* paylaşılan bellek: boyu dosyanınkidir */

    /* Eklenen sayfalar son sayfanın iznini alır. USER|PRESENT|LAZY: ortak sayfa, yazma izni ilk yazışta gelecek */
    vm_region_t was = *at;
    uint32_t last, flags = ZX_MAP_ANONYMOUS | (was.kind & VMM_REGION_UNCOUNTED ? ZX_MAP_NORESERVE : 0) | (was.kind & VMM_REGION_READONLY ? ZX_MAP_SHARED : ZX_MAP_PRIVATE);
    vmm_page(pdir, addr + old - VMM_PAGE_SIZE, &last);
    uint32_t prot = !(last & VMM_FLAG_USER) ? ZX_PROT_NONE : ZX_PROT_READ | (last & VMM_FLAG_NOEXEC ? 0 : ZX_PROT_EXEC) |
                    ((last & VMM_FLAG_WRITABLE) || (last & (VMM_FLAG_PRESENT | VMM_FLAG_LAZY)) == (VMM_FLAG_PRESENT | VMM_FLAG_LAZY) ? ZX_PROT_WRITE : 0);
    uint64_t offset = was.offset + (addr - was.start);
    if (inside(lo, hi, addr, len) && !vmm_regions_hit(g, addr + old, addr + len)) {
        intptr_t r = place(pdir, g, lo, hi, addr + old, len - old, prot, flags | ZX_MAP_FIXED, was.file, offset + old);
        return r < 0 ? r : (intptr_t)addr;
    }
    /* Yeni yer önce bütünüyle söz verilir: tabloları hazır olur, taşırken bellek bitemez */
    if (!may_move || make_room(g, 3) < 0) return -ZX_ENOMEM;
    intptr_t to = place(pdir, g, lo, hi, 0, len, prot ? prot : ZX_PROT_READ, flags, was.file, offset);
    if (to <= 0) return to;
    for (uintptr_t i = 0; i < len; i += VMM_PAGE_SIZE) {
        breathe(i);
        if (i < old)    move_page(pdir, addr + i, (uintptr_t)to + i);
        else if (!prot) vmm_unmap_page(pdir, (uintptr_t)to + i);
    }
    region_cut(g, addr, addr + old);
    return to;
}

int vmm_mprotect(page_directory_t *pdir, vm_regions_t *g, uintptr_t addr, uintptr_t len, uint32_t prot) {
    if ((addr & 0xFFFu) || (prot & ~(uint32_t)ZX_PROT_ALL)) return -ZX_EINVAL;
    if (!len) return 0;
    if (len > ~(uintptr_t)0xFFFu - addr || !covered(g, addr, PAGE_UP(addr + len))) return -ZX_ENOMEM;
    uintptr_t end = PAGE_UP(addr + len), fresh = 0;
    uint32_t bits = page_bits(prot), first = find(g, addr);
    /* Önce hesap: yetmezse hiçbir sayfa değişmez */
    for (uint32_t i = first; bits && i < g->count && g->r[i].start < end; i++) {
        if ((g->r[i].kind & VMM_REGION_READONLY) && (prot & ZX_PROT_WRITE)) return -ZX_EACCES;
        if (!kind_flag(g->r[i].kind)) fresh += fresh_pages(pdir, LATER(g->r[i].start, addr), EARLIER(g->r[i].end, end));
    }
    if (fresh && !affordable(fresh)) return -ZX_ENOMEM;
    for (uint32_t i = first; i < g->count && g->r[i].start < end; i++)
        if (set_access(pdir, LATER(g->r[i].start, addr), EARLIER(g->r[i].end, end), bits, kind_flag(g->r[i].kind)) < 0) return -ZX_ENOMEM;
    return 0;
}

int vmm_set_access(page_directory_t *pdir, uintptr_t start, uintptr_t end, uint32_t prot) {
    if (prot & ~(uint32_t)ZX_PROT_ALL) return -ZX_EINVAL;
    uint32_t bits = page_bits(prot);
    uintptr_t fresh = bits ? fresh_pages(pdir, start, end) : 0;
    return (fresh && !affordable(fresh)) || set_access(pdir, start, end, bits, 0) < 0 ? -ZX_ENOMEM : 0;
}

/* Dolu sayfaları yeniden söze çevirir: izin kalır, çerçeve gider, sonraki dokunuş sıfırı ya da dosyadakini görür */
static void discard(page_directory_t *pdir, uintptr_t start, uintptr_t end, uint32_t extra) {
    for (uintptr_t va = start, next; va < end; va = next) {
        breathe(va);
        next = skip_empty(pdir, va, end);
        if (next != va) continue;
        next = va + VMM_PAGE_SIZE;
        uint32_t flags;
        uintptr_t phys = vmm_page(pdir, va, &flags);
        if (!(flags & VMM_FLAG_PRESENT) || (flags & VMM_FLAG_SHARED)) continue;
        if (flags & VMM_FLAG_LAZY) flags |= VMM_FLAG_WRITABLE;             /* USER ile: fork'tan kalan ortak sayfa */
        int r = flags & VMM_FLAG_USER ? vmm_reserve_page(pdir, va, (flags & (VMM_FLAG_USER | VMM_FLAG_WRITABLE | VMM_FLAG_NOEXEC)) | extra)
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
        if (g->r[i].kind & VMM_REGION_KEEP) continue;
        discard(pdir, LATER(g->r[i].start, addr), EARLIER(g->r[i].end, end), kind_flag(g->r[i].kind));
    }
    return 0;
}
