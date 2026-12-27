/* =============================================================================
 * ZeruX OS — Primary ATA/IDE Hard Disk Controller Driver (PIO Mode)
 * File: kernel/drivers/ata.c
 * =============================================================================
 *
 * Primary ATA Bus Architecture:
 *   - I/O Ports: 0x1F0 (Data) .. 0x1F7 (Command/Status)
 *   - PIO 16-bit word transfers via inw/outw primitives
 *   - Supports LBA28 Sector Addressing up to 128 GB disks
 * =============================================================================
 */

#include "cpu.h"
#include "klog.h"
#include "ata.h"
#include "ports.h"
#include "serial.h"
#include "timer.h"

/* Helper: 400ns delay for ATA controller */
static inline void ata_delay(void) {
    inb(0x3F6);
    inb(0x3F6);
    inb(0x3F6);
    inb(0x3F6);
}

/* Helper: ATA BSY (Busy) durumunun temizlenmesini bekle (Timeout'lu) */
static int ata_wait_bsy(void) {
    uint32_t timeout = 50000000;
    while (timeout--) {
        uint8_t status = inb(ATA_PRIMARY_COMMAND_STAT);
        if (status == 0xFF) return -1; /* Floating bus (no device attached) */
        if (!(status & ATA_SR_BSY)) {
            return 0; /* Ready */
        }
    }

    kerr("ata", "timeout waiting for BSY to clear");
    return -1;
}

/* Helper: ATA DRQ (Data Request) durumunun hazır olmasını bekle (Timeout'lu) */
static int ata_wait_drq(void) {
    uint32_t timeout = 50000000;
    while (timeout--) {
        uint8_t status = inb(ATA_PRIMARY_COMMAND_STAT);
        if (status == 0xFF) return -1; /* Floating bus */
        if (status & ATA_SR_ERR) {
            kerr("ata", "controller reported error (ERR bit)");
            return -1;
        }
        if (status & ATA_SR_DRQ) {
            return 0; /* Ready for Data Transfer */
        }
    }
    kerr("ata", "timeout waiting for DRQ");
    return -1;
}

/* Yazma ve önbellek boşaltma komutunun sonucu */
static int ata_finish(uint32_t lba) {
    if (ata_wait_bsy() != 0) return -1;
    uint8_t status = inb(ATA_PRIMARY_COMMAND_STAT);
    if (!(status & (ATA_SR_ERR | ATA_SR_DF))) return 0;
    kerr("ata", "write LBA %u failed (status 0x%x)", lba, status);
    return -1;
}

/* Sınırları blk.c denetler. 1..256 ardışık sektör, tek komut (PIO: her sektör için ayrı DRQ) */
static int ata_read(blk_dev_t *d, uint32_t lba, uint32_t count, uint8_t *buf) {
    (void)d;
    if (ata_wait_bsy() != 0) return -1;

    outb(ATA_PRIMARY_DRIVE_HEAD, 0xE0 | ((lba >> 24) & 0x0F));
    outb(ATA_PRIMARY_SEC_COUNT, (uint8_t)count);              /* 256 -> 0 */
    outb(ATA_PRIMARY_LBA_LO,  (uint8_t)(lba & 0xFF));
    outb(ATA_PRIMARY_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_PRIMARY_LBA_HI,  (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_PRIMARY_COMMAND_STAT, ATA_CMD_READ_SECTORS);

    for (uint32_t s = 0; s < count; s++) {
        ata_delay();
        if (ata_wait_bsy() != 0 || ata_wait_drq() != 0) {
            kerr("ata", "read LBA %u: timeout or error", lba + s);
            return -1;
        }
        void *dst = buf + s * 512;
        uint32_t n = 256;
        __asm__ volatile ("rep insw" : "+D"(dst), "+c"(n) : "d"(ATA_PRIMARY_DATA) : "memory");
    }
    return 0;
}

/* 1..256 ardışık sektör. Diskin önbelleği ata_flush ile boşaltılır. */
static int ata_write(blk_dev_t *d, uint32_t lba, uint32_t count, const uint8_t *buf) {
    (void)d;
    if (ata_wait_bsy() != 0) return -1;

    outb(ATA_PRIMARY_DRIVE_HEAD, 0xE0 | ((lba >> 24) & 0x0F));
    outb(ATA_PRIMARY_SEC_COUNT, (uint8_t)count);              /* 256 -> 0 */
    outb(ATA_PRIMARY_LBA_LO,  (uint8_t)(lba & 0xFF));
    outb(ATA_PRIMARY_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_PRIMARY_LBA_HI,  (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_PRIMARY_COMMAND_STAT, ATA_CMD_WRITE_SECTORS);

    for (uint32_t s = 0; s < count; s++) {
        ata_delay();
        if (ata_wait_bsy() != 0 || ata_wait_drq() != 0) {
            kerr("ata", "write LBA %u: timeout or error", lba + s);
            return -1;
        }
        const void *src = buf + s * 512;
        uint32_t n = 256;
        __asm__ volatile ("rep outsw" : "+S"(src), "+c"(n) : "d"(ATA_PRIMARY_DATA) : "memory");
    }
    ata_delay();
    return ata_finish(lba);
}

static int ata_flush(blk_dev_t *d) {
    (void)d;
    if (ata_wait_bsy() != 0) return -1;
    outb(ATA_PRIMARY_COMMAND_STAT, ATA_CMD_CACHE_FLUSH);
    ata_delay();
    return ata_finish(0);
}

/* Birincil kanalın ilk diski; yoksa NULL */
blk_dev_t *ata_init(void) {
    static blk_dev_t dev = { .name = "ata0", .read = ata_read, .write = ata_write, .flush = ata_flush };

    /* 1. Drive 0 (Master) Seç */
    outb(ATA_PRIMARY_DRIVE_HEAD, 0xA0);
    outb(ATA_PRIMARY_SEC_COUNT, 0);
    outb(ATA_PRIMARY_LBA_LO, 0);
    outb(ATA_PRIMARY_LBA_MID, 0);
    outb(ATA_PRIMARY_LBA_HI, 0);

    /* 2. IDENTIFY Komutunu Gönder (0xEC) */
    outb(ATA_PRIMARY_COMMAND_STAT, ATA_CMD_IDENTIFY);

    uint8_t status = inb(ATA_PRIMARY_COMMAND_STAT);
    if (status == 0 || status == 0xFF) {
        kinfo("ata", "no primary master disk (status 0x%x)", status);
        return NULL;
    }

    if (ata_wait_bsy() != 0) {
        kinfo("ata", "no primary master disk (busy)");
        return NULL;
    }

    status = inb(ATA_PRIMARY_COMMAND_STAT);
    if (status & ATA_SR_ERR) {
        kerr("ata", "IDENTIFY failed (status 0x%x)", status);
        return NULL;
    }

    if (ata_wait_drq() != 0) {
        kerr("ata", "IDENTIFY: no data");
        return NULL;
    }

    /* 3. 256 Word (512 Bayt) IDENTIFY Tamponunu Oku */
    uint16_t identify_buf[256];
    for (int i = 0; i < 256; i++) {
        identify_buf[i] = inw(ATA_PRIMARY_DATA);
    }

    uint32_t total_sectors = ((uint32_t)identify_buf[61] << 16) | identify_buf[60];

    dev.sectors = total_sectors;
    kinfo("ata", "disk: %u MB (%u sectors, PIO)", total_sectors / 2048, total_sectors);
    return total_sectors ? &dev : NULL;
}
