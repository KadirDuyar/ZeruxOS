/* =============================================================================
 * ZeruX OS — IDE diskleri ve ATA kimlik verisi
 * File: kernel/include/ata.h
 * =============================================================================
 */
#ifndef ATA_H
#define ATA_H

#include "pci.h"

/* IDE denetleyicisindeki diskleri bulur ve disk_add ile bildirir */
void     ata_probe(const pci_device_t *pci);

/* IDENTIFY verisinden: sektör sayısı (lba48: 48 bit adres var mı) ve metin (out: words * 2 + 1 bayt) */
uint32_t ata_id_sectors(const volatile uint16_t *id, uint8_t *lba48);
void     ata_id_text(char *out, const volatile uint16_t *w, uint32_t words);

#endif /* ATA_H */
