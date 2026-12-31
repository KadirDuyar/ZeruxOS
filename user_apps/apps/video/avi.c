/* =============================================================================
 * ZeruX OS — Video: AVI dosyası
 * File: user_apps/apps/video/avi.c
 * =============================================================================
 * AVI, iç içe parçalardan (4 harf ad, 4 bayt boy, veri) oluşur: "hdrl" akışları tanıtır, "movi"
 * kareleri ve sesi taşır, "idx1" bunların yerini listeler. idx1 yoksa ya da bozuksa movi baştan
 * sona taranır.
 */
#include "avi.h"
#include "onden.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"

/* Bazı kameralar standart tabloyu kareye yazmaz: çözücüden önce başa eklenir */
static const uint8_t STD_DHT[] = {
    0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02,
    0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05,
    0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
    0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18,
    0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53,
    0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83,
    0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9,
    0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6,
    0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
    0xFF, 0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02,
    0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05,
    0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
    0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25,
    0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A,
    0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
    0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
    0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4,
    0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
};

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static int      is(const uint8_t *p, const char *cc) { return !memcmp(p, cc, 4); }

static int read_at(const avi_t *a, uint32_t at, void *buf, uint32_t n) {
    uint32_t got = 0;
    if (at > a->size || n > a->size - at) return -1;
    while (got < n) {
        int r = onden_read(a->fd, (uint8_t *)buf + got, n - got, at + got);
        if (r <= 0) return -1;
        got += (uint32_t)r;
    }
    return 0;
}

uint32_t avi_muldiv(uint32_t a, uint32_t b, uint32_t c) {
    uint64_t p = (uint64_t)a * b, rest = 0;
    uint32_t q = 0;
    if (!c || (uint32_t)(p >> 32) >= c) return 0xFFFFFFFFu;
    for (int i = 63; i >= 0; i--) {                          /* 32 bitte 64 bit bölme yok */
        rest = rest << 1 | (p >> i & 1);
        q <<= 1;
        if (rest >= c) { rest -= c; q |= 1; }
    }
    return q;
}

uint32_t avi_ms(const avi_t *a, uint32_t frame) { return avi_muldiv(frame, a->scale * 1000u, a->rate); }
uint32_t avi_at(const avi_t *a, uint32_t ms)    { return avi_muldiv(ms, a->rate, a->scale * 1000u); }

/* ── Dizin ──────────────────────────────────────────────────────────────── */

static int push(avi_list_t *l, uint32_t at, uint32_t len) {
    if (l->n == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 1024;
        if (cap > AVI_MAX_INDEX * 2) return -1;
        avi_chunk_t *c = realloc(l->c, cap * sizeof(*c));
        if (!c) return -1;
        l->c = c;
        l->cap = cap;
    }
    l->c[l->n++] = (avi_chunk_t){ at, len };
    return 0;
}

/* "00dc" gibi bir parça adını ilgili akışa yazar. Boş görüntü parçası "önceki kare sürsün" demektir */
static int take(avi_t *a, const uint8_t *id, int vs, int as, uint32_t at, uint32_t len) {
    int stream = (id[0] - '0') * 10 + id[1] - '0';
    if (at > a->size || len > a->size - at || len > AVI_MAX_CHUNK) return 0;
    if (stream == vs && id[2] == 'd') return push(&a->video, at, len);
    if (stream == as && a->tag && id[2] == 'w' && id[3] == 'b') return push(&a->audio, at, len);
    return 0;
}

static int from_index(avi_t *a, uint32_t movi, uint32_t at, uint32_t len, int vs, int as) {
    static uint8_t e[16 * 256];
    uint32_t base = 0;
    int known = 0;
    for (uint32_t done = 0; done + 16 <= len; ) {
        uint32_t n = len - done < sizeof(e) ? (len - done) / 16 * 16 : sizeof(e);
        if (read_at(a, at + done, e, n) < 0) return AVI_ERR_IO;
        for (uint32_t i = 0; i < n; i += 16) {
            const uint8_t *p = e + i;
            uint32_t off = le32(p + 8);
            if (is(p, "rec ")) continue;
            if (!known) {                                    /* yer, movi'den ya da dosyanın başından sayılır */
                uint8_t id[4];
                if (read_at(a, movi + off, id, 4) == 0 && !memcmp(id, p, 4)) base = movi;
                else if (read_at(a, off, id, 4) < 0 || memcmp(id, p, 4)) return AVI_ERR_FORMAT;
                known = 1;
            }
            if (off > a->size || base + off + 8 > a->size) continue;
            if (take(a, p, vs, as, base + off + 8, le32(p + 12)) < 0) return AVI_ERR_MEM;
        }
        done += n;
    }
    return 0;
}

static int from_scan(avi_t *a, uint32_t at, uint32_t end, int vs, int as) {
    uint8_t h[12];
    while (at + 8 <= end && read_at(a, at, h, 8) == 0) {
        uint32_t len = le32(h + 4);
        if (is(h, "LIST")) { at += 12; continue; }           /* "rec " grubu: içindekiler sırayla okunur */
        if (take(a, h, vs, as, at + 8, len) < 0) return AVI_ERR_MEM;
        if (len > end - at - 8) break;                       /* yarım kalmış dosya */
        at += 8 + len + (len & 1);
    }
    return 0;
}

/* ── Başlık ─────────────────────────────────────────────────────────────── */

static int read_header(avi_t *a, uint32_t at, uint32_t end, int *vs, int *as) {
    int stream = -1, kind = 0;                               /* kind: 1 görüntü, 2 ses */
    uint8_t h[12], d[56];
    while (at + 8 <= end && read_at(a, at, h, 8) == 0) {
        uint32_t len = le32(h + 4), n = len < sizeof(d) ? len : sizeof(d);
        if (is(h, "LIST")) { at += 12; continue; }
        if (len > end - at - 8) return AVI_ERR_FORMAT;
        memset(d, 0, sizeof(d));
        if (read_at(a, at + 8, d, n) < 0) return AVI_ERR_IO;
        if (is(h, "strh")) {
            stream++;
            kind = is(d, "vids") && *vs < 0 ? 1 : is(d, "auds") && *as < 0 ? 2 : 0;
            if (kind == 1) { *vs = stream; a->scale = le32(d + 20); a->rate = le32(d + 24); }
            if (kind == 2) *as = stream;
        } else if (is(h, "strf") && kind == 1) {
            a->w = le32(d + 4);
            a->h = le32(d + 8);
            memcpy(a->codec, d + 16, 4);
            for (int i = 0; i < 4; i++) if (a->codec[i] <= ' ' || a->codec[i] > '~') a->codec[i] = '?';
        } else if (is(h, "strf") && kind == 2) {
            a->tag = le16(d);
            a->channels = le16(d + 2);
            a->hz = le32(d + 4);
            a->bytes_sec = le32(d + 8);
            a->align = le16(d + 12);
            a->bits = le16(d + 14);
        }
        at += 8 + len + (len & 1);
    }
    if (*vs < 0) return AVI_ERR_FORMAT;
    if (strcasecmp(a->codec, "MJPG") && strcasecmp(a->codec, "JPEG")) return AVI_ERR_CODEC;
    if (!a->w || a->w > 4096 || !a->h || a->h > 4096 || !a->rate || !a->scale || a->scale > 4000000u) return AVI_ERR_FORMAT;
    if (a->rate / a->scale > 240 || a->scale / a->rate > 60) return AVI_ERR_FORMAT;
    if ((a->tag != 1 && a->tag != 0x55) || !a->bytes_sec || (a->tag == 1 && !a->align)) a->tag = 0;        /* çözülemeyen ses: sessiz oynar */
    return 0;
}

int avi_open(avi_t *a, const char *path) {
    uint8_t h[12];
    uint32_t movi = 0, movi_end = 0, idx = 0, idx_len = 0;
    int vs = -1, as = -1, r;
    memset(a, 0, sizeof(*a));
    a->fd = open(path, O_RDONLY);
    if (a->fd < 0) return AVI_ERR_IO;
    int size = lseek(a->fd, 0, SEEK_END);
    if (size < 0) return AVI_ERR_BIG;
    a->size = (uint32_t)size;
    if (read_at(a, 0, h, 12) < 0 || !is(h, "RIFF") || !is(h + 8, "AVI ")) return AVI_ERR_FORMAT;

    for (uint32_t at = 12; at + 12 <= a->size && !idx; ) {
        if (read_at(a, at, h, 12) < 0) return AVI_ERR_IO;
        uint32_t len = le32(h + 4), end = len > a->size - at - 8 ? a->size : at + 8 + len;
        if (is(h, "LIST") && is(h + 8, "hdrl")) { if ((r = read_header(a, at + 12, end, &vs, &as)) < 0) return r; }
        else if (is(h, "LIST") && is(h + 8, "movi") && !movi) { movi = at + 8; movi_end = end; }
        else if (is(h, "idx1")) { idx = at + 8; idx_len = end - idx; }
        if (end == a->size) break;
        at = end + (len & 1);
    }
    if (vs < 0 || !movi) return AVI_ERR_FORMAT;
    r = idx ? from_index(a, movi, idx, idx_len, vs, as) : AVI_ERR_FORMAT;
    if (r == AVI_ERR_MEM) return r;
    if (r < 0 || !a->video.n) {
        a->video.n = a->audio.n = 0;
        if (from_scan(a, movi + 4, movi_end, vs, as) < 0) return AVI_ERR_MEM;
    }
    if (!a->video.n) return AVI_ERR_FORMAT;
    for (uint32_t i = 0; i < a->audio.n; i++) a->audio_bytes += a->audio.c[i].len;
    if (!a->audio_bytes) a->tag = 0;
    return 0;
}

void avi_close(avi_t *a) {
    if (a->fd >= 0) close(a->fd);
    free(a->video.c);
    free(a->audio.c);
    memset(a, 0, sizeof(*a));
    a->fd = -1;
}

/* ── Kare ───────────────────────────────────────────────────────────────── */

static int has_table(const uint8_t *d, uint32_t n) {
    for (uint32_t i = 2; i + 4 <= n && d[i] == 0xFF; ) {
        if (d[i + 1] == 0xC4) return 1;
        if (d[i + 1] == 0xDA) return 0;
        i += 2 + ((uint32_t)d[i + 2] << 8 | d[i + 3]);
    }
    return 1;                                    /* bozuk kare: çözücü karar versin */
}

int avi_frame(avi_t *a, uint32_t i, uint8_t *buf, uint32_t cap) {
    if (i >= a->video.n) return -1;
    uint32_t n = a->video.c[i].len;
    if (n < 4 || AVI_ROOM(n) > cap || read_at(a, a->video.c[i].at, buf, n) < 0 || buf[0] != 0xFF || buf[1] != 0xD8) return -1;
    if (!has_table(buf, n)) {
        memmove(buf + 2 + sizeof(STD_DHT), buf + 2, n - 2);
        memcpy(buf + 2, STD_DHT, sizeof(STD_DHT));
        n += sizeof(STD_DHT);
    }
    return (int)n;
}
