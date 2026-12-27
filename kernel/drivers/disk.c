/* =============================================================================
 * ZeruX OS — Sabit diskler ve sistem diski
 * File: kernel/drivers/disk.c
 * =============================================================================
 * Makinede başka diskler de olabilir. Yalnızca BIOS'un ZeruX'u açtığı disk bağlanır;
 * ötekilere (örneğin Windows'un EFI bölümüne) hiçbir şey yazılmaz.
 */
#include "disk.h"
#include "ahci.h"
#include "ata.h"
#include "fat32.h"
#include "klog.h"
#include "pci.h"
#include "zerux/abi.h"

#define MAX_DISKS   8u
#define BOOT_SECTOR 0x7C00u              /* BIOS açılış diskinin ilk sektörünü buraya okudu; hâlâ orada */
#define DISK_ID     440u                 /* disk imzası (Makefile rastgele yazar) ve bölüm tablosu */

static blk_dev_t *g_disk[MAX_DISKS];
static uint32_t   g_disks;
static blk_dev_t *g_system;

void disk_add(blk_dev_t *d) {
    if (g_disks < MAX_DISKS) g_disk[g_disks++] = d;
    else kwarn("disk", "%s ignored: too many disks", d->name);
}

blk_dev_t *disk_system(void) { return g_system; }

void disk_init(void) {
    const pci_device_t *p;
    int ide = 0;
    for (uint32_t i = 0; (p = pci_get(i)); i++) {
        if (p->class_id != 0x01) continue;
        if (p->subclass_id == 0x01) ide = 1;
        if (p->subclass_id == 0x06 && p->prog_if == 0x01) ahci_probe(p);
    }
    blk_dev_t *d = ide ? ata_init() : NULL;
    if (d) disk_add(d);
}

static int is_boot_disk(blk_dev_t *d) {
    const volatile uint8_t *boot = (const volatile uint8_t *)BOOT_SECTOR;
    uint8_t s[BLK_SECTOR];
    if (blk_read(d, 0, 1, s) != 0) return 0;
    for (uint32_t i = DISK_ID; i < BLK_SECTOR; i++) if (s[i] != boot[i]) return 0;
    return 1;
}

int disk_mount_system(void) {
    for (uint32_t i = 0; i < g_disks && !g_system; i++) if (is_boot_disk(g_disk[i])) g_system = g_disk[i];
    if (!g_system) {
        kerr("disk", "boot disk not found among %u disk(s)", g_disks);
        return -ZX_ENOENT;
    }
    int r = fat32_mount("/disk/fat0", g_system);
    if (r < 0) kerr("disk", "%s: no FAT32 volume (errno %d)", g_system->name, -r);
    return r;
}
