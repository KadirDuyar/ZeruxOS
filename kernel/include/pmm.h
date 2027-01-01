/* =============================================================================
 * ZeruX OS — Physical Memory Manager (PMM / Bitmap Allocator) Header
 * File: kernel/include/pmm.h
 * =============================================================================
 *
 * PMM, sistemdeki fiziksel RAM'i 4 KB'lık sayfalara (Page Frames) böler.
 * Bitmapsel veri yapısı (Bitmap) ile hangi fiziksel sayfanın boş (0) veya
 * dolu (1) olduğunu takip eder ve sayfa düzeyinde tahsis (`pmm_alloc_block`)
 * ile serbest bırakma (`pmm_free_block`) hizmeti sunar.
 * =============================================================================
 */

#ifndef PMM_H
#define PMM_H

#include <stdint.h>
#include "boot_info.h"

#define PMM_PAGE_SIZE      4096
#define PMM_BLOCKS_PER_BYTE 8

/* Public API Bildirimleri */
void     pmm_init(const boot_info_t *boot_info);
void*    pmm_alloc_block(void);
void     pmm_free_block(void *phys_addr);    /* çerçevenin bir sahibini düşer; sonuncusuysa çerçeve boşalır */
int      pmm_ref_block(void *phys_addr);     /* bir sahip daha: 0 | -1 (65.535 sahip var ya da ayrılmamış) */
int      pmm_block_shared(const void *phys_addr);     /* birden çok sahibi var mı */
void*    pmm_alloc_blocks(uint32_t count);
void*    pmm_alloc_dma(uint32_t count);     /* ardışık ve 4 GB'ın altında: aygıtlar 32 bit adres kullanır */
void     pmm_enable_high(void);             /* birebir harita hazır: 4 GB'ın üstü dağıtılabilir, sahip sayaçları kurulur */
void     pmm_free_blocks(void *phys_addr, uint32_t count);

/* Aygıtın kullanacağı 32 bit adres: DMA tamponları pmm_alloc_dma'dan gelir ya da kernel'in kendi verisidir */
static inline uint32_t dma_addr(const volatile void *p) { return (uint32_t)(uintptr_t)p; }

uint32_t pmm_get_total_blocks(void);
uint32_t pmm_get_free_blocks(void);

#endif /* PMM_H */
