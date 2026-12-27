/* =============================================================================
 * ZeruX OS — zjpeg: JPEG çözücü çekirdeği (ITU-T T.81)
 * File: user_apps/libzui/zjpeg.c
 * =============================================================================
 * Akış:
 *   1. İşaretler okunur (DQT, DHT, SOF, DRI, EXIF, Adobe).
 *   2. Her SOS taraması Huffman ile çözülür.
 *        baseline   : blok hemen ters DCT'den geçip bileşen düzlemine yazılır
 *        progressive: katsayılar bellekte birikir, ters DCT en sonda yapılır
 *   3. Düzlemler çıktı boyutuna büyütülür, renge çevrilir, EXIF yönü uygulanır.
 *
 * Güvenlik: dosya güvenilmez veridir. Her okuma sınır denetimlidir, bütün
 * tablo indisleri doğrulanır, bozuk katsayılar işaretsiz aritmetikle işlenir
 * (taşma tanımsız davranış olmaz) ve verisi biten tarama hemen durdurulur.
 */
#include "zjpeg.h"
#include "string.h"
#include <stddef.h>

#define LOOK_BITS   9
#define MAX_COMPS   4
#define MAX_SCANS   256         /* binlerce boş tarama içeren dosya işlemciyi kilitlemesin */

typedef struct {
    uint8_t  valid;
    uint16_t look[1 << LOOK_BITS];     /* (uzunluk << 8) | simge; 0 = uzun kod */
    int32_t  maxcode[18];              /* uzunluğa göre en büyük kod, -1 = yok */
    int32_t  delta[17];                /* simge indisi = kod + delta */
    uint8_t  sym[256];
} huff_t;

typedef struct {
    uint8_t  id, h, v, tq;
    uint8_t  td, ta;                   /* bu taramadaki Huffman tabloları */
    uint8_t  qt_saved, seen;
    uint8_t  sx, sy;                   /* küçültme: blok 8>>sx, 8>>sy piksel */
    int32_t  pred;
    uint32_t bw, bh;                   /* bileşenin gerçek blok sayısı */
    uint32_t sw, sh;                   /* MCU'ya tamamlanmış blok sayısı */
    uint32_t cw, ch;                   /* düzlemdeki geçerli piksel boyutu */
    uint32_t stride;
    uint16_t qt[64];                   /* doğal sırada */
    uint8_t *plane;
    int16_t *coef;                     /* yalnızca progressive */
} comp_t;

typedef struct {
    const uint8_t *in;
    uint32_t len, pos;
    const zjpeg_opts_t *opts;

    /* bit okuyucu */
    uint32_t bits;                     /* sola dayalı */
    int      nbits;
    uint8_t  hit_marker;               /* entropi verisi bitti; sıfır bit üretiliyor */
    uint32_t fake_bits;                /* üretilen sıfırlardan tüketilen */

    uint16_t qt[4][64];
    uint8_t  qt_valid[4];
    huff_t   dc[4], ac[4];

    comp_t   comp[MAX_COMPS];
    int      ncomp;
    uint32_t width, height, mcux, mcuy;
    uint8_t  hmax, vmax, progressive, have_sof, have_jfif, damaged;
    int      adobe;                    /* -1 yok, yoksa transform değeri */
    int      orient;                   /* 1..8 */
    int      shift;                    /* küçültme: 1 << shift */
    uint32_t restart;

    /* tarama durumu */
    int      nscan, order[MAX_COMPS];
    int      ss, se, ah, al;
    uint32_t eobrun;
    int      scans;

    int16_t  block[64];
} dec_t;

static const uint8_t ZIGZAG[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

static inline uint32_t rd16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
static inline uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
static inline uint8_t  clamp8(int32_t v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

/* ── Bit okuyucu ────────────────────────────────────────────────────────── */

static void refill(dec_t *d) {
    while (d->nbits <= 24) {
        uint32_t b = 0;
        if (!d->hit_marker) {
            if (d->pos >= d->len) d->hit_marker = 1;
            else if (d->in[d->pos] != 0xFF) b = d->in[d->pos++];
            else {
                uint32_t q = d->pos + 1;
                while (q < d->len && d->in[q] == 0xFF) q++;      /* dolgu */
                if (q < d->len && d->in[q] == 0x00) { b = 0xFF; d->pos = q + 1; }
                else d->hit_marker = 1;                          /* gerçek işaret: pos yerinde kalır */
            }
        }
        if (d->hit_marker) d->fake_bits += 8;
        d->bits |= b << (24 - d->nbits);
        d->nbits += 8;
    }
}

/* Dosyada olmayan bitler tüketildi mi? (tampondaki sahte bitler sondadır) */
static inline int exhausted(const dec_t *d) { return d->hit_marker && (int)d->fake_bits > d->nbits; }

static inline uint32_t get_bits(dec_t *d, int n) {      /* n: 0..16 */
    if (n == 0) return 0;
    if (d->nbits < n) refill(d);
    uint32_t v = d->bits >> (32 - n);
    d->bits <<= n;
    d->nbits -= n;
    return v;
}

static inline int32_t extend(uint32_t v, int n) {
    return (n && v < (1u << (n - 1))) ? (int32_t)v - (int32_t)((1u << n) - 1) : (int32_t)v;
}

static void bits_reset(dec_t *d) {
    d->bits = 0; d->nbits = 0; d->hit_marker = 0; d->fake_bits = 0;
}

/* ── Huffman ────────────────────────────────────────────────────────────── */

static int huff_build(huff_t *h, const uint8_t *counts, const uint8_t *syms, int n) {
    h->valid = 0;
    memset(h->look, 0, sizeof(h->look));
    for (int i = 0; i < n; i++) h->sym[i] = syms[i];
    for (int i = n; i < 256; i++) h->sym[i] = 0;
    int32_t code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        int c = counts[l - 1];
        h->delta[l] = k - code;
        if (code + c > (1 << l)) return -1;             /* aşırı dolu ağaç */
        for (int i = 0; i < c; i++, code++, k++) {
            if (l > LOOK_BITS) continue;
            uint32_t from = (uint32_t)code << (LOOK_BITS - l);
            for (uint32_t j = 0; j < (1u << (LOOK_BITS - l)); j++)
                h->look[from + j] = (uint16_t)((l << 8) | h->sym[k]);
        }
        h->maxcode[l] = c ? code - 1 : -1;
        code <<= 1;
    }
    h->valid = 1;
    return 0;
}

static inline int huff_get(dec_t *d, const huff_t *h) {  /* simge | -1 */
    if (d->nbits < 16) refill(d);
    uint32_t e = h->look[d->bits >> (32 - LOOK_BITS)];
    if (e) {
        int l = (int)(e >> 8);
        d->bits <<= l; d->nbits -= l;
        return (int)(e & 0xFF);
    }
    for (int l = LOOK_BITS + 1; l <= 16; l++) {
        int32_t code = (int32_t)(d->bits >> (32 - l));
        if (h->maxcode[l] >= 0 && code <= h->maxcode[l]) {
            int32_t i = code + h->delta[l];
            if (i < 0 || i > 255) return -1;
            d->bits <<= l; d->nbits -= l;
            return h->sym[i];
        }
    }
    return -1;
}

/* ── Ters DCT (Loeffler-Ligtenberg-Moschytz, 13 bit sabit nokta) ─────────── */
/* Bozuk dosya aşırı büyük katsayı verebilir: toplama ve çarpma işaretsiz yapılır. */

#define C_0_298 2446u
#define C_0_390 3196u
#define C_0_541 4433u
#define C_0_765 6270u
#define C_0_899 7373u
#define C_1_175 9633u
#define C_1_501 12299u
#define C_1_847 15137u
#define C_1_961 16069u
#define C_2_053 16819u
#define C_2_562 20995u
#define C_3_072 25172u
#define DESCALE(x, n) ((uint32_t)((int32_t)((x) + (1u << ((n) - 1))) >> (n)))

static inline void idct_1d(const uint32_t in[8], uint32_t out[8], int n) {
    uint32_t z1 = (in[2] + in[6]) * C_0_541;
    uint32_t e2 = z1 - in[6] * C_1_847, e3 = z1 + in[2] * C_0_765;
    uint32_t e0 = (in[0] + in[4]) << 13, e1 = (in[0] - in[4]) << 13;
    uint32_t a0 = e0 + e3, a3 = e0 - e3, a1 = e1 + e2, a2 = e1 - e2;

    uint32_t t0 = in[7], t1 = in[5], t2 = in[3], t3 = in[1];
    uint32_t y1 = t0 + t3, y2 = t1 + t2, y3 = t0 + t2, y4 = t1 + t3;
    uint32_t y5 = (y3 + y4) * C_1_175;
    t0 *= C_0_298; t1 *= C_2_053; t2 *= C_3_072; t3 *= C_1_501;
    y1 = 0u - y1 * C_0_899; y2 = 0u - y2 * C_2_562;
    y3 = y5 - y3 * C_1_961; y4 = y5 - y4 * C_0_390;
    t0 += y1 + y3; t1 += y2 + y4; t2 += y2 + y3; t3 += y1 + y4;

    out[0] = DESCALE(a0 + t3, n); out[7] = DESCALE(a0 - t3, n);
    out[1] = DESCALE(a1 + t2, n); out[6] = DESCALE(a1 - t2, n);
    out[2] = DESCALE(a2 + t1, n); out[5] = DESCALE(a2 - t1, n);
    out[3] = DESCALE(a3 + t0, n); out[4] = DESCALE(a3 - t0, n);
}

/* Bloku açar ve düzleme yazar; sx/sy küçültmesinde pikseller kutu ortalamasıdır. */
static void put_block(const int16_t *c, const uint16_t *q, uint8_t *dst, uint32_t stride, int sx, int sy) {
    int ac = 0;
    if (!(sx == 3 && sy == 3))                    /* 1/8: ortalama yalnızca DC'dir */
        for (int i = 1; i < 64; i++) if (c[i]) { ac = 1; break; }
    if (!ac) {
        int32_t dc = (int32_t)DESCALE((uint32_t)c[0] * q[0], 3) + 128;
        uint8_t v = clamp8(dc);
        for (int y = 0; y < (8 >> sy); y++)
            for (int x = 0; x < (8 >> sx); x++) dst[(uint32_t)y * stride + (uint32_t)x] = v;
        return;
    }

    uint32_t ws[64], in[8], out[8];
    uint8_t px[64];
    for (int x = 0; x < 8; x++) {
        if (!(c[8 + x] | c[16 + x] | c[24 + x] | c[32 + x] | c[40 + x] | c[48 + x] | c[56 + x])) {
            uint32_t v = ((uint32_t)c[x] * q[x]) << 2;
            for (int y = 0; y < 8; y++) ws[y * 8 + x] = v;
            continue;
        }
        for (int y = 0; y < 8; y++) in[y] = (uint32_t)c[y * 8 + x] * q[y * 8 + x];
        idct_1d(in, out, 13 - 2);
        for (int y = 0; y < 8; y++) ws[y * 8 + x] = out[y];
    }
    int full = !sx && !sy;
    for (int y = 0; y < 8; y++) {
        idct_1d(ws + y * 8, out, 13 + 2 + 3);
        uint8_t *row = full ? dst + (uint32_t)y * stride : px + y * 8;
        for (int x = 0; x < 8; x++) {
            int32_t s = (int32_t)out[x];
            row[x] = s < -128 ? 0 : s > 127 ? 255 : (uint8_t)(s + 128);
        }
    }
    if (full) return;

    int bw = 1 << sx, bh = 1 << sy, sh = sx + sy;
    for (int y = 0; y < (8 >> sy); y++) {
        for (int x = 0; x < (8 >> sx); x++) {
            uint32_t sum = (1u << sh) >> 1;
            for (int j = 0; j < bh; j++)
                for (int i = 0; i < bw; i++) sum += px[(y * bh + j) * 8 + x * bw + i];
            dst[(uint32_t)y * stride + (uint32_t)x] = (uint8_t)(sum >> sh);
        }
    }
}

/* ── Blok çözücüler (0 | -1: veri bozuk) ────────────────────────────────── */

static int decode_dc_diff(dec_t *d, comp_t *c) {
    int s = huff_get(d, &d->dc[c->td]);
    if (s < 0 || s > 15) return -1;
    c->pred = (int16_t)(c->pred + extend(get_bits(d, s), s));
    return 0;
}

static int block_baseline(dec_t *d, comp_t *c, int16_t *b) {
    if (decode_dc_diff(d, c) < 0) return -1;
    b[0] = (int16_t)c->pred;
    const huff_t *ac = &d->ac[c->ta];
    for (int k = 1; k < 64; ) {
        int rs = huff_get(d, ac);
        if (rs < 0) return -1;
        int r = rs >> 4, s = rs & 15;
        if (s == 0) { if (r != 15) break; k += 16; continue; }
        k += r;
        if (k > 63) return -1;
        b[ZIGZAG[k++]] = (int16_t)extend(get_bits(d, s), s);
    }
    return 0;
}

static int block_dc_first(dec_t *d, comp_t *c, int16_t *b) {
    if (decode_dc_diff(d, c) < 0) return -1;
    b[0] = (int16_t)((uint32_t)c->pred << d->al);
    return 0;
}

static int block_dc_refine(dec_t *d, comp_t *c, int16_t *b) {
    (void)c;
    if (get_bits(d, 1)) b[0] = (int16_t)(b[0] | (1 << d->al));
    return 0;
}

static int block_ac_first(dec_t *d, comp_t *c, int16_t *b) {
    if (d->eobrun) { d->eobrun--; return 0; }
    const huff_t *ac = &d->ac[c->ta];
    for (int k = d->ss; k <= d->se; ) {
        int rs = huff_get(d, ac);
        if (rs < 0) return -1;
        int r = rs >> 4, s = rs & 15;
        if (s == 0) {
            if (r == 15) { k += 16; continue; }
            d->eobrun = (1u << r) - 1 + get_bits(d, r);
            break;
        }
        k += r;
        if (k > d->se) return -1;
        b[ZIGZAG[k++]] = (int16_t)((uint32_t)extend(get_bits(d, s), s) << d->al);
    }
    return 0;
}

static inline void refine_coef(dec_t *d, int16_t *p, int bit) {
    if (get_bits(d, 1) && !(*p & bit)) *p = (int16_t)(*p + (*p > 0 ? bit : -bit));
}

static int block_ac_refine(dec_t *d, comp_t *c, int16_t *b) {
    const int bit = 1 << d->al;
    int k = d->ss;
    if (d->eobrun == 0) {
        const huff_t *ac = &d->ac[c->ta];
        while (k <= d->se) {
            int rs = huff_get(d, ac);
            if (rs < 0) return -1;
            int r = rs >> 4, s = rs & 15, val = 0;
            if (s == 0) {
                if (r != 15) { d->eobrun = (1u << r) + get_bits(d, r); break; }
            } else {
                if (s != 1) return -1;
                val = get_bits(d, 1) ? bit : -bit;
            }
            /* r tane sıfır atla; yolda rastlanan sıfır dışı katsayılar birer bit alır */
            for (; k <= d->se; k++) {
                int16_t *p = &b[ZIGZAG[k]];
                if (*p) { refine_coef(d, p, bit); continue; }
                if (r-- == 0) { if (val) *p = (int16_t)val; k++; break; }
            }
        }
    }
    if (d->eobrun) {
        for (; k <= d->se; k++) {
            int16_t *p = &b[ZIGZAG[k]];
            if (*p) refine_coef(d, p, bit);
        }
        d->eobrun--;
    }
    return 0;
}

/* ── Tarama ─────────────────────────────────────────────────────────────── */

/* Sıradaki işarete git; RSTn ise tüket. 1: sürdürülebilir, 0: tarama bitti */
static int next_restart(dec_t *d) {
    uint32_t p = d->pos;
    while (p + 1 < d->len) {
        if (d->in[p] != 0xFF) { p++; continue; }
        uint8_t m = d->in[p + 1];
        if (m == 0x00) { p += 2; continue; }
        if (m == 0xFF) { p++; continue; }
        if (m < 0xD0 || m > 0xD7) { d->pos = p; return 0; }
        d->pos = p + 2;
        bits_reset(d);
        d->eobrun = 0;
        for (int i = 0; i < d->ncomp; i++) d->comp[i].pred = 0;
        return 1;
    }
    d->pos = d->len;
    return 0;
}

static int one_block(dec_t *d, comp_t *c, uint32_t bx, uint32_t by, int (*fn)(dec_t *, comp_t *, int16_t *)) {
    if (d->progressive) return fn(d, c, c->coef + ((uint32_t)by * c->sw + bx) * 64u);
    memset(d->block, 0, sizeof(d->block));
    int r = fn(d, c, d->block);
    if (r < 0) return r;
    put_block(d->block, c->qt, c->plane + by * (8u >> c->sy) * c->stride + bx * (8u >> c->sx), c->stride, c->sx, c->sy);
    return 0;
}

static void decode_scan(dec_t *d) {
    int (*fn)(dec_t *, comp_t *, int16_t *);
    if (!d->progressive)  fn = block_baseline;
    else if (d->ss == 0)  fn = d->ah ? block_dc_refine : block_dc_first;
    else                  fn = d->ah ? block_ac_refine : block_ac_first;

    bits_reset(d);
    d->eobrun = 0;
    for (int i = 0; i < d->ncomp; i++) d->comp[i].pred = 0;

    /* Tek bileşenli taramada MCU bir bloktur ve dolgu blokları kodlanmaz */
    comp_t *only = d->nscan == 1 ? &d->comp[d->order[0]] : NULL;
    uint32_t nx = only ? only->bw : d->mcux, ny = only ? only->bh : d->mcuy;
    uint32_t left = d->restart;

    for (uint32_t my = 0; my < ny; my++) {
        for (uint32_t mx = 0; mx < nx; mx++) {
            if (d->restart && left == 0) {
                if (!next_restart(d)) { d->damaged = 1; return; }
                left = d->restart;
            }
            int bad = 0;
            if (only) bad = one_block(d, only, mx, my, fn) < 0;
            else for (int i = 0; i < d->nscan && !bad; i++) {
                comp_t *c = &d->comp[d->order[i]];
                for (uint32_t v = 0; v < c->v && !bad; v++)
                    for (uint32_t h = 0; h < c->h && !bad; h++)
                        bad = one_block(d, c, mx * c->h + h, my * c->v + v, fn) < 0;
            }
            left--;
            if (!bad && !exhausted(d)) continue;

            d->damaged = 1;
            if (!d->restart) return;
            /* Bu aralığın kalanı kayıp: sonraki RST'den sürdür */
            uint32_t skip = left;
            while (skip && mx + 1 < nx) { mx++; skip--; }
            while (skip && my + 1 < ny) {
                uint32_t step = skip < nx ? skip : nx;
                my++; mx = step - 1; skip -= step;
            }
            left = 0;
        }
    }
}

/* ── İşaret bölümleri ───────────────────────────────────────────────────── */

static zjpeg_status_t read_dqt(dec_t *d, const uint8_t *p, uint32_t n) {
    while (n) {
        int wide = p[0] >> 4, id = p[0] & 15;
        uint32_t need = 1 + (wide ? 128u : 64u);
        if (wide > 1 || id > 3 || n < need) return ZJPEG_ERR_CORRUPT;
        for (int i = 0; i < 64; i++)
            d->qt[id][ZIGZAG[i]] = (uint16_t)(wide ? rd16(p + 1 + i * 2) : p[1 + i]);
        d->qt_valid[id] = 1;
        p += need; n -= need;
    }
    return ZJPEG_OK;
}

static zjpeg_status_t read_dht(dec_t *d, const uint8_t *p, uint32_t n) {
    while (n) {
        if (n < 17) return ZJPEG_ERR_CORRUPT;
        int cls = p[0] >> 4, id = p[0] & 15;
        uint32_t total = 0;
        for (int i = 0; i < 16; i++) total += p[1 + i];
        if (cls > 1 || id > 3 || total > 256 || n < 17 + total) return ZJPEG_ERR_CORRUPT;
        if (huff_build(cls ? &d->ac[id] : &d->dc[id], p + 1, p + 17, (int)total) < 0) return ZJPEG_ERR_CORRUPT;
        p += 17 + total; n -= 17 + total;
    }
    return ZJPEG_OK;
}

static zjpeg_status_t read_sof(dec_t *d, const uint8_t *p, uint32_t n) {
    if (d->have_sof || n < 6) return ZJPEG_ERR_CORRUPT;
    if (p[0] != 8) return ZJPEG_ERR_UNSUPPORTED;
    d->height = rd16(p + 1);
    d->width  = rd16(p + 3);
    d->ncomp  = p[5];
    if (d->height == 0) return ZJPEG_ERR_UNSUPPORTED;              /* boyu sonradan bildiren DNL */
    if (d->width == 0 || (d->ncomp != 1 && d->ncomp != 3 && d->ncomp != 4) ||
        n < 6 + 3 * (uint32_t)d->ncomp) return ZJPEG_ERR_CORRUPT;
    if (d->width > ZJPEG_MAX_DIM || d->height > ZJPEG_MAX_DIM) return ZJPEG_ERR_TOO_BIG;
    d->hmax = d->vmax = 1;
    for (int i = 0; i < d->ncomp; i++) {
        comp_t *c = &d->comp[i];
        c->id = p[6 + i * 3];
        c->h  = p[7 + i * 3] >> 4;
        c->v  = p[7 + i * 3] & 15;
        c->tq = p[8 + i * 3];
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4 || c->tq > 3) return ZJPEG_ERR_CORRUPT;
        for (int k = 0; k < i; k++) if (d->comp[k].id == c->id) return ZJPEG_ERR_CORRUPT;
        if (c->h > d->hmax) d->hmax = c->h;
        if (c->v > d->vmax) d->vmax = c->v;
    }
    d->mcux = div_up(d->width,  8u * d->hmax);
    d->mcuy = div_up(d->height, 8u * d->vmax);
    d->have_sof = 1;
    return ZJPEG_OK;
}

/* EXIF 0. dizinindeki yön etiketi (0x0112) */
static void read_exif(dec_t *d, const uint8_t *p, uint32_t n) {
    static const char sig[6] = { 'E', 'x', 'i', 'f', 0, 0 };
    if (n < 14) return;
    for (int i = 0; i < 6; i++) if (p[i] != (uint8_t)sig[i]) return;
    p += 6; n -= 6;
    int le = p[0] == 'I';
    if (p[0] != p[1] || (p[0] != 'I' && p[0] != 'M')) return;
#define E16(o) (le ? (uint32_t)(p[o] | (p[(o) + 1] << 8)) : rd16(p + (o)))
    uint32_t off = le ? E16(4) | (E16(6) << 16) : (E16(4) << 16) | E16(6);
    if (off > n || n - off < 2) return;
    uint32_t cnt = E16(off);
    off += 2;
    for (uint32_t i = 0; i < cnt && n - off >= 12; i++, off += 12) {
        if (E16(off) != 0x0112) continue;
        uint32_t v = E16(off + 8);
        if (E16(off + 2) == 3 && v >= 1 && v <= 8) d->orient = (int)v;
        return;
    }
#undef E16
}

static void read_app(dec_t *d, uint8_t m, const uint8_t *p, uint32_t n) {
    if (m == 0xE0 && n >= 5 && p[0] == 'J' && p[1] == 'F' && p[2] == 'I' && p[3] == 'F') d->have_jfif = 1;
    if (m == 0xE1) read_exif(d, p, n);
    if (m == 0xEE && n >= 12 && p[0] == 'A' && p[1] == 'd' && p[2] == 'o' && p[3] == 'b' && p[4] == 'e') d->adobe = p[11];
}

static uint32_t out_w(const dec_t *d, int shift) { return div_up(d->width,  1u << shift); }
static uint32_t out_h(const dec_t *d, int shift) { return div_up(d->height, 1u << shift); }

/* Küçültme oranını seçer, düzlemleri ve katsayı alanını ayırır */
static zjpeg_status_t setup(dec_t *d) {
    uint32_t mw = d->opts->max_w, mh = d->opts->max_h;
    if (d->orient >= 5) { uint32_t t = mw; mw = mh; mh = t; }
    d->shift = 0;
    while (d->shift < 3 && ((mw && out_w(d, d->shift) > mw) || (mh && out_h(d, d->shift) > mh))) d->shift++;
    if (out_w(d, d->shift) * out_h(d, d->shift) > ZJPEG_MAX_PIXELS) return ZJPEG_ERR_TOO_BIG;

    for (int i = 0; i < d->ncomp; i++) {
        comp_t *c = &d->comp[i];
        /* Zaten yarım çözünürlükteki renk düzlemini bir kez daha küçültüp büyütme */
        c->sx = c->sy = (uint8_t)d->shift;
        if (d->hmax == c->h * 2 && c->sx) c->sx--;
        else if (d->hmax == c->h * 4) c->sx = (uint8_t)(c->sx > 2 ? c->sx - 2 : 0);
        if (d->vmax == c->v * 2 && c->sy) c->sy--;
        else if (d->vmax == c->v * 4) c->sy = (uint8_t)(c->sy > 2 ? c->sy - 2 : 0);

        uint32_t pw = div_up(d->width * c->h, d->hmax), ph = div_up(d->height * c->v, d->vmax);
        c->bw = div_up(pw, 8);
        c->bh = div_up(ph, 8);
        c->cw = div_up(pw, 1u << c->sx);
        c->ch = div_up(ph, 1u << c->sy);
        c->sw = d->mcux * c->h;
        c->sh = d->mcuy * c->v;
        c->stride = c->sw * (8u >> c->sx);

        uint64_t plane = (uint64_t)c->stride * (c->sh * (8u >> c->sy));
        uint64_t coef  = (uint64_t)c->sw * c->sh * 128u;
        if (plane > 0x7FFFFFFFu || coef > 0x7FFFFFFFu) return ZJPEG_ERR_TOO_BIG;
        c->plane = (uint8_t *)d->opts->alloc((uint32_t)plane);
        if (!c->plane) return ZJPEG_ERR_NO_MEMORY;
        memset(c->plane, 128, (uint32_t)plane);               /* eksik bölge gri kalır */
        if (d->progressive) {
            c->coef = (int16_t *)d->opts->alloc((uint32_t)coef);
            if (!c->coef) return ZJPEG_ERR_NO_MEMORY;
            memset(c->coef, 0, (uint32_t)coef);
        }
    }
    return ZJPEG_OK;
}

static zjpeg_status_t read_sos(dec_t *d, const uint8_t *p, uint32_t n) {
    if (!d->have_sof || n < 1) return ZJPEG_ERR_CORRUPT;
    int ns = p[0];
    if (ns < 1 || ns > d->ncomp || n < 4 + 2 * (uint32_t)ns) return ZJPEG_ERR_CORRUPT;
    d->nscan = ns;
    d->ss = p[1 + ns * 2]; d->se = p[2 + ns * 2];
    d->ah = p[3 + ns * 2] >> 4; d->al = p[3 + ns * 2] & 15;
    if (!d->progressive) { d->ss = 0; d->se = 63; d->ah = d->al = 0; }
    else if (d->se > 63 || d->ss > d->se || d->al > 13 || (d->ah && d->ah != d->al + 1) ||
             (d->ss == 0 && d->se != 0) || (d->ss > 0 && ns != 1)) return ZJPEG_ERR_CORRUPT;

    uint32_t used = 0;
    for (int i = 0; i < ns; i++) {
        int k = 0;
        while (k < d->ncomp && d->comp[k].id != p[1 + i * 2]) k++;
        if (k == d->ncomp || (used & (1u << k))) return ZJPEG_ERR_CORRUPT;
        used |= 1u << k;
        comp_t *c = &d->comp[k];
        d->order[i] = k;
        c->td = p[2 + i * 2] >> 4;
        c->ta = p[2 + i * 2] & 15;
        if (c->td > 3 || c->ta > 3) return ZJPEG_ERR_CORRUPT;
        int need_dc = !d->progressive || (d->ss == 0 && d->ah == 0);
        int need_ac = !d->progressive || d->ss > 0;
        if ((need_dc && !d->dc[c->td].valid) || (need_ac && !d->ac[c->ta].valid)) return ZJPEG_ERR_CORRUPT;
        if (!c->qt_saved) {                       /* tablo sonraki taramada değişebilir */
            if (!d->qt_valid[c->tq]) return ZJPEG_ERR_CORRUPT;
            for (int q = 0; q < 64; q++) c->qt[q] = d->qt[c->tq][q];
            c->qt_saved = 1;
        }
    }
    if (!d->comp[0].plane) {
        zjpeg_status_t st = setup(d);
        if (st != ZJPEG_OK) return st;
    }
    for (int i = 0; i < ns; i++) d->comp[d->order[i]].seen = 1;
    return ZJPEG_OK;
}

/* Dosyayı baştan sona yürür */
static zjpeg_status_t parse(dec_t *d) {
    if (!zjpeg_probe(d->in, d->len)) return ZJPEG_ERR_NOT_JPEG;
    d->pos = 2;
    for (;;) {
        while (d->pos < d->len && d->in[d->pos] != 0xFF) d->pos++;       /* artık veriyi atla */
        while (d->pos < d->len && d->in[d->pos] == 0xFF) d->pos++;
        if (d->pos >= d->len) { d->damaged = 1; break; }                 /* EOI yok */
        uint8_t m = d->in[d->pos++];
        if (m == 0xD9) break;
        if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) continue;

        zjpeg_status_t st = ZJPEG_ERR_CORRUPT;
        uint32_t seg = d->len - d->pos >= 2 ? rd16(d->in + d->pos) : 0;
        if (seg >= 2 && seg <= d->len - d->pos) {
            const uint8_t *p = d->in + d->pos + 2;
            uint32_t n = seg - 2;
            d->pos += seg;
            st = ZJPEG_OK;
            if (m == 0xDB) st = read_dqt(d, p, n);
            else if (m == 0xC4) st = read_dht(d, p, n);
            else if (m == 0xC0 || m == 0xC1 || m == 0xC2) { d->progressive = m == 0xC2; st = read_sof(d, p, n); }
            else if (m >= 0xC3 && m <= 0xCF) st = ZJPEG_ERR_UNSUPPORTED;
            else if (m == 0xDD) { if (n >= 2) d->restart = rd16(p); else st = ZJPEG_ERR_CORRUPT; }
            else if (m >= 0xE0 && m <= 0xEF) read_app(d, m, p, n);
            else if (m == 0xDA) {
                if (++d->scans > MAX_SCANS) { d->damaged = 1; break; }
                st = read_sos(d, p, n);
                if (st == ZJPEG_OK) decode_scan(d);
            }
        }
        if (st == ZJPEG_OK) continue;
        /* Görüntünün bir kısmı açıldıysa onu göster */
        if (d->comp[0].seen && st != ZJPEG_ERR_NO_MEMORY) { d->damaged = 1; break; }
        return st;
    }
    if (!d->have_sof || !d->comp[0].seen) return ZJPEG_ERR_CORRUPT;
    for (int i = 0; i < d->ncomp; i++) if (!d->comp[i].seen) d->damaged = 1;
    return ZJPEG_OK;
}

/* ── Büyütme ve renk ────────────────────────────────────────────────────── */

/* Çıktının y. satırı için bileşenin w piksellik satırını üretir. 2 kat büyütme
 * üçgen süzgeçle (3/4 + 1/4), ötekiler en yakın örnekle yapılır. */
static void comp_row(const dec_t *d, const comp_t *c, uint32_t y, uint32_t w, uint8_t *out) {
    uint32_t nx = (uint32_t)c->h << d->shift, dx = (uint32_t)d->hmax << c->sx;   /* düzlem/çıktı oranı */
    uint32_t ny = (uint32_t)c->v << d->shift, dy = (uint32_t)d->vmax << c->sy;
    uint32_t r = y * ny / dy;
    if (r >= c->ch) r = c->ch - 1;
    const uint8_t *a = c->plane + r * c->stride;

    if (dx == nx && (dy == ny || dy != ny * 2)) { for (uint32_t x = 0; x < w; x++) out[x] = a[x < c->cw ? x : c->cw - 1]; return; }

    if (dx == nx * 2 && dy == ny && c->cw > 2) {                  /* 4:2:2 */
        uint32_t last = c->cw - 1;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t i = x >> 1;
            if (i > last) i = last;
            if (x & 1) out[x] = i == last ? a[i] : (uint8_t)((a[i] * 3u + a[i + 1] + 2) >> 2);
            else       out[x] = i == 0    ? a[0] : (uint8_t)((a[i] * 3u + a[i - 1] + 1) >> 2);
        }
        return;
    }
    if (dy == ny * 2 && (dx == nx * 2 || dx == nx)) {
        uint32_t o = (y & 1) ? (r + 1 < c->ch ? r + 1 : r) : (r ? r - 1 : 0);
        const uint8_t *b = c->plane + o * c->stride;              /* en yakın komşu satır */
        uint32_t last = c->cw - 1;
        if (dx == nx) {                                           /* 4:4:0 */
            uint32_t bias = (y & 1) ? 2 : 1;
            for (uint32_t x = 0; x < w; x++) { uint32_t i = x < last ? x : last; out[x] = (uint8_t)((a[i] * 3u + b[i] + bias) >> 2); }
            return;
        }
        if (c->cw > 2) {                                          /* 4:2:0 */
            for (uint32_t x = 0; x < w; x++) {
                uint32_t i = x >> 1;
                if (i > last) i = last;
                uint32_t s = a[i] * 3u + b[i], t;
                if (x & 1) { t = i == last ? s : a[i + 1] * 3u + b[i + 1]; out[x] = (uint8_t)((s * 3 + t + 7) >> 4); }
                else       { t = i == 0    ? s : a[i - 1] * 3u + b[i - 1]; out[x] = (uint8_t)((s * 3 + t + 8) >> 4); }
            }
            return;
        }
    }
    for (uint32_t x = 0; x < w; x++) {
        uint32_t i = x * nx / dx;
        out[x] = a[i < c->cw ? i : c->cw - 1];
    }
}

static inline uint32_t mul255(uint32_t a, uint32_t b) { uint32_t t = a * b + 128; return (t + (t >> 8)) >> 8; }

static void color_row(const dec_t *d, uint8_t *ln, uint32_t w, uint32_t *out) {
    const uint8_t *c0 = ln, *c1 = ln + w, *c2 = ln + 2 * w, *c3 = ln + 3 * w;
    int ycc;
    if (d->ncomp == 4) ycc = d->adobe == 2;
    else if (d->adobe >= 0) ycc = d->adobe != 0;
    else ycc = d->have_jfif || !(d->comp[0].id == 'R' && d->ncomp == 3 && d->comp[1].id == 'G' && d->comp[2].id == 'B');

    for (uint32_t x = 0; x < w; x++) {
        uint32_t r, g, b;
        if (d->ncomp == 1) { r = g = b = c0[x]; }
        else if (ycc) {
            int32_t yy = c0[x], cb = (int32_t)c1[x] - 128, cr = (int32_t)c2[x] - 128;
            r = clamp8(yy + ((91881 * cr + 32768) >> 16));
            g = clamp8(yy + ((-22554 * cb - 46802 * cr + 32768) >> 16));
            b = clamp8(yy + ((116130 * cb + 32768) >> 16));
        } else { r = c0[x]; g = c1[x]; b = c2[x]; }
        if (d->ncomp == 4) {
            uint32_t k = c3[x];
            if (ycc) { r = 255 - r; g = 255 - g; b = 255 - b; }   /* YCCK -> dosyadaki CMY */
            /* Adobe, CMYK'yi ters yazar (255 = mürekkep yok) */
            if (d->adobe < 0) { r = 255 - r; g = 255 - g; b = 255 - b; k = 255 - k; }
            r = mul255(r, k); g = mul255(g, k); b = mul255(b, k);
        }
        out[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
    }
}

static zjpeg_status_t render(dec_t *d, zjpeg_image_t *out) {
    uint32_t w = out_w(d, d->shift), h = out_h(d, d->shift);
    int swap = d->orient >= 5;
    uint32_t ow = swap ? h : w, oh = swap ? w : h;

    uint8_t  *ln  = (uint8_t *)d->opts->alloc(w * (uint32_t)d->ncomp);
    uint32_t *row = (uint32_t *)d->opts->alloc(w * 4u);
    uint32_t *px  = (uint32_t *)d->opts->alloc(w * h * 4u);
    if (!ln || !row || !px) {
        if (ln) d->opts->release(ln);
        if (row) d->opts->release(row);
        if (px) d->opts->release(px);
        return ZJPEG_ERR_NO_MEMORY;
    }

    /* EXIF yönü: çıktı adresi x'te step, y'de row_step ilerler */
    int32_t base = 0, step = 1, row_step = (int32_t)ow;
    switch (d->orient) {
        case 2: base = (int32_t)ow - 1; step = -1; break;
        case 3: base = (int32_t)(ow * oh) - 1; step = -1; row_step = -(int32_t)ow; break;
        case 4: base = (int32_t)(ow * (oh - 1)); row_step = -(int32_t)ow; break;
        case 5: step = (int32_t)ow; row_step = 1; break;
        case 6: base = (int32_t)ow - 1; step = (int32_t)ow; row_step = -1; break;
        case 7: base = (int32_t)(ow * oh) - 1; step = -(int32_t)ow; row_step = -1; break;
        case 8: base = (int32_t)(ow * (oh - 1)); step = -(int32_t)ow; row_step = 1; break;
        default: break;
    }
    for (uint32_t y = 0; y < h; y++) {
        for (int i = 0; i < d->ncomp; i++) comp_row(d, &d->comp[i], y, w, ln + (uint32_t)i * w);
        int32_t at = base + (int32_t)y * row_step;
        if (step == 1) { color_row(d, ln, w, px + at); continue; }
        color_row(d, ln, w, row);
        for (uint32_t x = 0; x < w; x++) px[at + (int32_t)x * step] = row[x];
    }
    d->opts->release(ln);
    d->opts->release(row);
    out->pixels = px;
    out->width  = ow;
    out->height = oh;
    return ZJPEG_OK;
}

/* ── Dışa açık işlevler ─────────────────────────────────────────────────── */

int zjpeg_probe(const uint8_t *data, uint32_t len) {
    return data && len >= 4 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
}

static void fill_info(const dec_t *d, zjpeg_image_t *out) {
    out->orig_width  = d->width;
    out->orig_height = d->height;
    out->progressive = d->progressive;
    out->damaged     = d->damaged;
    out->scale       = (uint8_t)(1u << d->shift);
}

zjpeg_status_t zjpeg_info(const uint8_t *data, uint32_t len, zjpeg_image_t *out) {
    if (!out) return ZJPEG_ERR_CORRUPT;
    memset(out, 0, sizeof(*out));
    if (!zjpeg_probe(data, len)) return ZJPEG_ERR_NOT_JPEG;
    /* Bütün çözücü durumu yerine yalnızca SOF aranır: bellek ayırmaz */
    uint32_t pos = 2;
    while (pos + 4 <= len) {
        if (data[pos] != 0xFF) { pos++; continue; }
        uint8_t m = data[pos + 1];
        if (m == 0xFF) { pos++; continue; }
        if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD8)) { pos += 2; continue; }
        if (m == 0xD9 || m == 0xDA) break;
        uint32_t seg = rd16(data + pos + 2);
        if (seg < 2 || seg > len - pos - 2) break;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (m > 0xC2) return ZJPEG_ERR_UNSUPPORTED;
            if (seg < 8) break;
            out->orig_height = rd16(data + pos + 5);
            out->orig_width  = rd16(data + pos + 7);
            out->progressive = m == 0xC2;
            return out->orig_width && out->orig_height ? ZJPEG_OK : ZJPEG_ERR_CORRUPT;
        }
        pos += 2 + seg;
    }
    return ZJPEG_ERR_CORRUPT;
}

zjpeg_status_t zjpeg_decode(const uint8_t *data, uint32_t len, const zjpeg_opts_t *opts, zjpeg_image_t *out) {
    if (!out) return ZJPEG_ERR_CORRUPT;
    memset(out, 0, sizeof(*out));
    if (!opts || !opts->alloc || !opts->release) return ZJPEG_ERR_NO_MEMORY;
    if (!zjpeg_probe(data, len)) return ZJPEG_ERR_NOT_JPEG;

    dec_t *d = (dec_t *)opts->alloc(sizeof(dec_t));
    if (!d) return ZJPEG_ERR_NO_MEMORY;
    memset(d, 0, sizeof(*d));
    d->in = data; d->len = len; d->opts = opts;
    d->adobe = -1; d->orient = 1;

    zjpeg_status_t st = parse(d);
    for (int i = 0; i < d->ncomp && i < MAX_COMPS; i++) {
        comp_t *c = &d->comp[i];
        if (!c->coef) continue;
        if (st == ZJPEG_OK && c->seen) {
            for (uint32_t by = 0; by < c->sh; by++)
                for (uint32_t bx = 0; bx < c->sw; bx++)
                    put_block(c->coef + (by * c->sw + bx) * 64u, c->qt,
                              c->plane + by * (8u >> c->sy) * c->stride + bx * (8u >> c->sx), c->stride, c->sx, c->sy);
        }
        opts->release(c->coef);          /* çıktı ayrılmadan önce yer açılsın */
        c->coef = NULL;
    }
    if (st == ZJPEG_OK) st = render(d, out);
    for (int i = 0; i < MAX_COMPS; i++) if (d->comp[i].plane) opts->release(d->comp[i].plane);
    if (st == ZJPEG_OK) fill_info(d, out);
    opts->release(d);
    return st;
}
