/* =============================================================================
 * ZeruX OS — libsound: MP3 çözücü (MPEG 1/2/2.5 Layer III), tam sayı
 * File: user_apps/libsound/zs_mp3.c
 * =============================================================================
 * Kaynak: ISO/IEC 11172-3 ve 13818-3. Bir çerçevenin yolu:
 *   başlık -> yan bilgi -> ölçek katsayıları -> Huffman -> geri nicemleme -> stereo ->
 *   kısa blok sıralama -> örtüşme azaltma -> IMDCT -> çok fazlı sentez -> 16 bit
 *
 * Sayılar Q25'tir (tam ölçek 1.0 = 2^25). Bozuk dosya aşırı büyük değer üretebildiğinden
 * her aşamanın girişi sınırlanır: |x| <= 2^28 iken aşağıdaki 64 bit toplamların hiçbiri
 * taşamaz. Dönüşümler tanımlarındaki gibi (hızlı DCT'siz) hesaplanır: i3 sınıfı bir
 * işlemcide bile yükü yüzde birkaçı geçmez ve doğruluğu kolay denetlenir.
 */
#include "zs_internal.h"
#include "zs_tables.h"

#define FRAME_MAX   1441u                /* 320 kbit/s, 32 kHz */
#define RESERVOIR   511u                 /* ana veri en çok bu kadar geriden başlar */
#define SCAN_MAX    (1u << 20)           /* ilk çerçeve bu kadar bayt içinde bulunmalı */
#define LIMIT       (1 << 28)

typedef struct { const uint8_t *p; uint32_t pos, end; } bits_t;       /* bit cinsinden */

typedef struct {
    uint32_t part23, big, gain, compress, tables[3], region[2], sub_gain[3];
    uint8_t  type, mixed, preflag, scale, quad_b, reuse;
    uint8_t  nlong, nshort;              /* bant sayıları; kısa bantlar pencere başına sayılır */
    const uint8_t *band;                 /* bant genişlikleri, 0 ile biter */
} granule_t;

typedef struct {
    zs_dec_t d;
    uint8_t  in[2 * FRAME_MAX + 64];
    uint32_t in_at, in_len;
    int      eof, io_error, locked, started;
    uint32_t key;                        /* akış boyunca değişmeyen başlık bitleri */

    uint8_t  main[RESERVOIR + FRAME_MAX];
    uint32_t main_len;

    uint8_t  scf[2][40], ist[2][40];     /* ham katsayılar (sonraki granül kullanabilir), yoğunluk konumları */
    int16_t  is[576];
    int32_t  xr[2][576], tmp[576];
    int32_t  over[2][576];               /* IMDCT'nin sonraki granüle taşan yarısı */
    int32_t  v[2][1024];                 /* sentez süzgecinin geçmişi */
    uint32_t v_at;

    int16_t  pcm[1152 * 2];
    uint32_t pcm_at, pcm_len;            /* kare */
} mp3_t;

static inline int32_t clampi(int64_t v, int32_t lim) { return v > lim ? lim : v < -lim ? -lim : (int32_t)v; }
static inline int32_t mul30(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 30); }

/* ── Bit okuma: verinin sonundan ötesi sıfır okunur ─────────────────────── */

static inline uint32_t peek(const bits_t *b, uint32_t n) {            /* n <= 25 */
    uint32_t at = b->pos >> 3, last = (b->end + 7) >> 3, v = 0;
    if (n == 0) return 0;
    for (uint32_t i = 0; i < 4; i++) v = (v << 8) | (at + i < last ? b->p[at + i] : 0);
    return (v << (b->pos & 7)) >> (32 - n);
}
static inline uint32_t get(bits_t *b, uint32_t n) { uint32_t v = peek(b, n); b->pos += n; return v; }

/* ── Çerçeve başlığı ────────────────────────────────────────────────────── */

typedef struct { uint32_t mpeg1, mpeg25, rate, sr_row, len, mono, mode_ext, side, crc; } header_t;

static int parse_header(const uint8_t *h, header_t *o) {
    static const uint8_t kbps[2][15] = {                              /* 8 kbit/s biriminde */
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20 },        /* MPEG 2 / 2.5 */
        { 0, 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40 } };
    static const uint16_t hz[3] = { 44100, 48000, 32000 };
    uint32_t ver = (h[1] >> 3) & 3, br = h[2] >> 4, sr = (h[2] >> 2) & 3;
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || ver == 1 || ((h[1] >> 1) & 3) != 1 || br == 0 || br == 15 || sr == 3) return 0;
    o->mpeg1 = ver == 3;
    o->mpeg25 = ver == 0;
    o->rate = (uint32_t)hz[sr] >> (o->mpeg1 ? 0 : o->mpeg25 ? 2 : 1);
    /* Bant tablolarının satırları: 11/12, 8, 22, 24, 16, 44, 48, 32 kHz */
    uint32_t row = sr + (o->mpeg1 ? 6 : o->mpeg25 ? 0 : 3);
    o->sr_row = row - (row != 0);
    o->len = (o->mpeg1 ? 144000u : 72000u) * 8 * kbps[o->mpeg1][br] / o->rate + ((h[2] >> 1) & 1);
    o->mono = (h[3] >> 6) == 3;
    o->mode_ext = (h[3] >> 6) == 1 ? (h[3] >> 4) & 3 : 0;             /* 1 yoğunluk, 2 orta/yan */
    o->crc = !(h[1] & 1);
    o->side = o->mpeg1 ? (o->mono ? 17 : 32) : (o->mono ? 9 : 17);
    return o->len >= 4 + 2 * o->crc + o->side && o->len <= FRAME_MAX;
}

static uint32_t stream_key(const uint8_t *h) { return ((uint32_t)h[1] << 8 | (h[2] & 0x0C)) & 0xFE0Cu; }

/* ── Yan bilgi ──────────────────────────────────────────────────────────── */

static int read_side(bits_t *b, const header_t *h, granule_t g[2][2], uint32_t *begin) {
    uint32_t nch = h->mono ? 1 : 2, ngr = h->mpeg1 ? 2 : 1, reuse[2] = { 0, 0 };
    *begin = get(b, h->mpeg1 ? 9 : 8);
    get(b, h->mpeg1 ? (h->mono ? 5 : 3) : nch);                       /* özel bitler */
    if (h->mpeg1) for (uint32_t c = 0; c < nch; c++) reuse[c] = get(b, 4);

    for (uint32_t gr = 0; gr < ngr; gr++)
        for (uint32_t c = 0; c < nch; c++) {
            granule_t *s = &g[gr][c];
            s->part23 = get(b, 12);
            s->big = get(b, 9);
            if (s->big > 288) return -1;
            s->gain = get(b, 8);
            s->compress = get(b, h->mpeg1 ? 4 : 9);
            s->type = s->mixed = 0;
            s->nlong = 22;
            s->nshort = 0;
            s->band = zt_band_long + h->sr_row * 40;
            s->reuse = (uint8_t)(gr ? reuse[c] : 0);
            s->tables[2] = 0;
            s->sub_gain[0] = s->sub_gain[1] = s->sub_gain[2] = 0;
            if (get(b, 1)) {                                          /* pencere değişimi */
                s->type = (uint8_t)get(b, 2);
                s->mixed = (uint8_t)get(b, 1);
                if (s->type == 0) return -1;
                s->tables[0] = get(b, 5);
                s->tables[1] = get(b, 5);
                for (int i = 0; i < 3; i++) s->sub_gain[i] = get(b, 3);
                s->region[0] = 8;
                s->region[1] = 40;
                if (s->type == 2) {
                    s->reuse = 0;
                    if (s->mixed) {
                        s->nlong = h->mpeg1 ? 8 : 6;
                        s->nshort = 30;
                        s->band = zt_band_mixed + h->sr_row * 40;
                    } else {
                        s->region[0] = 9;
                        s->nlong = 0;
                        s->nshort = 39;
                        s->band = zt_band_short + h->sr_row * 40;
                    }
                }
            } else {
                for (int i = 0; i < 3; i++) s->tables[i] = get(b, 5);
                s->region[0] = get(b, 4) + 1;
                s->region[1] = get(b, 3) + 1;
            }
            s->preflag = (uint8_t)(h->mpeg1 ? get(b, 1) : s->compress >= 500);
            s->scale = (uint8_t)get(b, 1);
            s->quad_b = (uint8_t)get(b, 1);
        }
    return 0;
}

/* ── Ölçek katsayıları ──────────────────────────────────────────────────── */

static void read_scalefactors(mp3_t *m, bits_t *b, const header_t *h, const granule_t *g, uint32_t ch) {
    static const uint8_t len1[16] = { 0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4 };
    static const uint8_t len2[16] = { 0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3 };
    const uint8_t *parts = zt_scf_parts + (g->nshort ? (g->nlong ? 28 : 56) : 0);
    uint8_t *scf = m->scf[ch], *ist = m->ist[ch];
    uint32_t len[4];

    if (h->mpeg1) {
        len[0] = len[1] = len1[g->compress];
        len[2] = len[3] = len2[g->compress];
    } else {
        /* 9 bitlik kod, dört uzunluğun karışık tabanda yazılmış hâlidir; hangi tabanın
         * kullanılacağını kodun düştüğü aralık belirler */
        uint32_t right = ch && (h->mode_ext & 1), row = right ? 3 : 0;
        uint32_t code = right ? g->compress >> 1 : g->compress;
        const uint8_t *mod;
        for (;; row++) {
            mod = zt_scf_mod + row * 4;
            uint32_t size = (uint32_t)mod[0] * mod[1] * mod[2] * mod[3];
            if (code < size || row % 3 == 2) break;
            code -= size;
        }
        for (int i = 3; i >= 0; i--) { len[i] = code % mod[i]; code /= mod[i]; }
        parts += (row + 1) * 4;
    }

    uint32_t at = 0;
    for (uint32_t p = 0; p < 4; p++)
        for (uint32_t k = 0; k < parts[p] && at < 40; k++, at++) {
            if (g->reuse & (8u >> p)) continue;                       /* önceki granülünki geçerli */
            uint32_t v = get(b, len[p]);
            scf[at] = (uint8_t)v;
            /* MPEG 2: en büyük değer "yoğunluk konumu yok" demektir */
            ist[at] = (!h->mpeg1 && len[p] && v == (1u << len[p]) - 1) ? 255 : (uint8_t)v;
        }
    for (; at < 40; at++) scf[at] = ist[at] = 0;
}

/* ── Huffman ────────────────────────────────────────────────────────────── */

static uint32_t huff_leaf(bits_t *b, const int16_t *tree) {
    uint32_t w = 5;
    int32_t leaf = tree[peek(b, w)];
    while (leaf < 0) {                                                /* alt tablo: genişlik + yer */
        b->pos += w;
        w = (uint32_t)leaf & 7;
        leaf = tree[(int32_t)peek(b, w) - (leaf >> 3)];
    }
    b->pos += (uint32_t)leaf >> 8;
    return (uint32_t)leaf & 0xFF;
}

/* 576 tam sayıyı çözer; sıfırdan farklı olabilecek ilk n tanesinin sayısını döndürür */
static uint32_t read_huffman(mp3_t *m, bits_t *b, const granule_t *g, uint32_t end) {
    uint32_t i = 0, big = g->big * 2, edge = 0, band = 0;
    for (uint32_t r = 0; r < 3 && i < big; r++) {
        uint32_t stop = big;
        if (r < 2) {
            for (uint32_t k = 0; k < g->region[r] && band < 39 && g->band[band]; k++) edge += g->band[band++];
            if (edge < stop) stop = edge;
        }
        const int16_t *tree = zt_huff + zt_huff_at[g->tables[r]];
        uint32_t extra = zt_linbits[g->tables[r]];
        for (; i < stop; i += 2) {
            if (b->pos >= end && g->tables[r]) goto done;
            uint32_t leaf = huff_leaf(b, tree);
            for (uint32_t k = 0; k < 2; k++, leaf >>= 4) {
                int32_t v = (int32_t)(leaf & 15);
                if (v == 15 && extra) v += (int32_t)get(b, extra);
                if (v && get(b, 1)) v = -v;
                m->is[i + k] = (int16_t)v;
            }
            if (b->pos > end) { m->is[i] = m->is[i + 1] = 0; goto done; }
        }
    }
    while (i + 4 <= 576 && b->pos < end) {                            /* yalnızca 0 ve ±1 */
        uint32_t c = peek(b, 4), leaf;
        if (g->quad_b) leaf = zt_quad_b[c];
        else {
            leaf = zt_quad_a[c];
            if (!(leaf & 8)) leaf = zt_quad_a[(leaf >> 3) + (peek(b, 4 + (leaf & 3)) & ((1u << (leaf & 3)) - 1))];
        }
        b->pos += leaf & 7;
        for (uint32_t k = 0; k < 4; k++) m->is[i + k] = (int16_t)((leaf & (128u >> k)) ? (get(b, 1) ? -1 : 1) : 0);
        if (b->pos > end) break;
        i += 4;
    }
done:
    for (uint32_t k = i; k < 576; k++) m->is[k] = 0;
    return i;
}

/* ── Geri nicemleme: x = is^(4/3) * 2^(e/4) ─────────────────────────────── */

static int32_t dequant(int32_t v, int32_t e) {
    uint32_t a = (uint32_t)(v < 0 ? -v : v), p;
    int32_t shift = 22 - (e >> 2);                                    /* Q17 * Q30 -> Q25 */
    if (a < 1026) p = zt_pow43[a];
    else {
        /* (8n)^(4/3) = 16 n^(4/3); aradaki değerler doğrusal, hata 2^-18'den küçük */
        uint32_t n = a >> 3;
        p = zt_pow43[n] + (((zt_pow43[n + 1] - zt_pow43[n]) * (a & 7)) >> 3);
        shift -= 4;
    }
    uint64_t x = (uint64_t)p * (uint32_t)zt_root4[e & 3];
    x = shift >= 63 ? 0 : shift <= 0 ? LIMIT : x >> shift;
    int32_t r = x > LIMIT ? LIMIT : (int32_t)x;
    return v < 0 ? -r : r;
}

static void requantize(mp3_t *m, const header_t *h, const granule_t *g, uint32_t ch, uint32_t used) {
    static const uint8_t pre[22] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0 };
    /* Orta/yan stereoda 1/sqrt(2) çarpanı kazanca katılır */
    int32_t base = (int32_t)g->gain - 210 - ((h->mode_ext & 2) ? 2 : 0);
    uint32_t i = 0;
    for (uint32_t b = 0; b < 40 && g->band[b]; b++) {
        uint32_t s = m->scf[ch][b], stop = i + g->band[b];
        if (!g->nshort && g->preflag && b < 22) s += pre[b];
        int32_t e = base - (int32_t)(s << (g->scale + 1));
        if (b >= g->nlong) e -= (int32_t)(8 * g->sub_gain[(b - g->nlong) % 3]);
        for (; i < stop && i < 576; i++) m->xr[ch][i] = (i < used && m->is[i]) ? dequant(m->is[i], e) : 0;
    }
}

/* ── Stereo ─────────────────────────────────────────────────────────────── */

static void stereo(mp3_t *m, const header_t *h, const granule_t g[2]) {
    int32_t *l = m->xr[0], *r = m->xr[1];
    if (!h->mode_ext) return;
    const uint8_t *band = g[0].band, *ist = m->ist[1];
    int32_t nb = g[0].nlong + g[0].nshort, top[3] = { -1, -1, -1 };
    uint8_t pos[40];
    int ms = (h->mode_ext & 2) != 0;

    if (h->mode_ext & 1) {
        /* Yoğunluk stereosu, sağ kanalın son dolu bandından yukarıda başlar */
        uint32_t i = 0;
        for (int32_t b = 0; b < nb; b++)
            for (uint32_t k = 0; k < band[b]; k++, i++) if (r[i]) top[b % 3] = b;
        if (g[0].nlong) {
            int32_t t = top[0] > top[1] ? top[0] : top[1];
            top[0] = top[1] = top[2] = t > top[2] ? t : top[2];
        }
        for (int32_t b = 0; b < 40; b++) pos[b] = ist[b];
        /* En üst bandın katsayısı dosyada yoktur: bir alttakinin konumu geçerlidir */
        int32_t w = g[0].nshort ? 3 : 1;
        for (int32_t k = 0; k < w; k++) {
            int32_t last = nb - w + k, prev = last - w;
            pos[last] = top[k] >= prev ? (h->mpeg1 ? 3 : 0) : pos[prev];
        }
    }

    uint32_t i = 0;
    for (int32_t b = 0; b < nb; b++) {
        uint32_t stop = i + band[b];
        if ((h->mode_ext & 1) && b > top[b % 3] && pos[b] < (h->mpeg1 ? 7 : 64)) {
            int32_t kl, kr;
            if (h->mpeg1) { kl = zt_pan[pos[b] * 2]; kr = zt_pan[pos[b] * 2 + 1]; }
            else {
                uint32_t n = ((pos[b] + 1u) >> 1) << (g[1].compress & 1);          /* 2^(-n/4) */
                kl = 1 << 30;
                kr = n ? zt_root4[(4 - (n & 3)) & 3] >> ((n + 3) >> 2) : kl;
                if (pos[b] & 1) { int32_t t = kl; kl = kr; kr = t; }
            }
            if (ms) { kl = mul30(kl, 1518500250); kr = mul30(kr, 1518500250); }    /* kazançtaki 1/sqrt(2)'yi geri al */
            for (; i < stop; i++) { r[i] = mul30(l[i], kr); l[i] = mul30(l[i], kl); }
        } else if (ms) {
            for (; i < stop; i++) { int32_t a = l[i], c = r[i]; l[i] = a + c; r[i] = a - c; }
        } else i = stop;
    }
}

/* ── Alt bant sentezi ───────────────────────────────────────────────────── */

/* Kısa bloklarda üç pencerenin çizgileri art arda gelir; IMDCT iç içe ister */
static void reorder(mp3_t *m, const granule_t *g, int32_t *x) {
    uint32_t i = 0, b = 0;
    for (; b < g->nlong; b++) i += g->band[b];
    for (; b + 2 < 40 && g->band[b]; b += 3) {
        uint32_t n = g->band[b];
        for (uint32_t k = 0; k < n; k++)
            for (uint32_t w = 0; w < 3; w++) m->tmp[k * 3 + w] = x[i + w * n + k];
        for (uint32_t k = 0; k < 3 * n; k++) x[i + k] = m->tmp[k];
        i += 3 * n;
    }
}

static void alias(int32_t *x, uint32_t bands) {
    for (uint32_t sb = 1; sb < bands; sb++)
        for (uint32_t k = 0; k < 8; k++) {
            int32_t *u = x + sb * 18 - 1 - k, *d = x + sb * 18 + k, a = *u, b = *d;
            *u = (int32_t)(((int64_t)a * zt_alias_cs[k] - (int64_t)b * zt_alias_ca[k]) >> 30);
            *d = (int32_t)(((int64_t)b * zt_alias_cs[k] + (int64_t)a * zt_alias_ca[k]) >> 30);
        }
}

/* n girişli IMDCT'nin bir çıkışı; açı pi/72 biriminde (2i + 1 + n)(2k + 1) * mul */
static int32_t imdct_sum(const int32_t *x, uint32_t stride, uint32_t n, uint32_t angle) {
    int64_t s = 0;
    uint32_t step = angle * 2 % 144, a = angle % 144;
    for (uint32_t k = 0; k < n; k++) {
        s += (int64_t)x[k * stride] * zt_cos72[a];
        a += step;
        if (a >= 144) a -= 144;
    }
    return clampi(s >> 28, LIMIT);
}

static void hybrid(mp3_t *m, const granule_t *g, uint32_t ch, uint32_t long_bands) {
    int32_t *x = m->xr[ch], *over = m->over[ch], y[36];
    for (uint32_t sb = 0; sb < 32; sb++, x += 18, over += 18) {
        uint32_t type = sb < long_bands ? 0 : g->type, any = 0;
        for (uint32_t k = 0; k < 18; k++) any |= (uint32_t)x[k];
        for (uint32_t i = 0; i < 36; i++) y[i] = 0;
        if (any && type != 2) {
            const int32_t *w = zt_imdct_win + type * 36;
            for (uint32_t i = 0; i < 9; i++) {                        /* iki yarının da simetrisi var */
                int32_t a = imdct_sum(x, 1, 18, 2 * i + 19), b = imdct_sum(x, 1, 18, 2 * i + 55);
                y[i] = mul30(a, w[i]);
                y[17 - i] = mul30(-a, w[17 - i]);
                y[18 + i] = mul30(b, w[18 + i]);
                y[35 - i] = mul30(b, w[35 - i]);
            }
        } else if (any) {
            const int32_t *w = zt_imdct_win + 72;
            for (uint32_t k = 0; k < 3; k++)
                for (uint32_t i = 0; i < 12; i++) y[6 + 6 * k + i] += mul30(imdct_sum(x + k, 3, 6, 3 * (2 * i + 7)), w[i]);
        }
        for (uint32_t i = 0; i < 18; i++) {
            int32_t v = y[i] + over[i];
            over[i] = y[18 + i];
            x[i] = (sb & i & 1) ? -v : v;                             /* tek bantların tek örnekleri ters */
        }
    }
}

static void synth(mp3_t *m, uint32_t ch, int16_t *out) {
    uint32_t at = m->v_at;
    for (uint32_t t = 0; t < 18; t++, out += 64) {
        const int32_t *x = m->xr[ch] + t;
        at = (at - 64) & 1023;
        int32_t *v = m->v[ch] + at;
        for (uint32_t i = 0; i < 32; i++) {
            /* V[i] = toplam cos((16+i)(2k+1) pi/64) S[k]; 64 değerin yalnızca 32'si bağımsızdır */
            uint32_t n = i < 16 ? 16 + i : 48 + i, a = n & 127, step = (2 * n) & 127;
            int64_t s = 0;
            for (uint32_t k = 0; k < 32; k++) { s += (int64_t)x[k * 18] * zt_cos64[a]; a = (a + step) & 127; }
            int32_t r = clampi(s >> 28, 2 * LIMIT);
            if (i < 16) { v[i] = r; v[32 - i] = -r; }
            else {
                v[32 + i] = r;
                if (i > 16) v[64 - i] = r;
            }
        }
        v[16] = 0;
        for (uint32_t j = 0; j < 32; j++) {
            int64_t s = 1 << 25;
            for (uint32_t k = 0; k < 8; k++) {
                s += (int64_t)m->v[ch][(at + k * 128 + j) & 1023] * zt_window[j + 64 * k];
                s += (int64_t)m->v[ch][(at + k * 128 + 96 + j) & 1023] * zt_window[j + 64 * k + 32];
            }
            out[j * 2] = zs_clip16(clampi(s >> 26, 40000));
        }
    }
}

/* ── Çerçeve ────────────────────────────────────────────────────────────── */

static void decode_frame(mp3_t *m, const uint8_t *f, const header_t *h) {
    granule_t g[2][2];
    uint32_t nch = h->mono ? 1 : 2, ngr = h->mpeg1 ? 2 : 1, begin = 0;
    uint32_t side = 4 + 2 * h->crc, body = side + h->side;
    bits_t b = { f + side, 0, h->side * 8 };
    int ok = read_side(&b, h, g, &begin) == 0;

    /* Ana veri önceki çerçevelerin boş kalan yerinden başlayabilir */
    uint32_t keep = m->main_len < RESERVOIR ? m->main_len : RESERVOIR, add = h->len - body;
    for (uint32_t i = 0; i < keep; i++) m->main[i] = m->main[m->main_len - keep + i];
    for (uint32_t i = 0; i < add; i++) m->main[keep + i] = f[body + i];
    m->main_len = keep + add;
    if (begin > keep) ok = 0;                                         /* akışın ortasından başlandı ya da kayıp var */

    b = (bits_t){ m->main, ok ? (keep - begin) * 8 : 0, m->main_len * 8 };
    m->pcm_len = 576 * ngr;
    m->pcm_at = 0;
    for (uint32_t gr = 0; gr < ngr; gr++) {
        for (uint32_t c = 0; c < nch; c++) {
            uint32_t end = ok ? b.pos + g[gr][c].part23 : 0;
            if (!ok || end > b.end) {
                ok = 0;
                for (uint32_t i = 0; i < 576; i++) m->xr[c][i] = 0;   /* bozuk: sessiz geç */
                g[gr][c].type = g[gr][c].mixed = g[gr][c].nshort = 0;
                g[gr][c].band = zt_band_long + h->sr_row * 40;
                g[gr][c].nlong = 22;
                continue;
            }
            read_scalefactors(m, &b, h, &g[gr][c], c);
            requantize(m, h, &g[gr][c], c, read_huffman(m, &b, &g[gr][c], end));
            b.pos = end;
        }
        if (nch == 2 && ok) stereo(m, h, g[gr]);
        uint32_t at = m->v_at;
        for (uint32_t c = 0; c < nch; c++) {
            const granule_t *s = &g[gr][c];
            uint32_t lb = s->mixed ? (h->mpeg25 && h->rate == 8000 ? 4 : 2) : 0;
            if (s->type == 2) reorder(m, s, m->xr[c]);
            alias(m->xr[c], s->type == 2 ? lb : 32);
            hybrid(m, s, c, lb);
            synth(m, c, m->pcm + gr * 1152 + c);
        }
        m->v_at = (at - 18 * 64) & 1023;
    }
    if (nch == 1) for (uint32_t i = 0; i < m->pcm_len; i++) m->pcm[i * 2 + 1] = m->pcm[i * 2];
}

/* ── Akış ───────────────────────────────────────────────────────────────── */

/* Tamponda en az n bayt olsun; dönüş: eldeki bayt */
static uint32_t need(mp3_t *m, uint32_t n) {
    uint32_t have = m->in_len - m->in_at;
    if (have >= n || m->eof) return have;
    for (uint32_t i = 0; i < have; i++) m->in[i] = m->in[m->in_at + i];
    m->in_at = 0;
    m->in_len = have;
    int32_t r = zs_io_full(&m->d.io, m->in + have, (uint32_t)sizeof(m->in) - have);
    if (r < 0) m->io_error = 1;
    if (r < (int32_t)(sizeof(m->in) - have)) m->eof = 1;
    if (r > 0) m->in_len += (uint32_t)r;
    return m->in_len - m->in_at;
}

static void skip_id3(mp3_t *m) {
    for (int n = 0; n < 8 && need(m, 10) >= 10; n++) {
        const uint8_t *p = m->in + m->in_at;
        if (p[0] != 'I' || p[1] != 'D' || p[2] != '3') return;
        uint32_t len = 10 + ((p[6] & 0x7Fu) << 21 | (p[7] & 0x7Fu) << 14 | (p[8] & 0x7Fu) << 7 | (p[9] & 0x7Fu)) + ((p[5] & 0x10) ? 10 : 0);
        while (len) {
            uint32_t have = need(m, 1), k = len < have ? len : have;
            if (!have) return;
            m->in_at += k;
            len -= k;
        }
    }
}

/* Kodlayıcının bilgi çerçevesi ("Xing"/"Info") ses taşımaz */
static int is_info_frame(const uint8_t *f, const header_t *h) {
    const uint8_t *p = f + 4 + 2 * h->crc + h->side;
    if (h->len < 4 + 2 * h->crc + h->side + 4) return 0;
    return (p[0] == 'X' && p[1] == 'i' && p[2] == 'n' && p[3] == 'g') || (p[0] == 'I' && p[1] == 'n' && p[2] == 'f' && p[3] == 'o');
}

/* Sonraki çerçeveyi bulup çözer. 1 | 0 = bitti */
static int next_frame(mp3_t *m) {
    uint32_t scanned = 0;
    header_t h, h2;
    for (;;) {
        uint32_t have = need(m, FRAME_MAX + 4);
        if (have < 4) return 0;
        const uint8_t *f = m->in + m->in_at;
        int good = parse_header(f, &h) && h.len <= have && (!m->key || stream_key(f) == m->key);
        /* Ses verisi de başlığa benzeyebilir: ilk bulunuşta ardındaki çerçeve de denetlenir */
        if (good && !m->locked) {
            if (have >= h.len + 4) good = parse_header(f + h.len, &h2) && stream_key(f + h.len) == stream_key(f);
            else good = m->key != 0 || have == h.len;
        }
        if (!good) {
            if (!m->started && ++scanned > SCAN_MAX) return 0;
            m->locked = 0;
            m->in_at++;
            continue;
        }
        m->in_at += h.len;
        m->locked = 1;
        if (!m->key) { m->key = stream_key(f); m->d.rate = h.rate; m->d.channels = h.mono ? 1 : 2; }
        if (!m->started) {
            m->started = 1;
            if (is_info_frame(f, &h)) continue;
        }
        decode_frame(m, f, &h);
        return 1;
    }
}

static int32_t mp3_read(zs_dec_t *d, int16_t *out, uint32_t frames) {
    mp3_t *m = (mp3_t *)d;
    uint32_t done = 0;
    while (done < frames) {
        if (m->pcm_at == m->pcm_len && !next_frame(m)) break;
        uint32_t n = m->pcm_len - m->pcm_at;
        if (n > frames - done) n = frames - done;
        for (uint32_t i = 0; i < n * 2; i++) *out++ = m->pcm[m->pcm_at * 2 + i];
        m->pcm_at += n;
        done += n;
    }
    return (!done && m->io_error) ? ZS_ERR_IO : (int32_t)done;
}

int zs_mp3_open(zs_dec_t **out, const zs_io_t *io, const zs_mem_t *mem, const uint8_t head[12]) {
    mp3_t *m = zs_zalloc(mem, sizeof(*m));
    if (!m) return ZS_ERR_MEM;
    m->d.read = mp3_read;
    m->d.mem = *mem;
    m->d.io = *io;
    m->d.type = ZS_MP3;
    for (int i = 0; i < 12; i++) m->in[i] = head[i];
    m->in_len = 12;
    skip_id3(m);
    if (!next_frame(m)) {
        int r = m->io_error ? ZS_ERR_IO : ZS_ERR_FORMAT;
        mem->free(mem->ctx, m);
        return r;
    }
    *out = &m->d;
    return 0;
}
