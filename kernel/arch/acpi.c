/* =============================================================================
 * ZeruX OS — ACPI tabloları: RSDP -> RSDT -> MADT
 * File: kernel/arch/acpi.c
 * =============================================================================
 * Tablolar RAM'in tepesindedir; 1 GB'lık birebir haritanın dışında ya da kernel
 * heap'i / kullanıcı adresleriyle çakışan bir yerde olabilir. Bu yüzden her tablo
 * sabit bir pencereye bağlanarak okunur. BIOS verisine güvenilmez: uzunluk ve
 * sağlama toplamı denetlenmeden içeriğe bakılmaz.
 */
#include "acpi.h"
#include "klog.h"
#include "vmm.h"
#include <stddef.h>

#define WIN_BASE   0xFF800000u          /* BIOS flash bölgesi: hiçbir sürücü bağlamaz */
#define WIN_PAGES  8u

typedef struct {
    char     signature[4];
    uint32_t length;
    uint8_t  revision, checksum;
    char     oem_id[6], oem_table[8];
    uint32_t oem_revision, creator_id, creator_revision;
} __attribute__((packed)) sdt_header_t;                       /* 36 bayt */

typedef struct {
    char     signature[8];              /* "RSD PTR " */
    uint8_t  checksum;
    char     oem_id[6];
    uint8_t  revision;
    uint32_t rsdt;
} __attribute__((packed)) rsdp_t;                             /* 20 bayt */

static int sum_ok(const uint8_t *p, uint32_t len) {
    uint8_t s = 0;
    for (uint32_t i = 0; i < len; i++) s = (uint8_t)(s + p[i]);
    return s == 0;
}

static int same(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static const uint8_t *window_map(uint32_t phys, uint32_t len) {
    uint32_t off = phys & 0xFFFu, pages = (off + len + 0xFFFu) >> 12;
    if (len > WIN_PAGES * VMM_PAGE_SIZE || pages > WIN_PAGES) return NULL;
    for (uint32_t i = 0; i < pages; i++) {
        if (vmm_map_page(vmm_get_kernel_page_directory(), WIN_BASE + i * VMM_PAGE_SIZE,
                         (phys & ~0xFFFu) + i * VMM_PAGE_SIZE, VMM_FLAG_PRESENT) < 0) return NULL;
    }
    return (const uint8_t *)(WIN_BASE + off);
}

static void window_unmap(void) {
    for (uint32_t i = 0; i < WIN_PAGES; i++)
        vmm_unmap_page(vmm_get_kernel_page_directory(), WIN_BASE + i * VMM_PAGE_SIZE);
}

/* Tabloyu pencereye bağlar; önceki tablonun işaretçisi geçersiz olur */
static const sdt_header_t *table_map(uint32_t phys, const char *sig) {
    const sdt_header_t *h = (const sdt_header_t *)window_map(phys, sizeof(*h));
    if (!h || !same(h->signature, sig, 4)) return NULL;
    uint32_t len = h->length;
    if (len < sizeof(*h)) return NULL;
    h = (const sdt_header_t *)window_map(phys, len);
    return h && sum_ok((const uint8_t *)h, len) ? h : NULL;
}

static uint32_t rsdp_scan(uint32_t from, uint32_t to) {
    for (uint32_t a = from; a + sizeof(rsdp_t) <= to; a += 16) {
        const rsdp_t *r = (const rsdp_t *)a;
        if (same(r->signature, "RSD PTR ", 8) && sum_ok((const uint8_t *)r, sizeof(*r))) return r->rsdt;
    }
    return 0;
}

static uint32_t find_rsdt(void) {
    volatile uint32_t bda = 0x40Eu;                           /* EBDA'nın segmenti */
    uint32_t ebda = (uint32_t)*(const volatile uint16_t *)bda << 4, rsdt = 0;
    if (ebda >= 0x80000u && ebda < 0xA0000u) rsdt = rsdp_scan(ebda, ebda + 1024);
    return rsdt ? rsdt : rsdp_scan(0xE0000u, 0x100000u);
}

static int madt_read(const sdt_header_t *madt, uint8_t *ids, int max) {
    const uint8_t *p = (const uint8_t *)madt + sizeof(*madt) + 8;   /* LAPIC adresi, bayraklar */
    const uint8_t *end = (const uint8_t *)madt + madt->length;
    int n = 0;
    while (p + 2 <= end && p[1] >= 2 && p + p[1] <= end) {
        /* Tür 0: işlemci — [2] ACPI kimliği, [3] APIC kimliği, [4] bit 0 = etkin */
        if (p[0] == 0 && p[1] >= 8 && (p[4] & 1u)) {
            if (n < max) ids[n++] = p[3];
            else kwarn("smp", "more than %d CPUs, the rest is ignored", max);
        }
        p += p[1];
    }
    return n;
}

int acpi_find_cpus(uint8_t *apic_ids, int max) {
    uint32_t rsdt_phys = find_rsdt();
    int n = 0;
    if (!rsdt_phys) { kinfo("smp", "no ACPI tables"); return 0; }

    /* Pencere tek tabloluktur: her adımda RSDT yeniden bağlanır */
    for (uint32_t i = 0; n == 0; i++) {
        const sdt_header_t *rsdt = table_map(rsdt_phys, "RSDT");
        if (!rsdt) { kwarn("smp", "ACPI RSDT is invalid"); break; }
        if (i >= (rsdt->length - sizeof(*rsdt)) / 4) break;
        uint32_t entry = ((const uint32_t *)((const uint8_t *)rsdt + sizeof(*rsdt)))[i];
        const sdt_header_t *madt = table_map(entry, "APIC");
        if (madt) n = madt_read(madt, apic_ids, max);
    }
    window_unmap();
    return n;
}
