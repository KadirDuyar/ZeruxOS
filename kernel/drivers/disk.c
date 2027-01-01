/* =============================================================================
 * ZeruX OS — Sabit diskler ve sistem diski
 * File: kernel/drivers/disk.c
 * =============================================================================
 * Makinede başka diskler de olabilir. Yalnızca BIOS'un ZeruX'u açtığı disk bağlanır;
 * ötekilere (örneğin Windows'un EFI bölümüne, Linux'un ext4'üne) hiçbir şey yazılmaz. Açılış diski SATA/IDE'de
 * yoksa USB bellektir: usbd takılı bellekleri tanırken disk_mount_usb()'ye sorar.
 */
#include "disk.h"
#include "ahci.h"
#include "ata.h"
#include "ext2.h"
#include "fat32.h"
#include "klog.h"
#include "pci.h"
#include "timer.h"
#include <stddef.h>
#include "zerux/abi.h"

#define MAX_DISKS   8u
#define BOOT_SECTOR 0x7C00u              /* BIOS açılış diskinin ilk sektörünü buraya okudu; hâlâ orada */
#define DISK_ID     440u                 /* disk imzası (Makefile rastgele yazar) ve bölüm tablosu */

#define LIST_PARTS  12u

static blk_dev_t *g_disk[MAX_DISKS];
/* Bölümler açılışta bir kez okunur: aynı kanaldaki sistem diskiyle sonradan çakışmasın */
static struct { blk_part_t part[LIST_PARTS]; const char *fs[LIST_PARTS]; int n; } g_list[MAX_DISKS];
static uint32_t   g_disks;
static blk_dev_t *g_system;

void disk_add(blk_dev_t *d) {
    if (g_disks < MAX_DISKS) {
        g_list[g_disks].n = blk_partitions(d, g_list[g_disks].part, LIST_PARTS);
        for (int i = 0; i < g_list[g_disks].n; i++) g_list[g_disks].fs[i] = blk_fs_name(d, g_list[g_disks].part[i].start);
        g_disk[g_disks++] = d;
    } else kwarn("disk", "%s ignored: too many disks", d->name);
}

blk_dev_t *disk_system(void) { return g_system; }

const blk_dev_t *disk_get(uint32_t i) { return i < g_disks ? g_disk[i] : NULL; }

const char *disk_part(uint32_t disk, uint32_t i, uint32_t *mb) {
    if (disk >= g_disks || (int)i >= g_list[disk].n) return NULL;
    *mb = g_list[disk].part[i].sectors / 2048;
    return g_list[disk].fs[i];
}

void disk_init(void) {
    const pci_device_t *p;
    for (uint32_t i = 0; (p = pci_get(i)); i++) {
        if (p->class_id != 0x01) continue;
        if (p->subclass_id == 0x01) ata_probe(p);
        if (p->subclass_id == 0x06 && p->prog_if == 0x01) ahci_probe(p);
    }
}

static int is_boot_disk(blk_dev_t *d) {
    const volatile uint8_t *boot = (const volatile uint8_t *)BOOT_SECTOR;
    uint8_t s[BLK_SECTOR];
    if (blk_read(d, 0, 1, s) != 0) return 0;
    for (uint32_t i = DISK_ID; i < BLK_SECTOR; i++) if (s[i] != boot[i]) return 0;
    return 1;
}

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Sistem diskinin ikinci bölümü Linux türündeyse (0x83) bağlanır. Başka hiçbir diske ve bölüme bakılmaz. */
static void mount_linux(blk_dev_t *d) {
    uint8_t s[BLK_SECTOR];
    const uint8_t *fat = s + 446, *e = fat + 16;
    ext2_unmount(LINUX_DIR, 1);                          /* kopup geri gelen diskin eski kaydı */
    if (blk_read(d, 0, 1, s) != 0 || e[4] != 0x83) return;
    uint32_t start = le32(e + 8), count = le32(e + 12), end = le32(fat + 8) + le32(fat + 12);
    int r = start < end || start >= d->sectors || count > d->sectors - start ? -ZX_EINVAL : ext2_mount(LINUX_DIR, d, start, count);
    if (r < 0) kwarn("disk", "%s: partition 2 cannot be mounted as ext2 (errno %d)", d->name, -r);
}

static int mount_system(blk_dev_t *d) {
    int r = fat32_mount("/disk/fat0", d);
    if (r < 0) kerr("disk", "%s: no FAT32 volume (errno %d)", d->name, -r);
    g_system = d;
    mount_linux(d);
    return r;
}

int disk_mount_system(void) {
    for (uint32_t i = 0; i < g_disks; i++) if (is_boot_disk(g_disk[i])) return mount_system(g_disk[i]);
    return -ZX_ENOENT;
}

/* Kopan sistem belleği geri gelirse baştan bağlanır: eski önbellek ve açık dosyalar geçersizdir */
int disk_mount_usb(blk_dev_t *d) {
    if ((g_system && (!g_system->gone || g_system->sectors != d->sectors)) || !is_boot_disk(d)) return 0;
    if (!g_system) { mount_system(d); return 1; }
    if (fat32_remount_system(d) < 0) return 0;
    g_system = d;
    mount_linux(d);
    kwarn("disk", "%s: the system disk is back", d->name);
    return 1;
}

int disk_system_lost(void) {
    return g_system && (g_system->gone || g_system->fails >= 3);
}

int disk_wait_usb(uint32_t ms) {
    uint32_t start = timer_get_uptime_ms();
    while (!g_system && timer_get_uptime_ms() - start < ms) timer_sleep_ms(50);
    if (!g_system) kerr("disk", "boot disk not found among %u disk(s) and the USB sticks", g_disks);
    return g_system ? 0 : -ZX_ENOENT;
}
