/* =============================================================================
 * ZeruX OS — IDE diskleri (PIO)
 * File: kernel/drivers/ata.c
 * =============================================================================
 * SATA denetleyicisi BIOS'ta "IDE" kipindeyse de buradan görünür. Bir denetleyicide iki kanal,
 * her kanalda iki aygıt olabilir. Kanal "eski" kipte sabit portlardadır (0x1F0, 0x170); "native"
 * kipte portları BAR'lar söyler (H55'in ikinci denetleyicisi yalnızca böyle çalışır).
 * Kesme kullanılmaz: aygıtın kesmesi kapatılır, durum yazmacı okunur.
 */
#include "ata.h"
#include "disk.h"
#include "klog.h"
#include "ports.h"
#include <stddef.h>

/* Kanalın portlarına göre yazmaçlar */
enum { R_DATA, R_ERR, R_COUNT, R_LBA0, R_LBA1, R_LBA2, R_HEAD, R_CMD };

#define SR_BSY  0x80
#define SR_DF   0x20
#define SR_DRQ  0x08
#define SR_ERR  0x01
#define CTL_NIEN 0x02                    /* aygıt kesme üretmesin */

#define CMD_READ       0x20
#define CMD_READ_EXT   0x24
#define CMD_WRITE      0x30
#define CMD_WRITE_EXT  0x34
#define CMD_FLUSH      0xE7
#define CMD_FLUSH_EXT  0xEA
#define CMD_IDENTIFY   0xEC

#define LBA28_END    0x10000000u
#define WAIT_IO      10000000u           /* durum okuması ~1 us: yaklaşık 10 sn */
#define WAIT_PROBE   2000000u

#define MAX_DRIVES   6

typedef struct {
    blk_dev_t blk;
    uint16_t  io, ctl;
    uint8_t   slave, lba48;
    char      name[8], model[41];
} drive_t;

static drive_t g_drive[MAX_DRIVES];
static uint32_t g_drives;
static int g_legacy_seen[2];             /* sabit portlu kanal bir kez taranır */

static void delay_400ns(const drive_t *d) { for (int i = 0; i < 4; i++) inb(d->ctl); }

/* BSY inene kadar bekler. Son durum | -1 (süre doldu ya da aygıt yok) */
static int wait_idle(const drive_t *d, uint32_t limit) {
    while (limit--) {
        uint8_t st = inb(d->io + R_CMD);
        if (st == 0xFF) return -1;
        if (!(st & SR_BSY)) return st;
    }
    return -1;
}

static int wait_data(const drive_t *d) {
    int st = wait_idle(d, WAIT_IO);
    for (uint32_t i = 0; st >= 0 && i < WAIT_IO && !(st & (SR_ERR | SR_DF | SR_DRQ)); i++) st = inb(d->io + R_CMD);
    return st >= 0 && (st & SR_DRQ) && !(st & (SR_ERR | SR_DF)) ? 0 : -1;
}

/* Kanaldaki iki aygıt aynı portları paylaşır: her komuttan önce seçilir */
static int select(const drive_t *d, uint8_t head, uint32_t limit) {
    if (wait_idle(d, limit) < 0) return -1;
    outb(d->io + R_HEAD, (uint8_t)(head | d->slave << 4));
    delay_400ns(d);
    return wait_idle(d, limit) < 0 ? -1 : 0;
}

static int start(const drive_t *d, uint32_t lba, uint32_t count, uint8_t cmd, uint8_t cmd_ext) {
    int ext = lba + count > LBA28_END;
    if (ext && !d->lba48) return -1;
    if (select(d, (uint8_t)(0xE0 | (ext ? 0 : lba >> 24 & 0x0F)), WAIT_IO) != 0) return -1;
    if (ext) {                           /* 48 bit adres: önce üst baytlar */
        outb(d->io + R_COUNT, (uint8_t)(count >> 8));
        outb(d->io + R_LBA0, (uint8_t)(lba >> 24));
        outb(d->io + R_LBA1, 0);
        outb(d->io + R_LBA2, 0);
    }
    outb(d->io + R_COUNT, (uint8_t)count);                    /* 28 bitte 256 -> 0 */
    outb(d->io + R_LBA0, (uint8_t)lba);
    outb(d->io + R_LBA1, (uint8_t)(lba >> 8));
    outb(d->io + R_LBA2, (uint8_t)(lba >> 16));
    outb(d->io + R_CMD, ext ? cmd_ext : cmd);
    delay_400ns(d);
    return 0;
}

static int failed(const drive_t *d, const char *what, uint32_t lba) {
    kerr("ata", "%s: %s LBA %u failed (status 0x%x, error 0x%x)", d->name, what, lba, inb(d->io + R_CMD), inb(d->io + R_ERR));
    return -1;
}

/* Sınırları blk.c denetler: 1..256 ardışık sektör. PIO'da her sektör için ayrı DRQ gelir */
static int ata_read(blk_dev_t *b, uint32_t lba, uint32_t count, uint8_t *buf) {
    const drive_t *d = b->priv;
    if (start(d, lba, count, CMD_READ, CMD_READ_EXT) != 0) return failed(d, "read", lba);
    for (uint32_t s = 0; s < count; s++) {
        if (wait_data(d) != 0) return failed(d, "read", lba + s);
        void *dst = buf + s * BLK_SECTOR;
        uintptr_t n = BLK_SECTOR / 2;
        __asm__ volatile ("rep insw" : "+D"(dst), "+c"(n) : "d"(d->io) : "memory");
        delay_400ns(d);
    }
    return 0;
}

static int finish(const drive_t *d, const char *what, uint32_t lba) {
    int st = wait_idle(d, WAIT_IO);
    return st >= 0 && !(st & (SR_ERR | SR_DF)) ? 0 : failed(d, what, lba);
}

/* Diskin kendi önbelleği ata_flush ile boşaltılır */
static int ata_write(blk_dev_t *b, uint32_t lba, uint32_t count, const uint8_t *buf) {
    const drive_t *d = b->priv;
    if (start(d, lba, count, CMD_WRITE, CMD_WRITE_EXT) != 0) return failed(d, "write", lba);
    for (uint32_t s = 0; s < count; s++) {
        if (wait_data(d) != 0) return failed(d, "write", lba + s);
        const void *src = buf + s * BLK_SECTOR;
        uintptr_t n = BLK_SECTOR / 2;
        __asm__ volatile ("rep outsw" : "+S"(src), "+c"(n) : "d"(d->io) : "memory");
        delay_400ns(d);
    }
    return finish(d, "write", lba);
}

static int ata_flush(blk_dev_t *b) {
    const drive_t *d = b->priv;
    if (select(d, 0xE0, WAIT_IO) != 0) return failed(d, "flush", 0);
    outb(d->io + R_CMD, d->lba48 ? CMD_FLUSH_EXT : CMD_FLUSH);
    delay_400ns(d);
    return finish(d, "flush", 0);
}

/* Disk mi? IDENTIFY verisini id'ye okur. NULL: evet | neden ("" = aygıt yok) */
static const char *identify(const drive_t *d, uint16_t *id) {
    uint8_t st = inb(d->io + R_CMD);
    if (st == 0xFF) return "";
    outb(d->ctl, CTL_NIEN);
    if (select(d, 0xA0, WAIT_PROBE) != 0) return "";
    st = inb(d->io + R_CMD);
    if (st == 0 || st == 0x7F) return "";                     /* 0x7F: SATA portu boş */
    outb(d->io + R_COUNT, 0);
    outb(d->io + R_LBA0, 0);
    outb(d->io + R_LBA1, 0);
    outb(d->io + R_LBA2, 0);
    outb(d->io + R_CMD, CMD_IDENTIFY);
    delay_400ns(d);
    if (inb(d->io + R_CMD) == 0) return "";
    int s = wait_idle(d, WAIT_PROBE);
    if (s < 0) return "no answer";
    if (inb(d->io + R_LBA1) || inb(d->io + R_LBA2)) return "not a disk";       /* CD/DVD sürücü */
    if (wait_data(d) != 0) return s & SR_ERR ? "" : "IDENTIFY failed";         /* var olmayan ikinci aygıt da hata verir */
    for (int i = 0; i < 256; i++) id[i] = inw(d->io);
    return NULL;
}

static void probe_drive(uint16_t io, uint16_t ctl, uint8_t slave) {
    if (g_drives >= MAX_DRIVES) return;
    drive_t *d = &g_drive[g_drives];
    uint16_t id[256];
    *d = (drive_t){ .io = io, .ctl = ctl, .slave = slave };
    const char *why = identify(d, id);
    uint32_t sectors = why ? 0 : ata_id_sectors(id, &d->lba48);
    if (!why && (id[106] & 0xD000) == 0x5000) why = "sector size is not 512 bytes";
    if (!why && !sectors) why = "disk has no sectors";
    if (why) {
        if (*why) kinfo("ata", "port 0x%x.%u ignored: %s", io, slave, why);
        return;
    }
    ata_id_text(d->model, &id[27], 20);
    const char *base = "ata0";
    for (int i = 0; i < 5; i++) d->name[i] = base[i];
    d->name[3] = (char)('0' + g_drives++);
    d->blk = (blk_dev_t){ .name = d->name, .model = d->model, .sectors = sectors, .read = ata_read, .write = ata_write, .flush = ata_flush, .priv = d };
    kinfo("ata", "%s: %s, %u MB, port 0x%x.%u%s", d->name, d->model, sectors / 2048, io, slave, d->lba48 ? "" : ", 28 bit");
    disk_add(&d->blk);
}

void ata_probe(const pci_device_t *p) {
    const uint32_t bar[2][2] = { { p->bar0, p->bar1 }, { p->bar2, p->bar3 } };
    static const uint16_t LEGACY[2][2] = { { 0x1F0, 0x3F6 }, { 0x170, 0x376 } };
    uint32_t cmd = pci_config_read32(p->bus, p->device, p->function, 0x04) & 0xFFFFu;
    pci_config_write32(p->bus, p->device, p->function, 0x04, cmd | 0x0401u);      /* port erişimi açık, INTx kapalı */
    kdbg("ata", "%u:%u.%u mode 0x%x", p->bus, p->device, p->function, p->prog_if);
    for (int c = 0; c < 2; c++) {
        uint16_t io = LEGACY[c][0], ctl = LEGACY[c][1];
        if (p->prog_if >> (c * 2) & 1) {                                          /* native: adresler BAR'da */
            if (!(bar[c][0] & 1) || !(bar[c][1] & 1)) continue;
            io = (uint16_t)(bar[c][0] & ~3u);
            ctl = (uint16_t)((bar[c][1] & ~3u) + 2);
            if (!io || ctl == 2) continue;
        } else if (g_legacy_seen[c]++) continue;
        for (uint8_t slave = 0; slave < 2; slave++) probe_drive(io, ctl, slave);
    }
}

/* ── IDENTIFY verisi (AHCI de kullanır) ─────────────────────────────────── */

uint32_t ata_id_sectors(const volatile uint16_t *id, uint8_t *lba48) {
    *lba48 = (id[83] & 0xC400) == 0x4400;
    if (!*lba48) return id[60] | (uint32_t)id[61] << 16;
    return id[102] || id[103] ? 0xFFFFFFFFu : id[100] | (uint32_t)id[101] << 16;   /* 2 TB'ın sonrası kullanılmaz */
}

/* Her 16 bitte iki harf, büyük uçlu, sonu boşluk */
void ata_id_text(char *out, const volatile uint16_t *w, uint32_t words) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < words * 2; i++) {
        char c = (char)(i & 1 ? w[i / 2] : w[i / 2] >> 8);
        out[i] = c >= ' ' && c <= '~' ? c : ' ';
        if (out[i] != ' ') n = i + 1;
    }
    out[n] = '\0';
}
