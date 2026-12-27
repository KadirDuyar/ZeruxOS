/* =============================================================================
 * ZeruX OS — libzui PNG yazıcı
 * File: user_apps/libzui/pngsave.c
 * =============================================================================
 * 8 bit RGB (saydamlık yazılmaz). Sabit Huffman tablosu ve tek adaylı eşleme aranır:
 * düz arayüz ekranı çok küçülür, fotoğraf az küçülür; karşılığında hızlı ve kısadır.
 */
#include "zui.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"

#define CHUNK   32768                    /* bir IDAT parçası */
#define HASH    16384
#define WINDOW  32768
#define ROW_CAP(w) (1 + (w) * 3)

typedef struct {
    int      fd, bad;
    uint32_t crc[256];
    uint32_t bits;
    int      nbits, len;
    uint8_t  buf[8 + CHUNK + 4];         /* boy, "IDAT", veri, CRC */
} png_t;

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

/* p[8]'den başlayan len baytın başına boyu ve türü, sonuna CRC'yi koyup yazar */
static void chunk(png_t *g, uint8_t *p, const char *type, int len) {
    uint32_t c = 0xFFFFFFFFu;
    be32(p, (uint32_t)len);
    memcpy(p + 4, type, 4);
    for (int i = 4; i < len + 8; i++) c = g->crc[(c ^ p[i]) & 255] ^ (c >> 8);
    be32(p + 8 + len, ~c);
    if (!g->bad && write(g->fd, p, len + 12) != len + 12) g->bad = 1;
}

static void put_byte(png_t *g, uint8_t b) {
    g->buf[8 + g->len++] = b;
    if (g->len == CHUNK) { chunk(g, g->buf, "IDAT", g->len); g->len = 0; }
}

static void put_bits(png_t *g, uint32_t v, int n) {
    g->bits |= v << g->nbits;
    for (g->nbits += n; g->nbits >= 8; g->nbits -= 8) { put_byte(g, (uint8_t)g->bits); g->bits >>= 8; }
}

/* Huffman kodu en yüksek bitten başlar */
static void put_code(png_t *g, uint32_t code, int n) {
    uint32_t r = 0;
    for (int i = 0; i < n; i++) r |= ((code >> i) & 1) << (n - 1 - i);
    put_bits(g, r, n);
}

static void put_sym(png_t *g, int s) {
    if (s < 144)      put_code(g, 0x30 + s, 8);
    else if (s < 256) put_code(g, 0x190 + s - 144, 9);
    else if (s < 280) put_code(g, s - 256, 7);
    else              put_code(g, 0xC0 + s - 280, 8);
}

/* Uzunluk ve uzaklık kodları (RFC 1951 3.2.5): her grupta 1 << (küme bitleri) kod vardır */
static void put_match(png_t *g, int len, int dist) {
    if (len == 258) put_sym(g, 285);
    else {
        int v = len - 3, e = 0;
        while ((v >> e) >= 8) e++;
        put_sym(g, 257 + e * 4 + (v >> e));
        put_bits(g, v & ((1 << e) - 1), e);
    }
    int v = dist - 1, e = 0;
    while ((v >> e) >= 4) e++;
    put_code(g, e * 2 + (v >> e), 5);
    put_bits(g, v & ((1 << e) - 1), e);
}

static int32_t cost(const uint8_t *p, int n) {
    int32_t s = 0;
    for (int i = 0; i < n; i++) s += p[i] < 128 ? p[i] : 256 - p[i];
    return s;
}

/* Satırları süzer (sola ya da yukarıya göre fark, hangisi küçükse) */
static void filter(const zui_surface_t *s, uint8_t *raw, uint8_t *tmp) {
    int n = s->w * 3;
    for (int32_t y = 0; y < s->h; y++) {
        const uint32_t *row = s->pixels + y * s->pitch, *up = y ? row - s->pitch : 0;
        uint8_t *out = raw + y * ROW_CAP(s->w);
        for (int i = 0; i < n; i++) {
            int sh = 16 - 8 * (i % 3), x = i / 3;
            uint8_t v = row[x] >> sh;
            out[1 + i] = v - (x ? (uint8_t)(row[x - 1] >> sh) : 0);
            tmp[i] = v - (up ? (uint8_t)(up[x] >> sh) : 0);
        }
        out[0] = 1;
        if (cost(tmp, n) <= cost(out + 1, n)) { out[0] = 2; memcpy(out + 1, tmp, n); }
    }
}

static void deflate(png_t *g, const uint8_t *in, int n, int32_t *last) {
    uint32_t a = 1, b = 0;
    for (int i = 0; i < HASH; i++) last[i] = -1;
    put_byte(g, 0x78);
    put_byte(g, 0x01);
    put_bits(g, 3, 3);                   /* son blok, sabit Huffman */
    for (int i = 0; i < n; ) {
        int len = 0, dist = 0;
        if (i + 3 < n) {
            uint32_t h = (in[i] | in[i + 1] << 8 | in[i + 2] << 16 | (uint32_t)in[i + 3] << 24) * 2654435761u >> 18;
            int32_t p = last[h];
            last[h] = i;
            if (p >= 0 && i - p <= WINDOW) {
                while (len < 258 && i + len < n && in[p + len] == in[i + len]) len++;
                dist = i - p;
            }
        }
        if (len < 4) { put_sym(g, in[i]); len = 1; }
        else put_match(g, len, dist);
        for (; len > 0; len--) { a = (a + in[i++]) % 65521; b = (b + a) % 65521; }
    }
    put_sym(g, 256);
    if (g->nbits) put_bits(g, 0, 8 - g->nbits);
    uint8_t sum[4];
    be32(sum, b << 16 | a);
    for (int i = 0; i < 4; i++) put_byte(g, sum[i]);
    if (g->len) chunk(g, g->buf, "IDAT", g->len);
}

int zui_png_save(const char *path, const zui_surface_t *s) {
    if (!s || !s->pixels || s->w <= 0 || s->h <= 0 || s->w > 4096 || s->h > 4096) { errno = EINVAL; return -1; }
    int size = ROW_CAP(s->w) * s->h;
    png_t *g = malloc(sizeof(*g));
    uint8_t *raw = malloc(size), *tmp = malloc(s->w * 3);
    int32_t *last = malloc(HASH * sizeof(*last));
    int r = -1;
    if (!g || !raw || !tmp || !last) { errno = ENOMEM; goto out; }
    memset(g, 0, sizeof(*g));
    if ((g->fd = creat(path)) < 0) goto out;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g->crc[i] = c;
    }
    static const uint8_t SIGN[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    uint8_t head[8 + 13 + 4] = { 0 }, end[12];
    be32(head + 8, (uint32_t)s->w);
    be32(head + 12, (uint32_t)s->h);
    head[16] = 8;                        /* kanal başına bit */
    head[17] = 2;                        /* RGB */
    g->bad = write(g->fd, SIGN, 8) != 8;
    chunk(g, head, "IHDR", 13);
    filter(s, raw, tmp);
    deflate(g, raw, size, last);
    chunk(g, end, "IEND", 0);
    int e = errno, bad = g->bad;
    if (close(g->fd) < 0 && !bad) { bad = 1; e = errno; }
    if (bad) unlink(path);               /* yarım resim kalmasın */
    errno = e;
    r = bad ? -1 : 0;
out:
    free(last);
    free(tmp);
    free(raw);
    free(g);
    return r;
}
