/* =============================================================================
 * ZeruX OS — Physical Memory Manager (PMM / Bitmap Allocator) Implementasyonu
 * File: kernel/mm/pmm.c
 * =============================================================================
 *
 * Bu dosya E820 bellek haritasına dayanarak fiziksel RAM'i 4 KB'lık bloklar
 * halinde yöneten Bitmap tabanlı PMM sürücüsüdür.
 * =============================================================================
 */

#include "filemap.h"
#include "klog.h"
#include "cpu.h"
#include "pmm.h"
#include "vmm.h"
#include "serial.h"
#include <stddef.h>

/* Linker script sembolü — Kernel kod ve veri segmentlerinin bittiği adres */
extern uint8_t _kernel_end[];

static uint32_t *g_pmm_bitmap        = NULL;
static uint32_t  g_total_blocks      = 0;
static uint32_t  g_used_blocks       = 0;
static uint32_t  g_bitmap_size_words = 0;

/* İki bölge: aygıtların erişebildiği ilk 4 GB (0) ve üstü (1). Tek sayfalar önce üstten verilir,
 * alt bölge DMA'ya kalsın. g_hint: bölgede bundan önceki bitmap kelimeleri tamamen dolu */
#define LOW_BLOCKS 0x100000u
static uint32_t  g_hint[2] = { 0, LOW_BLOCKS / 32 };
static bool      g_high_ready = false;
static uint16_t *g_extra;                /* çerçevenin birden fazla sahibi varsa fazlası; tek sahiplide 0 */

/* =============================================================================
 * BITMAP DİZİSİ YARDIMCI MAKROLARI
 * =============================================================================
 */
static inline void pmm_bit_set(uint32_t bit) {
    g_pmm_bitmap[bit / 32] |= (1U << (bit % 32));
}

static inline void pmm_bit_unset(uint32_t bit) {
    g_pmm_bitmap[bit / 32] &= ~(1U << (bit % 32));
}

static inline int pmm_bit_test(uint32_t bit) {
    return (g_pmm_bitmap[bit / 32] & (1U << (bit % 32))) != 0;
}

/* [base, base+length) aralığını serbest bırakır ya da korumaya alır. Yarım kalan
 * sayfalar hep dolu sayılır: serbest bırakırken içe, korurken dışa yuvarlanır. */
static void pmm_mark_range(uint64_t base, uint64_t length, bool used) {
    uint64_t limit = (uint64_t)g_total_blocks * PMM_PAGE_SIZE;
    uint64_t end = base + length;
    if (end < base || end > limit) end = limit;
    if (base >= end) return;

    uint32_t round = PMM_PAGE_SIZE - 1;
    uint32_t first = (uint32_t)((base + (used ? 0 : round)) / PMM_PAGE_SIZE);
    uint32_t last  = (uint32_t)((end  + (used ? round : 0)) / PMM_PAGE_SIZE);
    for (uint32_t b = first; b < last && b < g_total_blocks; b++) {
        if ((pmm_bit_test(b) != 0) == used) continue;
        if (used) { pmm_bit_set(b);   g_used_blocks++; }
        else      { pmm_bit_unset(b); g_used_blocks--; }
    }
}

/* =============================================================================
 * pmm_init() — PMM Sürücüsünü Başlat
 * =============================================================================
 */
void pmm_init(const boot_info_t *boot_info) {

    if (!boot_info || boot_info->magic != BOOT_INFO_MAGIC) {
        kerr("mem", "PMM: invalid boot_info, physical allocator disabled");
        return;
    }

    const e820_entry_t *map = (const e820_entry_t*)(uintptr_t)boot_info->e820_addr;
    uint64_t max_mem_addr = 0;

    /* 1. En yüksek SADECE KULLANILABİLİR (Usable RAM / ACPI) fiziksel bellek adresini bul */
    for (uint32_t i = 0; i < boot_info->e820_count; i++) {
        if (map[i].type == E820_TYPE_USABLE || map[i].type == E820_TYPE_ACPI_RECLAIM) {
            uint64_t entry_end = map[i].base_addr + map[i].length;
            if (entry_end > max_mem_addr) {
                max_mem_addr = entry_end;
            }
        }
    }

    /* Kernel her çerçeveye birebir haritadan erişir; o harita burada biter (vmm.h) */
    if (max_mem_addr > VMM_RAM_LIMIT) {
        kwarn("mem", "only the first %u MB of physical memory is used (top of RAM: %u MB)",
              (uint32_t)(VMM_RAM_LIMIT >> 20), (uint32_t)(max_mem_addr >> 20));
        max_mem_addr = VMM_RAM_LIMIT;
    }

    /* 2. Toplam 4 KB'lık sayfa bloğu ve bitmap boyutunu hesapla */
    g_total_blocks = (uint32_t)(max_mem_addr / PMM_PAGE_SIZE);
    g_bitmap_size_words = (g_total_blocks + 31) / 32;

    /* 3. Bitmap dizisini Kernel sonrasına (_kernel_end) yerleştir */
    g_pmm_bitmap = (uint32_t*)_kernel_end;
    uint32_t bitmap_bytes = g_bitmap_size_words * 4;
    uintptr_t bitmap_end_addr = (uintptr_t)_kernel_end + bitmap_bytes;

    /* 4. Başlangıçta TÜM belleği DOLU (1) olarak işaretle */
    for (uint32_t i = 0; i < g_bitmap_size_words; i++) {
        g_pmm_bitmap[i] = 0xFFFFFFFF;
    }
    g_used_blocks = g_total_blocks;

    /* 5. E820 haritasında "Usable RAM" (Type 1) olan alanları SERBEST (0) yap */
    for (uint32_t i = 0; i < boot_info->e820_count; i++) {
        if (map[i].type == E820_TYPE_USABLE) {
            pmm_mark_range(map[i].base_addr, map[i].length, false);
        }
    }
    /* Bazı BIOS'lar üst üste binen bölgeler bildirir: ayrılmış olan kazanır */
    for (uint32_t i = 0; i < boot_info->e820_count; i++) {
        if (map[i].type != E820_TYPE_USABLE) pmm_mark_range(map[i].base_addr, map[i].length, true);
    }

    /* 6. KRİTİK KORUMA: Düşük bellek (0x0 - 0x100000) alanını DOLU olarak kitle */
    pmm_mark_range(0x0, 0x100000, true);

    /* 7. KRİTİK KORUMA: Kernel kod/veri alanını ve Bitmap'in kendisini DOLU olarak kitle */
    pmm_mark_range(0x100000, bitmap_end_addr - 0x100000, true);

    uint32_t total_mb = (uint32_t)(max_mem_addr / (1024 * 1024));
    uint32_t free_blocks = pmm_get_free_blocks();
    uint32_t free_mb = (free_blocks * 4) / 1024;

    kdbg("mem", "PMM: %u frames, bitmap %p (%u KB), top %u MB",
         g_total_blocks, (void*)g_pmm_bitmap, (bitmap_bytes + 1023) / 1024, total_mb);
    kinfo("mem", "PMM: %u MB free (%u pages), %u pages reserved", free_mb, free_blocks, g_used_blocks);
    (void)bitmap_end_addr;
}

/* =============================================================================
 * pmm_alloc_block() — 1 Adet 4 KB Fiziksel Sayfa Tahsis Et
 * =============================================================================
 */
static void* take_one(int zone) {
    uint32_t end = zone == 0 && g_total_blocks > LOW_BLOCKS ? LOW_BLOCKS / 32 : g_bitmap_size_words;
    for (uint32_t w = g_hint[zone]; w < end; w++) {
        if (g_pmm_bitmap[w] == 0xFFFFFFFF) continue;
        for (uint32_t b = w * 32; b < w * 32 + 32 && b < g_total_blocks; b++) {
            if (pmm_bit_test(b)) continue;
            pmm_bit_set(b);
            g_used_blocks++;
            g_hint[zone] = w;
            return (void*)((uintptr_t)b * PMM_PAGE_SIZE);
        }
    }
    g_hint[zone] = end > g_hint[zone] ? end : g_hint[zone];      /* bölge dolu: bırakılan sayfa geri çeker */
    return NULL;
}

static void* pmm_alloc_block_nl(void) {
    void *p = g_high_ready ? take_one(1) : NULL;
    return p ? p : take_one(0);
}

void pmm_enable_high(void) {
    g_high_ready = true;
    uint32_t n = (g_total_blocks * (uint32_t)sizeof(*g_extra) + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    g_extra = pmm_alloc_blocks(n);
    for (uint32_t i = 0; g_extra && i < g_total_blocks; i++) g_extra[i] = 0;
    if (!g_extra) kerr("mem", "PMM: no room for the sharing counters, shared memory is off");
}

int pmm_ref_block(void *phys_addr) {
    uint32_t block = (uint32_t)((uintptr_t)phys_addr / PMM_PAGE_SIZE), fl = irq_save();
    int ok = g_extra && block < g_total_blocks && pmm_bit_test(block) && g_extra[block] < 0xFFFFu;
    if (ok) g_extra[block]++;
    irq_restore(fl);
    return ok ? 0 : -1;
}

int pmm_block_shared(const void *phys_addr) {
    uint32_t block = (uint32_t)((uintptr_t)phys_addr / PMM_PAGE_SIZE);
    return g_extra && block < g_total_blocks && g_extra[block] > 0;
}

void* pmm_alloc_block(void) {
    uint32_t fl = irq_save();
    void* r = pmm_alloc_block_nl();
    if (!r && filemap_reclaim()) r = pmm_alloc_block_nl();
    irq_restore(fl);
    return r;
}

/* =============================================================================
 * pmm_free_block() — Fiziksel Sayfayı Serbest Bırak
 * =============================================================================
 */
static void pmm_free_block_nl(void *phys_addr) {
    uint32_t block = (uint32_t)((uintptr_t)phys_addr / PMM_PAGE_SIZE);

    /* İlk 1 MB hiç dağıtılmaz; boş bir sayfanın yeniden bırakılması ise sahiplik
     * hatasıdır: sayfa bu arada başkasına verilmiş olsaydı onun elinden alınırdı. */
    if (block < 0x100000u / PMM_PAGE_SIZE || block >= g_total_blocks || !pmm_bit_test(block)) {
        if (phys_addr) kerr("mem", "pmm_free(%p) ignored: page is not allocated", phys_addr);
        return;
    }
    if (g_extra && g_extra[block]) { g_extra[block]--; return; }         /* başka sahibi var */
    pmm_bit_unset(block);
    if (g_used_blocks > 0) g_used_blocks--;
    int zone = block >= LOW_BLOCKS;
    if (block / 32 < g_hint[zone]) g_hint[zone] = block / 32;
}

void pmm_free_block(void *phys_addr) {
    uint32_t fl = irq_save();
    pmm_free_block_nl(phys_addr);
    irq_restore(fl);
}

/* =============================================================================
 * pmm_alloc_blocks() — Ardışık `count` Adet 4 KB Sayfa Tahsis Et
 * =============================================================================
 */
static void* take_run(uint32_t count, uint32_t from, uint32_t to) {
    uint32_t run = 0;
    if (to > g_total_blocks) to = g_total_blocks;
    for (uint32_t b = from; count && b < to; b++) {
        run = pmm_bit_test(b) ? 0 : run + 1;
        if (run < count) continue;
        uint32_t start = b + 1 - count;
        for (uint32_t i = 0; i < count; i++) pmm_bit_set(start + i);
        g_used_blocks += count;
        return (void*)((uintptr_t)start * PMM_PAGE_SIZE);
    }
    return NULL;
}

void* pmm_alloc_dma(uint32_t count) {
    uint32_t fl = irq_save();
    void* r = take_run(count, g_hint[0] * 32, LOW_BLOCKS);
    if (!r && filemap_reclaim()) r = take_run(count, 0, LOW_BLOCKS);
    irq_restore(fl);
    return r;
}

void* pmm_alloc_blocks(uint32_t count) {
    uint32_t fl = irq_save();
    void* r = g_high_ready ? take_run(count, g_hint[1] * 32, g_total_blocks) : NULL;
    if (!r) r = take_run(count, g_hint[0] * 32, LOW_BLOCKS);
    if (!r && filemap_reclaim()) {               /* boştaki dosya önbelleği araya girmiş olabilir */
        if (g_high_ready) r = take_run(count, g_hint[1] * 32, g_total_blocks);
        if (!r) r = take_run(count, g_hint[0] * 32, LOW_BLOCKS);
    }
    irq_restore(fl);
    return r;
}

/* =============================================================================
 * pmm_free_blocks() — Ardışık `count` Sayfayı Serbest Bırak
 * =============================================================================
 */
void pmm_free_blocks(void *phys_addr, uint32_t count) {
    uint32_t start_block = (uint32_t)((uintptr_t)phys_addr / PMM_PAGE_SIZE);
    for (uint32_t i = 0; i < count; i++) {
        pmm_free_block((void*)((uintptr_t)(start_block + i) * PMM_PAGE_SIZE));
    }
}

uint32_t pmm_get_total_blocks(void) { return g_total_blocks; }
uint32_t pmm_get_free_blocks(void)  { return g_total_blocks - g_used_blocks; }
