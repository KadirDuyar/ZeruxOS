/* =============================================================================
 * ZeruX OS — AHCI (SATA) sürücüsü
 * File: kernel/include/ahci.h
 * =============================================================================
 */
#ifndef AHCI_H
#define AHCI_H

#include "pci.h"

/* Denetleyicideki diskleri bulur ve disk_add ile bildirir. Aygıt belleğini haritalar:
 * ilk kullanıcı görevinden önce çağrılmalı. */
void ahci_probe(const pci_device_t *pci);

#endif /* AHCI_H */
