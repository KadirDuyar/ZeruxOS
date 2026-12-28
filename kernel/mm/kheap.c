/* =============================================================================
 * ZeruX OS — Kernel Heap Allocator (kmalloc / kfree) Implementasyonu
 * File: kernel/mm/kheap.c
 * =============================================================================
 *
 * Bu dosya çekirdek içi dinamik bellek tahsisini (kmalloc / kfree) gerçekleştiren
 * Free-List tabanlı Heap Allocator sürücüsüdür.
 * =============================================================================
 */

#include "klog.h"
#include "kheap.h"
#include "vmm.h"
#include "pmm.h"
#include "serial.h"
#include "cpu.h"
#include <stddef.h>

/* Heap, RAM haritası ile kernel yığınlarının arasında kalmalı (düzen: vmm.h) */
_Static_assert(HEAP_START_VIRT_ADDR >= VMM_RAM_LIMIT &&
               HEAP_START_VIRT_ADDR + HEAP_INITIAL_SIZE_BYTES <= KSTACK_BASE, "kernel heap yeri");

static heap_header_t *g_heap_start    = NULL;
static uint32_t       g_heap_total_size = 0;
static uint32_t       g_heap_used_size  = 0;

/* =============================================================================
 * kheap_init() — Kernel Heap Sürücüsünü Başlat
 * =============================================================================
 */
void kheap_init(const boot_info_t *boot_info) {
    (void)boot_info;


    /* 1. Heap için ilk 128 KB (32 sayfa) sanal bellek alanını PMM ve VMM ile map et */
    for (uintptr_t addr = HEAP_START_VIRT_ADDR;
         addr < HEAP_START_VIRT_ADDR + HEAP_INITIAL_SIZE_BYTES;
         addr += VMM_PAGE_SIZE)
    {
        void *phys_page = pmm_alloc_block();
        if (!phys_page) {
            kerr("mem", "heap: no physical frame available");
            return;
        }
        vmm_map_page(vmm_get_kernel_page_directory(), addr, (uintptr_t)phys_page,
                     VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NOEXEC);   /* USER yok: Ring 3 kernel heap'ine erişemez */
    }

    /* 2. Kök Heap Header düğümünü oluştur */
    g_heap_start = (heap_header_t*)HEAP_START_VIRT_ADDR;
    g_heap_start->magic   = HEAP_MAGIC;
    g_heap_start->size    = HEAP_INITIAL_SIZE_BYTES - sizeof(heap_header_t);
    g_heap_start->is_free = 1;
    g_heap_start->next    = NULL;
    g_heap_start->prev    = NULL;

    g_heap_total_size = HEAP_INITIAL_SIZE_BYTES;
    g_heap_used_size  = sizeof(heap_header_t);

    kinfo("mem", "kernel heap: %u MB at %p", HEAP_INITIAL_SIZE_BYTES / (1024 * 1024), (void*)HEAP_START_VIRT_ADDR);
}

/* =============================================================================
 * kmalloc() — Dinamik Bellek Tahsis Et
 * =============================================================================
 */
static void* kmalloc_nl(size_t size) {
    if (size == 0) return NULL;

    /* Bayt hizalama: 8 bayt katlarına yuvarla */
    size = (size + 7U) & ~7U;

    heap_header_t *curr = g_heap_start;
    while (curr != NULL) {
        if (curr->magic != HEAP_MAGIC) {
            kerr("mem", "heap corrupted: bad header at %p", curr);
            return NULL;
        }

        if (curr->is_free && curr->size >= size) {
            /* Bloğu bölme (Splitting) şartı: kalan alan bir header + 16 byte veriden büyükse */
            if (curr->size >= size + sizeof(heap_header_t) + 16U) {
                heap_header_t *next_block = (heap_header_t*)((uint8_t*)curr + sizeof(heap_header_t) + size);
                next_block->magic   = HEAP_MAGIC;
                next_block->size    = (uint32_t)(curr->size - size - sizeof(heap_header_t));
                next_block->is_free = 1;
                next_block->next    = curr->next;
                next_block->prev    = curr;

                if (curr->next) {
                    curr->next->prev = next_block;
                }
                curr->next = next_block;
                curr->size = (uint32_t)size;
                g_heap_used_size += sizeof(heap_header_t);
            }

            curr->is_free = 0;
            g_heap_used_size += curr->size;

            return (void*)((uint8_t*)curr + sizeof(heap_header_t));
        }

        curr = curr->next;
    }

    kwarn("mem", "kmalloc(%u) failed: heap exhausted (%u KB used)", size, g_heap_used_size / 1024);
    return NULL;
}

void* kmalloc(size_t size) {
    uint32_t fl = irq_save();
    void* r = kmalloc_nl(size);
    irq_restore(fl);
    return r;
}

/* =============================================================================
 * kzalloc() — Bellek Tahsis Et ve Sıfırla
 * =============================================================================
 */
void* kzalloc(size_t size) {
    void *ptr = kmalloc(size);
    if (ptr) {
        uint8_t *b = (uint8_t*)ptr;
        for (size_t i = 0; i < size; i++) {
            b[i] = 0;
        }
    }
    return ptr;
}

/* =============================================================================
 * kfree() — Tahsis Edilen Belleği Serbest Bırak ve Komşularla Birleştir (Coalescing)
 * =============================================================================
 */
static void kfree_nl(void *ptr) {
    if (!ptr) return;

    heap_header_t *header = (heap_header_t*)((uint8_t*)ptr - sizeof(heap_header_t));
    if (header->magic != HEAP_MAGIC) {
        kerr("mem", "kfree(%p): bad magic 0x%x (double free or overflow)", ptr, header->magic);
        return;
    }

    if (header->is_free) {
        kerr("mem", "kfree(%p): double free ignored", ptr);
        return;
    }

    header->is_free = 1;
    if (g_heap_used_size >= header->size) {
        g_heap_used_size -= header->size;
    }

    /* Coalescing (Sağ Komşu Birleştirme) */
    if (header->next && header->next->is_free) {
        header->size += sizeof(heap_header_t) + header->next->size;
        header->next = header->next->next;
        if (header->next) {
            header->next->prev = header;
        }
        if (g_heap_used_size >= sizeof(heap_header_t)) {
            g_heap_used_size -= sizeof(heap_header_t);
        }
    }

    /* Coalescing (Sol Komşu Birleştirme) */
    if (header->prev && header->prev->is_free) {
        header->prev->size += sizeof(heap_header_t) + header->size;
        header->prev->next = header->next;
        if (header->next) {
            header->next->prev = header->prev;
        }
        if (g_heap_used_size >= sizeof(heap_header_t)) {
            g_heap_used_size -= sizeof(heap_header_t);
        }
    }
}

void kfree(void *ptr) {
    uint32_t fl = irq_save();
    kfree_nl(ptr);
    irq_restore(fl);
}

uint32_t kheap_get_total_size(void) { return g_heap_total_size; }
uint32_t kheap_get_used_size(void)  { return g_heap_used_size; }
