/* =============================================================================
 * ZeruX OS — libzui Resim Yükleyici (DEFLATE + PNG 8-bit + BMP 24/32-bit)
 * File: user_apps/libzui/image.c
 * =============================================================================
 * Kullanıcı alanında çalışır: bozuk bir resim yalnızca o programı etkiler.
 */
#include "zui.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "sys/stat.h"

#define IMG_MAX_DIM  4096u
#define IMG_MAX_FILE (16u * 1024u * 1024u)

zui_surface_t *zui_image_create(int32_t w, int32_t h) {
    if (w <= 0 || h <= 0 || (uint32_t)w > IMG_MAX_DIM || (uint32_t)h > IMG_MAX_DIM) return 0;
    uint32_t uw = (uint32_t)w, uh = (uint32_t)h;
    if (uw > 0x3FFFFFFFu / uh) return 0;
    zui_surface_t *s = (zui_surface_t *)malloc(sizeof(zui_surface_t));
    if (!s) return 0;
    uint32_t *px = (uint32_t *)malloc(uw * uh * 4u);
    if (!px) { free(s); return 0; }
    memset(px, 0, uw * uh * 4u);
    s->pixels = px;
    s->w = w;
    s->h = h;
    s->pitch = w;
    s->owns_pixels = 1;
    s->file_w = s->file_h = 0;
    zui_reset_clip(s);
    return s;
}

void zui_image_destroy(zui_surface_t *img) {
    if (!img) return;
    if (img->owns_pixels && img->pixels) free(img->pixels);
    free(img);
}

void zui_image_draw(zui_surface_t *dst, int32_t x, int32_t y, const zui_surface_t *img) {
    if (!dst || !img) return;
    zui_blit(dst, x, y, img, 0, 0, img->w, img->h);
}

void zui_image_draw_scaled(zui_surface_t *dst, int32_t x, int32_t y, int32_t w, int32_t h,
                           const zui_surface_t *img) {
    if (!dst || !img) return;
    zui_stretch_blit(dst, x, y, w, h, img, 0, 0, img->w, img->h);
}

/* Alan ortalamasıyla küçültür: en yakın piksel almak küçük simgelerin kenarını bozar */
zui_surface_t *zui_image_shrink(const zui_surface_t *src, int32_t size) {
    zui_surface_t *d = src ? zui_image_create(size, size) : 0;
    if (!d) return 0;
    for (int32_t y = 0; y < size; y++) {
        for (int32_t x = 0; x < size; x++) {
            uint32_t a = 0, r = 0, g = 0, b = 0, cnt = 0;
            int32_t y0 = y * src->h / size, y1 = (y + 1) * src->h / size;
            int32_t x0 = x * src->w / size, x1 = (x + 1) * src->w / size;
            if (y1 == y0) y1++;
            if (x1 == x0) x1++;
            for (int32_t sy = y0; sy < y1; sy++) {
                for (int32_t sx = x0; sx < x1; sx++) {
                    uint32_t p = src->pixels[sy * src->pitch + sx], pa = p >> 24;
                    a += pa;
                    r += ((p >> 16) & 0xFF) * pa;
                    g += ((p >> 8) & 0xFF) * pa;
                    b += (p & 0xFF) * pa;
                    cnt++;
                }
            }
            d->pixels[y * d->pitch + x] = a ? ((a / cnt) << 24) | ((r / a) << 16) | ((g / a) << 8) | (b / a) : 0;
        }
    }
    return d;
}

static uint8_t *read_entire_file(const char *path, uint32_t *out_len) {
    if (!path || !out_len) return 0;
    struct stat st;
    if (stat(path, &st) < 0 || st.st_size == 0 || st.st_size > IMG_MAX_FILE) return 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    uint8_t *buf = (uint8_t *)malloc(st.st_size);
    if (!buf) { close(fd); return 0; }
    uint32_t total = 0;
    while (total < st.st_size) {
        int r = read(fd, buf + total, (int)(st.st_size - total));
        if (r <= 0) break;
        total += (uint32_t)r;
    }
    close(fd);
    if (total != st.st_size) { free(buf); return 0; }
    *out_len = total;
    return buf;
}

/* ── Minimal DEFLATE (RFC 1951) ─────────────────────────────────────────── */
#define MAXBITS   15
#define MAXLCODES 286
#define MAXDCODES 30
#define MAXCODES  (MAXLCODES + MAXDCODES)
#define FIXLCODES 288

typedef struct {
    const uint8_t *in;
    uint32_t in_len, in_pos, bitbuf;
    int32_t  bitcnt;
    uint8_t *out;
    uint32_t out_cap, out_pos;
} inf_state_t;

typedef struct {
    int16_t count[MAXBITS + 1];
    int16_t symbol[FIXLCODES];       /* sabit tablo 288 simgedir: dinamik tablodan 2 fazla */
} inf_huff_t;

static int32_t inf_bits(inf_state_t *s, int32_t need) {
    uint32_t val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->in_pos >= s->in_len) return -1;
        val |= (uint32_t)s->in[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = val >> need;
    s->bitcnt -= need;
    return (int32_t)(val & ((1u << need) - 1u));
}

static int32_t inf_construct(inf_huff_t *h, const int16_t *length, int32_t n) {
    for (int32_t l = 0; l <= MAXBITS; l++) h->count[l] = 0;
    for (int32_t i = 0; i < n; i++) {
        if (length[i] < 0 || length[i] > MAXBITS) return -2;
        h->count[length[i]]++;
    }
    if (h->count[0] == n) return 0;
    int32_t left = 1;
    for (int32_t l = 1; l <= MAXBITS; l++) {
        left <<= 1;
        left -= h->count[l];
        if (left < 0) return -2;
    }
    int16_t offs[MAXBITS + 1];
    offs[1] = 0;
    for (int32_t l = 1; l < MAXBITS; l++) offs[l + 1] = (int16_t)(offs[l] + h->count[l]);
    for (int32_t sym = 0; sym < n; sym++) {
        if (length[sym] != 0) h->symbol[offs[length[sym]]++] = (int16_t)sym;
    }
    return 0;
}

static int32_t inf_decode(inf_state_t *s, const inf_huff_t *h) {
    int32_t code = 0, first = 0, index = 0;
    for (int32_t len = 1; len <= MAXBITS; len++) {
        int32_t bit = inf_bits(s, 1);
        if (bit < 0) return bit;
        code |= bit;
        int32_t count = h->count[len];
        if (code - first < count) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -3;
}

static int32_t inf_codes(inf_state_t *s, const inf_huff_t *lc, const inf_huff_t *dc) {
    static const int16_t LBASE[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const int16_t LEXT[29]  = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const int16_t DBASE[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const int16_t DEXT[30]  = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

    for (;;) {
        int32_t sym = inf_decode(s, lc);
        if (sym < 0) return sym;
        if (sym < 256) {
            if (s->out_pos >= s->out_cap) return -4;
            s->out[s->out_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -3;
            int32_t ex = inf_bits(s, LEXT[sym]);
            if (ex < 0) return ex;
            uint32_t length = (uint32_t)(LBASE[sym] + ex);
            int32_t dsym = inf_decode(s, dc);
            if (dsym < 0 || dsym >= 30) return -5;
            int32_t dex = inf_bits(s, DEXT[dsym]);
            if (dex < 0) return dex;
            uint32_t dist = (uint32_t)(DBASE[dsym] + dex);
            if (dist == 0 || dist > s->out_pos) return -5;
            if (length > s->out_cap - s->out_pos) return -4;
            uint32_t from = s->out_pos - dist;
            for (uint32_t i = 0; i < length; i++) s->out[s->out_pos++] = s->out[from++];
        }
    }
}

static int32_t inf_stored(inf_state_t *s) {
    s->bitbuf = 0; s->bitcnt = 0;
    if (s->in_len - s->in_pos < 4) return -1;
    uint32_t len  = (uint32_t)s->in[s->in_pos] | ((uint32_t)s->in[s->in_pos + 1] << 8);
    uint32_t nlen = (uint32_t)s->in[s->in_pos + 2] | ((uint32_t)s->in[s->in_pos + 3] << 8);
    s->in_pos += 4;
    if ((len ^ 0xFFFFu) != nlen) return -6;
    if (len > s->in_len - s->in_pos || len > s->out_cap - s->out_pos) return -4;
    memcpy(s->out + s->out_pos, s->in + s->in_pos, len);
    s->in_pos += len;
    s->out_pos += len;
    return 0;
}

static int32_t inf_fixed(inf_state_t *s) {
    int16_t ll[FIXLCODES], dl[MAXDCODES];
    int32_t i = 0;
    for (; i < 144; i++) ll[i] = 8;
    for (; i < 256; i++) ll[i] = 9;
    for (; i < 280; i++) ll[i] = 7;
    for (; i < FIXLCODES; i++) ll[i] = 8;
    for (i = 0; i < MAXDCODES; i++) dl[i] = 5;
    inf_huff_t lc, dc;
    if (inf_construct(&lc, ll, FIXLCODES) != 0) return -2;
    if (inf_construct(&dc, dl, MAXDCODES) != 0) return -2;
    return inf_codes(s, &lc, &dc);
}

static int32_t inf_dynamic(inf_state_t *s) {
    static const uint8_t ORDER[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    int32_t hlit  = inf_bits(s, 5); if (hlit  < 0) return hlit;  hlit  += 257;
    int32_t hdist = inf_bits(s, 5); if (hdist < 0) return hdist; hdist += 1;
    int32_t hclen = inf_bits(s, 4); if (hclen < 0) return hclen; hclen += 4;
    if (hlit > MAXLCODES || hdist > MAXDCODES) return -7;
    int16_t cl[19];
    memset(cl, 0, sizeof(cl));
    for (int32_t i = 0; i < hclen; i++) {
        int32_t v = inf_bits(s, 3);
        if (v < 0) return v;
        cl[ORDER[i]] = (int16_t)v;
    }
    inf_huff_t ch;
    if (inf_construct(&ch, cl, 19) != 0) return -2;
    int16_t lengths[MAXCODES];
    int32_t idx = 0, total = hlit + hdist;
    while (idx < total) {
        int32_t sym = inf_decode(s, &ch);
        if (sym < 0) return sym;
        if (sym < 16) lengths[idx++] = (int16_t)sym;
        else if (sym == 16) {
            if (idx == 0) return -2;
            int32_t rep = inf_bits(s, 2); if (rep < 0) return rep; rep += 3;
            if (idx + rep > total) return -7;
            int16_t prev = lengths[idx - 1];
            while (rep--) lengths[idx++] = prev;
        } else if (sym == 17) {
            int32_t rep = inf_bits(s, 3); if (rep < 0) return rep; rep += 3;
            if (idx + rep > total) return -7;
            while (rep--) lengths[idx++] = 0;
        } else {
            int32_t rep = inf_bits(s, 7); if (rep < 0) return rep; rep += 11;
            if (idx + rep > total) return -7;
            while (rep--) lengths[idx++] = 0;
        }
    }
    inf_huff_t lc, dc;
    if (inf_construct(&lc, lengths, hlit) != 0) return -2;
    if (inf_construct(&dc, lengths + hlit, hdist) != 0) return -2;
    return inf_codes(s, &lc, &dc);
}

static int32_t inflate_raw(const uint8_t *src, uint32_t src_len, uint8_t *out, uint32_t cap) {
    inf_state_t s = { src, src_len, 0, 0, 0, out, cap, 0 };
    int32_t fin;
    do {
        fin = inf_bits(&s, 1); if (fin < 0) return fin;
        int32_t bt = inf_bits(&s, 2); if (bt < 0) return bt;
        int32_t rc = (bt == 0) ? inf_stored(&s) : (bt == 1) ? inf_fixed(&s) : (bt == 2) ? inf_dynamic(&s) : -8;
        if (rc != 0) return rc;
    } while (!fin);
    return (int32_t)s.out_pos;
}

/* ── PNG yükleyici ──────────────────────────────────────────────────────── */
static uint32_t rd_u32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static int chunk_is(const uint8_t *t, const char *n) {
    return t[0] == n[0] && t[1] == n[1] && t[2] == n[2] && t[3] == n[3];
}
static uint8_t paeth(uint8_t a, uint8_t b, uint8_t c) {
    int32_t p = (int32_t)a + (int32_t)b - (int32_t)c;
    int32_t pa = p - a; if (pa < 0) pa = -pa;
    int32_t pb = p - b; if (pb < 0) pb = -pb;
    int32_t pc = p - c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

zui_surface_t *zui_png_load_mem(const uint8_t *file, uint32_t flen) {
    static const uint8_t SIG[8] = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A};
    if (!file || flen < 8) return 0;
    if (memcmp(file, SIG, 8) != 0) return 0;

    uint32_t width = 0, height = 0, idat_total = 0, pal_n = 0;
    uint8_t bit_depth = 0, color_type = 0, pal[256 * 3];
    int have_ihdr = 0;

    uint32_t pos = 8;
    while (pos + 8 <= flen) {
        uint32_t clen = rd_u32be(file + pos);
        const uint8_t *ct = file + pos + 4;
        uint32_t off = pos + 8;
        if (clen > flen - off || flen - off - clen < 4) return 0;
        if (chunk_is(ct, "IHDR")) {
            if (clen < 13) return 0;
            width = rd_u32be(file + off);
            height = rd_u32be(file + off + 4);
            bit_depth = file[off + 8];
            color_type = file[off + 9];
            if (file[off + 10] != 0 || file[off + 11] != 0 || file[off + 12] != 0) return 0;
            have_ihdr = 1;
        } else if (chunk_is(ct, "PLTE")) {
            pal_n = clen / 3;
            if (pal_n > 256) pal_n = 256;
            memcpy(pal, file + off, pal_n * 3);
        } else if (chunk_is(ct, "IDAT")) {
            if (clen > IMG_MAX_FILE - idat_total) return 0;
            idat_total += clen;
        } else if (chunk_is(ct, "IEND")) {
            break;
        }
        pos = off + clen + 4;
    }

    if (!have_ihdr || width == 0 || height == 0 || width > IMG_MAX_DIM || height > IMG_MAX_DIM) return 0;
    if (bit_depth != 8 || idat_total < 2) return 0;
    uint32_t ch = 0;
    if (color_type == 0 || color_type == 3) ch = 1;
    else if (color_type == 2) ch = 3;
    else if (color_type == 4) ch = 2;
    else if (color_type == 6) ch = 4;
    else return 0;
    if (color_type == 3 && pal_n == 0) return 0;

    uint32_t stride = width * ch;
    if (stride > 0xFFFFFFFFu - 1u || height > (IMG_MAX_FILE * 4u) / (stride + 1u)) return 0;
    uint32_t raw_size = height * (stride + 1u);

    uint8_t *idat = (uint8_t *)malloc(idat_total);
    if (!idat) return 0;
    uint32_t ipos = 0;
    pos = 8;
    while (pos + 8 <= flen) {
        uint32_t clen = rd_u32be(file + pos);
        const uint8_t *ct = file + pos + 4;
        uint32_t off = pos + 8;
        if (clen > flen - off || flen - off - clen < 4) break;
        if (chunk_is(ct, "IDAT")) { memcpy(idat + ipos, file + off, clen); ipos += clen; }
        else if (chunk_is(ct, "IEND")) break;
        pos = off + clen + 4;
    }

    uint8_t *raw = (uint8_t *)malloc(raw_size);
    if (!raw) { free(idat); return 0; }
    int32_t got = inflate_raw(idat + 2, idat_total - 2, raw, raw_size);
    free(idat);
    if (got != (int32_t)raw_size) { free(raw); return 0; }

    for (uint32_t y = 0; y < height; y++) {
        uint8_t *row = raw + y * (stride + 1u);
        uint8_t ft = row[0];
        uint8_t *cur = row + 1;
        uint8_t *prev = (y == 0) ? 0 : (row - (stride + 1u) + 1);
        for (uint32_t x = 0; x < stride; x++) {
            uint8_t a = (x >= ch) ? cur[x - ch] : 0;
            uint8_t b = prev ? prev[x] : 0;
            uint8_t c = (prev && x >= ch) ? prev[x - ch] : 0;
            switch (ft) {
                case 0: break;
                case 1: cur[x] = (uint8_t)(cur[x] + a); break;
                case 2: cur[x] = (uint8_t)(cur[x] + b); break;
                case 3: cur[x] = (uint8_t)(cur[x] + (uint8_t)(((uint32_t)a + b) / 2u)); break;
                case 4: cur[x] = (uint8_t)(cur[x] + paeth(a, b, c)); break;
                default: free(raw); return 0;
            }
        }
    }

    zui_surface_t *surf = zui_image_create((int32_t)width, (int32_t)height);
    if (!surf) { free(raw); return 0; }
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *cur = raw + y * (stride + 1u) + 1;
        uint32_t *dst = surf->pixels + y * (uint32_t)surf->pitch;
        for (uint32_t x = 0; x < width; x++) {
            const uint8_t *px = cur + x * ch;
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (color_type == 0) r = g = b = px[0];
            else if (color_type == 2) { r = px[0]; g = px[1]; b = px[2]; }
            else if (color_type == 3) {
                if (px[0] < pal_n) { r = pal[px[0] * 3]; g = pal[px[0] * 3 + 1]; b = pal[px[0] * 3 + 2]; }
            } else if (color_type == 4) { r = g = b = px[0]; a = px[1]; }
            else if (color_type == 6) { r = px[0]; g = px[1]; b = px[2]; a = px[3]; }
            dst[x] = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
    free(raw);
    return surf;
}

zui_surface_t *zui_png_load(const char *path) {
    uint32_t len = 0;
    uint8_t *buf = read_entire_file(path, &len);
    if (!buf) return 0;
    zui_surface_t *s = zui_png_load_mem(buf, len);
    free(buf);
    return s;
}

/* ── BMP yükleyici ──────────────────────────────────────────────────────── */
static uint16_t rd_u16le(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

zui_surface_t *zui_bmp_load_mem(const uint8_t *buf, uint32_t len) {
    if (!buf || len < 54 || buf[0] != 'B' || buf[1] != 'M') return 0;
    uint32_t off = rd_u32le(buf + 10);
    uint32_t dib = rd_u32le(buf + 14);
    if (dib < 40 || len < 14 + dib) return 0;
    int32_t w = (int32_t)rd_u32le(buf + 18);
    int32_t hr = (int32_t)rd_u32le(buf + 22);
    uint16_t planes = rd_u16le(buf + 26);
    uint16_t bpp = rd_u16le(buf + 28);
    uint32_t comp = rd_u32le(buf + 30);
    int top_down = (hr < 0);
    int32_t h = top_down ? -hr : hr;
    if (planes != 1 || comp != 0 || (bpp != 24 && bpp != 32)) return 0;
    if (w <= 0 || h <= 0 || (uint32_t)w > IMG_MAX_DIM || (uint32_t)h > IMG_MAX_DIM) return 0;

    uint32_t bpx = bpp / 8;
    uint32_t row_bytes = ((uint32_t)w * bpx + 3u) & ~3u;
    if (off >= len || (uint32_t)h > (len - off) / row_bytes) return 0;

    zui_surface_t *s = zui_image_create(w, h);
    if (!s) return 0;
    for (int32_t r = 0; r < h; r++) {
        int32_t sr_i = top_down ? r : (h - 1 - r);
        const uint8_t *sr = buf + off + (uint32_t)sr_i * row_bytes;
        uint32_t *dr = s->pixels + r * s->pitch;
        for (int32_t c = 0; c < w; c++) {
            const uint8_t *px = sr + (uint32_t)c * bpx;
            dr[c] = 0xFF000000u | ((uint32_t)px[2] << 16) | ((uint32_t)px[1] << 8) | px[0];
        }
    }
    return s;
}

zui_surface_t *zui_bmp_load(const char *path) {
    uint32_t len = 0;
    uint8_t *buf = read_entire_file(path, &len);
    if (!buf) return 0;
    zui_surface_t *s = zui_bmp_load_mem(buf, len);
    free(buf);
    return s;
}

zui_surface_t *zui_image_load_mem(const uint8_t *data, uint32_t len) {
    if (!data || len < 8) return 0;
    if (data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') return zui_png_load_mem(data, len);
    if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF)                 return zui_jpeg_load_mem(data, len);
    if (data[0] == 'B' && data[1] == 'M')                                      return zui_bmp_load_mem(data, len);
    return 0;
}

zui_surface_t *zui_image_load(const char *path) {
    uint32_t len = 0;
    uint8_t *buf = read_entire_file(path, &len);
    zui_surface_t *s = zui_image_load_mem(buf, len);
    free(buf);
    return s;
}
