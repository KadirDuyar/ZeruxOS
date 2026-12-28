/* =============================================================================
 * ZeruX OS — ACPI tabloları: RSDP -> RSDT -> MADT (işlemciler), FADT + DSDT (kapatma)
 * File: kernel/arch/acpi.c
 * =============================================================================
 * Tablolar RAM'in tepesindedir; 1 GB'lık birebir haritanın dışında ya da kernel
 * heap'i / kullanıcı adresleriyle çakışan bir yerde olabilir. Bu yüzden her tablo
 * sabit bir pencereye bağlanarak okunur. BIOS verisine güvenilmez: uzunluk ve
 * sağlama toplamı denetlenmeden içeriğe bakılmaz.
 */
#include "acpi.h"
#include "klog.h"
#include "ports.h"
#include "vmm.h"
#include <stddef.h>

#define WIN_BASE   0xFF800000u          /* BIOS flash bölgesi: hiçbir sürücü bağlamaz */
#define WIN_PAGES  128u                 /* DSDT yüzlerce KB olabilir */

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
    return (const uint8_t *)(uintptr_t)(WIN_BASE + off);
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
        const rsdp_t *r = (const rsdp_t *)(uintptr_t)a;
        if (same(r->signature, "RSD PTR ", 8) && sum_ok((const uint8_t *)r, sizeof(*r))) return r->rsdt;
    }
    return 0;
}

static uint32_t find_rsdt(void) {
    volatile uint32_t bda = 0x40Eu;                           /* EBDA'nın segmenti */
    uint32_t ebda = (uint32_t)*(const volatile uint16_t *)(uintptr_t)bda << 4, rsdt = 0;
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

/* RSDT'de adı verilen tablo; pencerede kalır, işi bitince window_unmap() */
static const sdt_header_t *table_find(const char *sig) {
    uint32_t rsdt_phys = find_rsdt();
    if (!rsdt_phys) return NULL;
    /* Pencere tek tabloluktur: her adımda RSDT yeniden bağlanır */
    for (uint32_t i = 0; ; i++) {
        const sdt_header_t *rsdt = table_map(rsdt_phys, "RSDT");
        if (!rsdt) { kwarn("acpi", "RSDT is invalid"); return NULL; }
        if (i >= (rsdt->length - sizeof(*rsdt)) / 4) return NULL;
        uint32_t entry = ((const uint32_t *)((const uint8_t *)rsdt + sizeof(*rsdt)))[i];
        const sdt_header_t *t = table_map(entry, sig);
        if (t) return t;
    }
}

int acpi_find_cpus(uint8_t *apic_ids, int max) {
    const sdt_header_t *madt = table_find("APIC");
    int n = madt ? madt_read(madt, apic_ids, max) : 0;
    if (!madt) kinfo("smp", "no ACPI processor table");
    window_unmap();
    return n;
}

/* ── Kapatma ve yeniden başlatma ────────────────────────────────────────── */

#define FADT_DSDT       40
#define FADT_SMI_CMD    48
#define FADT_ENABLE     52
#define FADT_PM1A_EVT   56
#define FADT_PM1B_EVT   60
#define FADT_PM1A_CNT   64
#define FADT_PM1B_CNT   68
#define FADT_FLAGS      112
#define FADT_RESET_REG  116              /* alan türü, 3 bayt, 64 bit adres */
#define FADT_RESET_VAL  128
#define FLAG_RESET      (1u << 10)

#define PM1_SCI_EN      0x0001u
#define PM1_SLP_TYP(t)  ((uint32_t)(t) << 10)
#define PM1_SLP_EN      0x2000u

static struct {
    uint16_t evt[2], cnt[2], smi, reset_port;
    uint8_t  typ[2], enable, reset_value;
    int      ready;
} g_pm;

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* AML'deki küçük tamsayı. Okunan bayt sayısı | 0 (tanınmadı) */
static uint32_t aml_int(const uint8_t *p, const uint8_t *end, uint8_t *v) {
    if (p < end && *p <= 1) { *v = *p; return 1; }               /* ZeroOp, OneOp */
    if (p + 1 < end && *p == 0x0A) { *v = p[1]; return 2; }      /* BytePrefix */
    return 0;
}

int acpi_parse_s5(const uint8_t *aml, uint32_t len, uint8_t typ[2]) {
    for (uint32_t i = 1; i + 8 < len; i++) {
        /* Name (_S5_, Package () { SLP_TYPa, SLP_TYPb, ... }) */
        if (!same((const char *)aml + i, "_S5_", 4)) continue;
        if (aml[i - 1] != 0x08 && !(i > 1 && aml[i - 1] == '\\' && aml[i - 2] == 0x08)) continue;
        const uint8_t *p = aml + i + 4, *end = aml + len;
        if (*p++ != 0x12) continue;
        p += 1 + (*p >> 6);                                      /* paket boyu: 1-4 bayt */
        if (p >= end || *p++ < 1) continue;                      /* eleman sayısı */
        uint32_t n = aml_int(p, end, &typ[0]);
        if (!n || typ[0] > 7) continue;
        if (!aml_int(p + n, end, &typ[1]) || typ[1] > 7) typ[1] = typ[0];
        return 0;
    }
    return -1;
}

void acpi_init(void) {
    const uint8_t *f = (const uint8_t *)table_find("FACP");
    if (!f || ((const sdt_header_t *)f)->length < FADT_FLAGS + 4) { window_unmap(); kinfo("acpi", "no power management table"); return; }
    uint32_t dsdt = rd32(f + FADT_DSDT);
    g_pm.smi    = (uint16_t)rd32(f + FADT_SMI_CMD);
    g_pm.enable = f[FADT_ENABLE];
    g_pm.evt[0] = (uint16_t)rd32(f + FADT_PM1A_EVT);
    g_pm.evt[1] = (uint16_t)rd32(f + FADT_PM1B_EVT);
    g_pm.cnt[0] = (uint16_t)rd32(f + FADT_PM1A_CNT);
    g_pm.cnt[1] = (uint16_t)rd32(f + FADT_PM1B_CNT);
    if (((const sdt_header_t *)f)->length > FADT_RESET_VAL && (rd32(f + FADT_FLAGS) & FLAG_RESET) && f[FADT_RESET_REG] == 1) {
        g_pm.reset_port  = (uint16_t)rd32(f + FADT_RESET_REG + 4);
        g_pm.reset_value = f[FADT_RESET_VAL];
    }
    const sdt_header_t *d = table_map(dsdt, "DSDT");
    int s5 = d ? acpi_parse_s5((const uint8_t *)d + sizeof(*d), d->length - sizeof(*d), g_pm.typ) : -1;
    window_unmap();
    g_pm.ready = g_pm.cnt[0] && s5 == 0;
    if (g_pm.ready) kinfo("acpi", "power off: port 0x%x, type %u", g_pm.cnt[0], g_pm.typ[0]);
    else            kwarn("acpi", "power off is not available (port 0x%x, %s)", g_pm.cnt[0], !d ? "DSDT is not readable" : "no _S5_");
}

static void wait_ms(uint32_t ms) { for (uint32_t us = 0; us < ms * 1000; us++) inb(0x80); }

void acpi_poweroff(void) {
    if (!g_pm.ready) return;
    if (!(inw(g_pm.cnt[0]) & PM1_SCI_EN) && g_pm.smi && g_pm.enable) {       /* BIOS güç yönetimini bize bıraksın */
        outb(g_pm.smi, g_pm.enable);
        for (int i = 0; i < 3000 && !(inw(g_pm.cnt[0]) & PM1_SCI_EN); i++) wait_ms(1);
    }
    for (int i = 0; i < 2; i++) if (g_pm.evt[i]) outw(g_pm.evt[i], 0xFFFF);   /* bekleyen uyandırma olayları */
    uint32_t v[2];
    for (int i = 0; i < 2; i++) {
        if (!g_pm.cnt[i]) continue;
        v[i] = (inw(g_pm.cnt[i]) & ~(PM1_SLP_TYP(7) | PM1_SLP_EN)) | PM1_SLP_TYP(g_pm.typ[i]);
        outw(g_pm.cnt[i], (uint16_t)v[i]);
    }
    for (int i = 0; i < 2; i++) if (g_pm.cnt[i]) outw(g_pm.cnt[i], (uint16_t)(v[i] | PM1_SLP_EN));
    wait_ms(1000);
}

void acpi_reset(void) {
    if (!g_pm.reset_port) return;
    outb(g_pm.reset_port, g_pm.reset_value);
    wait_ms(100);
}
