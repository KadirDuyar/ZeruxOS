/* =============================================================================
 * ZeruX OS — AHCI (SATA) sürücüsü
 * File: kernel/drivers/ahci.c
 * =============================================================================
 * Port başına tek komut, DMA, kesmesiz bekleme. Aygıt yalnızca sürücünün kendi tamponuna
 * yazar: çağıranın belleği (öldürülen bir programınki de olabilir) DMA hedefi olmaz.
 *
 * Beklerken görev değiştirilmez. ATA sürücüsü gibi, kesmeler kapalıyken ve zamanlayıcı
 * çalışmadan önce de çağrılabilir; süre bu yüzden saatle değil boş port okuyarak ölçülür.
 */
#include "ahci.h"
#include "disk.h"
#include "klog.h"
#include "pmm.h"
#include "ports.h"
#include <stddef.h>
#include "vmm.h"

#define MAX_DRIVES 6u                    /* H55 yonga setinin port sayısı */
#define BUF_PAGES  (BLK_MAX * BLK_SECTOR / 4096)

/* Denetleyici yazmaçları (32 bitlik dizinler) */
enum { CAP = 0, GHC = 1, PI = 3, CAP2 = 9, BOHC = 10 };
#define CAP_SSS     (1u << 27)           /* diskler sırayla döndürülür: önce SUD istenir */
#define GHC_IE      (1u << 1)
#define GHC_AE      (1u << 31)
#define BOHC_BOS    (1u << 0)
#define BOHC_OOS    (1u << 1)
#define BOHC_BB     (1u << 4)

/* Port yazmaçları */
enum { CLB = 0, CLBU, FB, FBU, IS, IE, CMD, TFD = 8, SIG, SSTS, SCTL, SERR, SACT, CI };
#define CMD_ST      (1u << 0)
#define CMD_SUD     (1u << 1)
#define CMD_POD     (1u << 2)
#define CMD_FRE     (1u << 4)
#define CMD_FR      (1u << 14)
#define CMD_CR      (1u << 15)
#define CMD_POWER   (3u << 26 | 0xFu << 28)   /* bağlantıyı kendiliğinden uyutma ayarları */
#define IS_ERRORS   (0xFu << 27)         /* arayüz, bellek ve disk hataları */
#define TFD_BUSY    0x88u                /* BSY | DRQ */
#define TFD_FAIL    0x21u                /* ERR | DF */
#define SERR_X      (1u << 26)           /* aygıt değişti: takma, çıkarma ya da bizim sıfırlamamız */
#define SIG_ATA     0x00000101u

enum { ATA_READ28 = 0xC8, ATA_WRITE28 = 0xCA, ATA_FLUSH28 = 0xE7, ATA_IDENTIFY = 0xEC,
       ATA_READ48 = 0x25, ATA_WRITE48 = 0x35, ATA_FLUSH48 = 0xEA };

/* Donanımla paylaşılan bellek: tek sayfa */
typedef struct {
    struct { uint32_t info, done, table, table_hi, rsv[4]; } head[32];
    uint8_t  received[256];
    struct { uint8_t fis[128]; uint32_t addr, addr_hi, rsv, bytes; } table;
    uint8_t  pad[0x800 - 0x500 - 144];
    uint16_t id[256];
} ahci_mem_t;
_Static_assert(__builtin_offsetof(ahci_mem_t, table) == 0x500, "komut tablosu 128 bayt hizali olmali");
_Static_assert(__builtin_offsetof(ahci_mem_t, id) == 0x800, "ahci_mem_t duzeni");
_Static_assert(sizeof(ahci_mem_t) <= 4096, "ahci_mem_t tek sayfaya sigmali");

typedef struct {
    volatile uint32_t   *r;
    volatile ahci_mem_t *mem;
    uint8_t             *buf;
    blk_dev_t            blk;
    uint8_t              lba48;
    uint16_t             serial[10];
    char                 name[8], model[41];
} drive_t;

static drive_t  g_drive[MAX_DRIVES];
static uint32_t g_drives;

static void copy(void *d, const void *s, uint32_t n) { __asm__ volatile ("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory"); }

/* (yazmaç & maske) == değer olana dek bekler; 0 | -1 (süre doldu) */
static int wait_reg(const volatile uint32_t *r, uint32_t mask, uint32_t value, uint32_t ms) {
    for (uint32_t us = 0; (*r & mask) != value; us++) {
        if (us >= ms * 1000) return -1;
        inb(0x80);                       /* boş port: yaklaşık 1 us */
    }
    return 0;
}

static void delay_ms(uint32_t ms) { for (uint32_t us = 0; us < ms * 1000; us++) inb(0x80); }

static int stop(volatile uint32_t *r) {
    r[CMD] &= ~CMD_ST;
    return wait_reg(&r[CMD], CMD_CR, 0, 500);
}

static int start(volatile uint32_t *r) {
    if (wait_reg(&r[CMD], CMD_CR, 0, 500) != 0) return -1;
    r[CMD] |= CMD_ST;
    return 0;
}

/* Bağlantıyı baştan kurar. Komut motoru durmuş olmalı; başarılıysa disk komut bekliyordur. */
static int link_reset(volatile uint32_t *r) {
    r[SCTL] = 0x301;                     /* COMRESET; bağlantı uykuya geçmesin */
    delay_ms(2);
    r[SCTL] = 0x300;
    if (wait_reg(&r[SSTS], 0xF, 3, 1000) != 0) return -1;
    r[SERR] = r[SERR];
    return wait_reg(&r[TFD], TFD_BUSY, 0, 10000);
}

/* 0: tamam | -1: disk hata bildirdi | -2: yanıt yok ya da bağlantı koptu */
static int issue(drive_t *d, uint8_t cmd, uint32_t lba, uint32_t count, uint32_t bytes, uint32_t ms) {
    volatile uint32_t *r = d->r;
    volatile ahci_mem_t *m = d->mem;
    int ext = cmd == ATA_READ48 || cmd == ATA_WRITE48 || cmd == ATA_FLUSH48;
    int write = cmd == ATA_READ48 || cmd == ATA_READ28 || cmd == ATA_IDENTIFY ? 0 : 1;
    if (wait_reg(&r[TFD], TFD_BUSY, 0, 1000) != 0) return -2;

    volatile uint8_t *f = m->table.fis;
    for (int i = 0; i < 20; i++) f[i] = 0;
    f[0]  = 0x27;                        /* bilgisayardan diske yazmaç paketi */
    f[1]  = 0x80;
    f[2]  = cmd;
    f[4]  = (uint8_t)lba;
    f[5]  = (uint8_t)(lba >> 8);
    f[6]  = (uint8_t)(lba >> 16);
    f[7]  = (uint8_t)(0x40 | (ext ? 0 : (lba >> 24) & 0xF));
    f[8]  = ext ? (uint8_t)(lba >> 24) : 0;
    f[12] = (uint8_t)count;              /* 28 bitte 256 -> 0 */
    f[13] = ext ? (uint8_t)(count >> 8) : 0;
    m->table.addr  = cmd == ATA_IDENTIFY ? (uint32_t)m->id : (uint32_t)d->buf;
    m->table.bytes = bytes - 1;
    m->head[0].done = 0;
    m->head[0].info = 5u | (write && bytes ? 1u << 6 : 0) | (bytes ? 1u << 16 : 0);

    r[IS] = r[IS];
    __asm__ volatile ("" : : : "memory");
    r[CI] = 1;
    for (uint32_t us = 0; r[CI] & 1; us++) {
        if (r[IS] & IS_ERRORS) return r[TFD] & TFD_FAIL ? -1 : -2;
        if (us >= ms * 1000 || (r[SSTS] & 0xF) != 3) return -2;
        inb(0x80);
    }
    __asm__ volatile ("" : : : "memory");
    return (r[IS] & IS_ERRORS) || (r[TFD] & TFD_FAIL) ? -1 : 0;
}

static uint32_t id_sectors(const volatile uint16_t *id, uint8_t *lba48) {
    *lba48 = (id[83] & 0xC400) == 0x4400;
    if (!*lba48) return id[60] | (uint32_t)id[61] << 16;
    return id[102] || id[103] ? 0xFFFFFFFFu : id[100] | (uint32_t)id[101] << 16;   /* 2 TB'ın sonrası kullanılmaz */
}

/* Hatadan sonra: motoru yeniden başlat, gerekiyorsa bağlantıyı sıfırla. Bağlantı sıfırlandıysa
 * porttaki hâlâ aynı disk mi? Değilse yazmak başka bir diski bozardı. */
static int recover(drive_t *d, int reset) {
    volatile uint32_t *r = d->r;
    if (stop(r) != 0 || (r[TFD] & TFD_BUSY)) reset = 1;
    if (reset && link_reset(r) != 0) return -1;
    r[SERR] = r[SERR];
    r[IS] = r[IS];
    if (start(r) != 0) return -1;
    if (!reset) return 0;
    uint8_t lba48;
    if (issue(d, ATA_IDENTIFY, 0, 0, 512, 5000) != 0 || id_sectors(d->mem->id, &lba48) != d->blk.sectors) return -1;
    for (int i = 0; i < 10; i++) if (d->mem->id[10 + i] != d->serial[i]) return -1;
    return 0;
}

static int command(drive_t *d, uint8_t cmd, uint32_t lba, uint32_t count, uint32_t ms) {
    volatile uint32_t *r = d->r;
    int e = -2;
    for (int tries = 0; tries < 2; tries++) {
        /* Son komuttan beri disk çekilmiş, değişmiş ya da komut yarıda kalmış olabilir */
        int ready = (r[SSTS] & 0xF) == 3 && !(r[SERR] & SERR_X) && !(r[CI] & 1);
        if ((tries || !ready) && recover(d, e == -2) != 0) break;
        e = issue(d, cmd, lba, count, count * BLK_SECTOR, ms);
        if (e == 0) return 0;
        kwarn("ahci", "%s: command 0x%x LBA %u failed (%s, status 0x%x, serr 0x%x)", d->name, cmd, lba,
              e == -1 ? "disk error" : "no answer", r[TFD], r[SERR]);
    }
    /* Disk hatası o isteğe aittir. Yanıtsız kalan disk ise her istekte sistemi saniyelerce bekletirdi. */
    if (e == -1 && recover(d, 0) == 0) return -1;
    d->blk.gone = 1;
    kerr("ahci", "%s: disk lost", d->name);
    return -1;
}

static int drive_read(blk_dev_t *b, uint32_t lba, uint32_t n, uint8_t *buf) {
    drive_t *d = b->priv;
    if (command(d, d->lba48 ? ATA_READ48 : ATA_READ28, lba, n, 10000) != 0) return -1;
    copy(buf, d->buf, n * BLK_SECTOR);
    return 0;
}

static int drive_write(blk_dev_t *b, uint32_t lba, uint32_t n, const uint8_t *buf) {
    drive_t *d = b->priv;
    copy(d->buf, buf, n * BLK_SECTOR);
    return command(d, d->lba48 ? ATA_WRITE48 : ATA_WRITE28, lba, n, 10000);
}

static int drive_flush(blk_dev_t *b) {
    drive_t *d = b->priv;
    return command(d, d->lba48 ? ATA_FLUSH48 : ATA_FLUSH28, 0, 0, 30000);
}

/* IDENTIFY metinleri: her 16 bitte iki harf, büyük uçlu, sonu boşluk */
static void id_text(char *out, const volatile uint16_t *w, uint32_t words) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < words * 2; i++) {
        char c = (char)(i & 1 ? w[i / 2] : w[i / 2] >> 8);
        out[i] = c >= ' ' && c <= '~' ? c : ' ';
        if (out[i] != ' ') n = i + 1;
    }
    out[n] = '\0';
}

/* Porttaki aygıt bir disk mi? NULL: evet, IDENTIFY verisi d->mem->id'de | neden */
static const char *identify(drive_t *d) {
    volatile uint32_t *r = d->r;
    int fresh = 0;                                   /* bağlantı burada sıfırlandı */
    if (wait_reg(&r[TFD], TFD_BUSY, 0, 1000) != 0) {
        if (link_reset(r) != 0) return "device does not answer";
        fresh = 1;
    }
    if (r[SIG] != SIG_ATA) return "not a disk";
    if (start(r) == 0 && issue(d, ATA_IDENTIFY, 0, 0, 512, 5000) == 0) return NULL;
    if (fresh || stop(r) != 0 || link_reset(r) != 0 || start(r) != 0 || issue(d, ATA_IDENTIFY, 0, 0, 512, 5000) != 0) return "IDENTIFY failed";
    return NULL;
}

static void port_init(volatile uint32_t *r, uint32_t port, int spin_up) {
    static const char *const speed[] = { "?", "1.5 Gb/s", "3 Gb/s", "6 Gb/s" };
    r[IE] = 0;
    int stuck = stop(r) != 0;
    r[CMD] = (r[CMD] & ~(CMD_FRE | CMD_POWER)) | CMD_SUD | CMD_POD;
    if (wait_reg(&r[CMD], CMD_FR, 0, 500) != 0) stuck = 1;
    if (wait_reg(&r[SSTS], 0xF, 3, spin_up || (r[SSTS] & 0xF) ? 1000 : 10) != 0) return;   /* boş port */
    if (stuck) { kwarn("ahci", "port %u: engine does not stop", port); return; }
    if (g_drives == MAX_DRIVES) { kwarn("ahci", "port %u ignored: too many disks", port); return; }

    drive_t *d = &g_drive[g_drives];
    if (!d->mem) d->mem = pmm_alloc_block();         /* disk çıkmazsa sonraki porta kalır */
    if (!d->buf) d->buf = pmm_alloc_blocks(BUF_PAGES);
    if (!d->mem || !d->buf) { kerr("ahci", "out of memory"); return; }
    for (int i = 0; i < 1024; i++) ((volatile uint32_t *)d->mem)[i] = 0;
    d->mem->head[0].table = (uint32_t)&d->mem->table;
    d->r = r;
    r[CLB]  = (uint32_t)d->mem;
    r[CLBU] = 0;
    r[FB]   = (uint32_t)d->mem->received;
    r[FBU]  = 0;
    r[SERR] = r[SERR];
    r[CMD] |= CMD_FRE;

    const volatile uint16_t *id = d->mem->id;
    const char *why = identify(d);
    uint32_t sectors = why ? 0 : id_sectors(id, &d->lba48);
    if (!why && (id[106] & 0xD000) == 0x5000) why = "sector size is not 512 bytes";
    if (!why && !sectors) why = "disk has no sectors";
    if (why) {
        if (r[SIG] == SIG_ATA) kwarn("ahci", "port %u ignored: %s (status 0x%x, serr 0x%x)", port, why, r[TFD], r[SERR]);
        else                   kinfo("ahci", "port %u: %s (signature 0x%x)", port, why, r[SIG]);   /* CD/DVD sürücü */
        /* Aygıt bu belleğe yazmayı bırakmadıysa bellek yeniden kullanılmaz */
        int off = stop(r);
        r[CMD] &= ~CMD_FRE;
        if (off != 0 || wait_reg(&r[CMD], CMD_FR, 0, 500) != 0) { d->mem = NULL; d->buf = NULL; }
        return;
    }
    r[SERR] = r[SERR];
    for (int i = 0; i < 10; i++) d->serial[i] = id[10 + i];
    id_text(d->model, &id[27], 20);
    copy(d->name, "sata0", 6);
    d->name[4] = (char)('0' + g_drives++);
    d->blk = (blk_dev_t){ .name = d->name, .sectors = sectors, .read = drive_read, .write = drive_write, .flush = drive_flush, .priv = d };
    uint32_t gen = r[SSTS] >> 4 & 0xF;
    kinfo("ahci", "%s: %s, %u MB, port %u, %s", d->name, d->model, sectors / 2048, port, speed[gen < 4 ? gen : 0]);
    disk_add(&d->blk);
}

void ahci_probe(const pci_device_t *pci) {
    if ((pci->bar5 & 1) || !(pci->bar5 & ~0xFu)) return;
    volatile uint32_t *h = (volatile uint32_t *)vmm_map_mmio(pci->bar5 & ~0xFu, 0x1100);
    if (!h) { kerr("ahci", "out of memory"); return; }
    pci_config_write32(pci->bus, pci->device, pci->function, 0x04,
                       (pci_config_read32(pci->bus, pci->device, pci->function, 0x04) & 0xFFFFu) | 0x0406u);   /* bellek + DMA, INTx kapalı */
    h[GHC] |= GHC_AE;
    if (h[CAP2] & 1) {                               /* BIOS denetleyiciyi bıraksın */
        h[BOHC] |= BOHC_OOS;
        if (wait_reg(&h[BOHC], BOHC_BOS, 0, 50) != 0 && (h[BOHC] & BOHC_BB)) wait_reg(&h[BOHC], BOHC_BOS, 0, 2000);
    }
    h[GHC] &= ~GHC_IE;
    uint32_t ports = h[PI];
    kdbg("ahci", "%u:%u.%u mmio 0x%x, ports 0x%x", pci->bus, pci->device, pci->function, pci->bar5, ports);
    for (uint32_t p = 0; p < 32; p++) if (ports >> p & 1) port_init(h + 0x40 + p * 0x20, p, (h[CAP] & CAP_SSS) != 0);
}
