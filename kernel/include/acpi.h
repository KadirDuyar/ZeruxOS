/* =============================================================================
 * ZeruX OS — ACPI tabloları (yalnızca işlemci listesi)
 * File: kernel/include/acpi.h
 * =============================================================================
 */
#ifndef ACPI_H
#define ACPI_H

#include <stdint.h>

/* MADT'deki etkin işlemcilerin yerel APIC kimliklerini yazar.
 * Dönüş: işlemci sayısı; ACPI ya da MADT yoksa / bozuksa 0. */
int acpi_find_cpus(uint8_t *apic_ids, int max);

#endif /* ACPI_H */
