/* =============================================================================
 * ZeruX OS — Blok aygıt katmanı ve bölüm tablosu
 * File: kernel/drivers/blk.c
 * =============================================================================
 * Bölüm tablosu dışarıdan gelen veridir: takılan her bellek bozuk ya da kötü niyetli olabilir.
 */
#include "blk.h"
#include "klog.h"

static int range_ok(const blk_dev_t *d, uint32_t lba, uint32_t n) {
    return d && !d->gone && n && n <= BLK_MAX && lba < d->sectors && n <= d->sectors - lba;
}

int blk_read(blk_dev_t *d, uint32_t lba, uint32_t n, uint8_t *buf) {
    return range_ok(d, lba, n) ? d->read(d, lba, n, buf) : -1;
}

int blk_write(blk_dev_t *d, uint32_t lba, uint32_t n, const uint8_t *buf) {
    if (!range_ok(d, lba, n)) return -1;
    d->dirty = 1;
    return d->write(d, lba, n, buf);
}

int blk_flush(blk_dev_t *d) {
    if (!d || d->gone) return -1;
    if (!d->dirty) return 0;
    if (d->flush && d->flush(d) != 0) return -1;
    d->dirty = 0;
    return 0;
}

static uint32_t le32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t add_part(const blk_dev_t *d, blk_part_t *out, uint32_t n, uint32_t max, uint32_t start, uint32_t count) {
    if (n >= max || !start || !count || start >= d->sectors || count > d->sectors - start) return n;
    out[n].start = start;
    out[n].sectors = count;
    return n + 1;
}

static int gpt_partitions(blk_dev_t *d, blk_part_t *out, uint32_t max) {
    static const char SIG[] = "EFI PART";
    uint8_t s[BLK_SECTOR];
    uint32_t n = 0;
    if (blk_read(d, 1, 1, s) != 0) return -1;
    for (int i = 0; i < 8; i++) if (s[i] != (uint8_t)SIG[i]) return 0;
    uint32_t at = le32(s + 72), count = le32(s + 80), size = le32(s + 84);
    if (le32(s + 76) || size < 128 || size > BLK_SECTOR || BLK_SECTOR % size) return 0;
    if (count > 128) count = 128;
    for (uint32_t i = 0; i < count && n < max; i++) {
        uint32_t per = BLK_SECTOR / size, in = i % per;
        if (!in && blk_read(d, at + i / per, 1, s) != 0) return n ? (int)n : -1;
        const uint8_t *e = s + in * size;
        uint32_t first = le32(e + 32), last = le32(e + 40);
        int used = 0;
        for (int k = 0; k < 16; k++) used |= e[k];
        if (used && !le32(e + 36) && !le32(e + 44) && last >= first && last < d->sectors)
            n = add_part(d, out, n, max, first, last - first + 1);
    }
    return (int)n;
}

static int is_extended(uint8_t type) { return type == 0x05 || type == 0x0F || type == 0x85; }

/* Genişletilmiş bölümün içindekiler: her birinin başında bir sonrakini gösteren küçük bir tablo durur.
 * Zincir yalnızca ileri gidebilir: bozuk disk açılışı sonsuz döngüye sokamaz. */
static uint32_t logical_partitions(blk_dev_t *d, blk_part_t *out, uint32_t n, uint32_t max, uint32_t base) {
    uint8_t s[BLK_SECTOR];
    for (uint32_t at = 0; n < max; ) {
        if (base + at < base || blk_read(d, base + at, 1, s) != 0 || s[510] != 0x55 || s[511] != 0xAA) break;
        const uint8_t *e = s + 446, *link = s + 462;
        if (e[4] && !is_extended(e[4])) n = add_part(d, out, n, max, base + at + le32(e + 8), le32(e + 12));
        uint32_t next = is_extended(link[4]) ? le32(link + 8) : 0;
        if (next <= at) break;
        at = next;
    }
    return n;
}

const char *blk_fs_name(blk_dev_t *d, uint32_t start) {
    static const struct { uint16_t at; const char *sig, *name; } FS[] = {
        { 82, "FAT32   ", "FAT32" }, { 54, "FAT1", "FAT16" }, { 3, "NTFS    ", "NTFS" }, { 3, "EXFAT   ", "exFAT" },
        { 2 * 512 + 56, "\x53\xEF", "ext2/3/4" }, { 7 * 512 + 502, "SWAPSPACE2", "swap" },
    };
    uint8_t s[BLK_SECTOR];
    for (uint32_t i = 0, have = 0xFFFFFFFFu; i < sizeof(FS) / sizeof(FS[0]); i++) {
        uint32_t sector = FS[i].at / BLK_SECTOR, k = 0;
        if (sector != have && blk_read(d, start + sector, 1, s) != 0) break;
        have = sector;
        while (FS[i].sig[k] && s[FS[i].at % BLK_SECTOR + k] == (uint8_t)FS[i].sig[k]) k++;
        if (!FS[i].sig[k]) return FS[i].name;
    }
    return "-";
}

int blk_partitions(blk_dev_t *d, blk_part_t *out, uint32_t max) {
    uint8_t s[BLK_SECTOR];
    uint32_t n = 0;
    if (!max || blk_read(d, 0, 1, s) != 0) return -1;
    /* Bölümsüz bellekte 0. sektör dosya sisteminin kendi sektörüdür; onun da sonu 55AA'dır,
     * bölüm tablosunun yerinde ise program kodu durur. Durum baytı yalnızca 0x00 ya da 0x80 olabilir. */
    int table = s[510] == 0x55 && s[511] == 0xAA;
    for (int i = 0; i < 4; i++) if (s[446 + i * 16] & 0x7F) table = 0;
    for (int i = 0; i < 4 && table; i++) {
        const uint8_t *e = s + 446 + i * 16;
        if (e[4] == 0xEE) return gpt_partitions(d, out, max);
        if (is_extended(e[4])) n = logical_partitions(d, out, n, max, le32(e + 8));
        else if (e[4]) n = add_part(d, out, n, max, le32(e + 8), le32(e + 12));
    }
    if (!n) {
        out[0].start = 0;
        out[0].sectors = d->sectors;
        n = 1;
    }
    return (int)n;
}
