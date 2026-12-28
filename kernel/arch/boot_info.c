/* =============================================================================
 * ZeruX OS — BIOS E820 Memory Map Parser Implementasyonu
 * File: kernel/arch/boot_info.c
 * =============================================================================
 *
 * Bootloader tarafından Real Mode'da (INT 15h, AX=E820h) toplanan ve 0x7E00 /
 * 0x8000 adreslerinde bırakılan fiziksel bellek haritasını okur, doğrular ve
 * seri porta dökümünü çıkarır (Adım 2.0 doğrulaması).
 * =============================================================================
 */

#include "klog.h"
#include "boot_info.h"
#include "serial.h"
#include <stddef.h>

static const boot_info_t *g_boot_info = NULL;
static uint64_t g_total_usable_ram     = 0;

static const char *e820_type_to_string(uint32_t type) {
    switch (type) {
        case E820_TYPE_USABLE:       return "Usable RAM";
        case E820_TYPE_RESERVED:     return "Reserved";
        case E820_TYPE_ACPI_RECLAIM: return "ACPI Reclaimable";
        case E820_TYPE_ACPI_NVS:     return "ACPI NVS";
        case E820_TYPE_BAD:          return "Bad Memory";
        default:                     return "Unknown / Reserved";
    }
}

/* =============================================================================
 * boot_info_init() — E820 Bellek Haritasını Çözümle ve Logla
 * =============================================================================
 */
void boot_info_init(boot_info_t *info) {
    g_total_usable_ram = 0;

    if (!info || info->magic != BOOT_INFO_MAGIC) {
        kerr("mem", "no BIOS E820 memory map (boot_info magic 0x%x)", info ? info->magic : 0);
        return;
    }

    g_boot_info = info;
    e820_entry_t *map = (e820_entry_t*)(uintptr_t)info->e820_addr;


    for (uint32_t i = 0; i < info->e820_count; i++) {
        uint32_t base_low  = (uint32_t)(map[i].base_addr & 0xFFFFFFFF);
        uint32_t base_high = (uint32_t)(map[i].base_addr >> 32);
        uint32_t size_kb   = (uint32_t)(map[i].length >> 10);

        if (map[i].type == E820_TYPE_USABLE) {
            g_total_usable_ram += map[i].length;
        }

        kdbg("mem", "e820[%u] base=0x%x%x len=%u KB %s", i, base_high, base_low, size_kb,
             e820_type_to_string(map[i].type));
    }

    uint32_t total_mb = (uint32_t)(g_total_usable_ram / (1024 * 1024));
    uint32_t total_kb = (uint32_t)(g_total_usable_ram / 1024);

    kinfo("mem", "RAM: %u MB usable (%u E820 regions)", total_mb, info->e820_count);
    (void)total_kb;
}

/* =============================================================================
 * boot_info_get() — Boot Info Struct Pointer'ını Döner
 * =============================================================================
 */
const boot_info_t* boot_info_get(void) {
    return g_boot_info;
}

/* =============================================================================
 * boot_info_get_total_usable_ram() — Toplam Kullanılabilir RAM (Byte)
 * =============================================================================
 */
uint64_t boot_info_get_total_usable_ram(void) {
    return g_total_usable_ram;
}
