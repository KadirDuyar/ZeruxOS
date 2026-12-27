/* =============================================================================
 * ZeruX OS — ACPI: işlemci listesi, bilgisayarı kapatma
 * File: kernel/include/acpi.h
 * =============================================================================
 */
#ifndef ACPI_H
#define ACPI_H

#include <stdint.h>

/* MADT'deki etkin işlemcilerin yerel APIC kimliklerini yazar.
 * Dönüş: işlemci sayısı; ACPI ya da MADT yoksa / bozuksa 0. */
int acpi_find_cpus(uint8_t *apic_ids, int max);

/* Kapatma bilgisini tablolardan okur (sayfalama açıkken, bir kez) */
void acpi_init(void);
void acpi_poweroff(void);                /* bilgi yoksa ya da kapanmadıysa döner */
void acpi_reset(void);

/* DSDT'nin gövdesinden kapalı durumun (S5) kodları. 0 | -1. Kernel testi de çağırır */
int  acpi_parse_s5(const uint8_t *aml, uint32_t len, uint8_t typ[2]);

#endif /* ACPI_H */
