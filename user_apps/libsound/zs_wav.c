/* =============================================================================
 * ZeruX OS — libsound: WAV çözücü, biçim tanıma, ortak okuma işlevleri
 * File: user_apps/libsound/zs_wav.c
 * =============================================================================
 */
#include "zs_internal.h"

#define FRAME_MAX 8u                     /* 2 kanal x 32 bit */

int32_t zs_io_full(const zs_io_t *io, void *buf, uint32_t n) {
    uint32_t got = 0;
    while (got < n) {
        int32_t r = io->read(io->ctx, (uint8_t *)buf + got, n - got);
        if (r < 0 || (uint32_t)r > n - got) return ZS_ERR_IO;
        if (r == 0) break;
        got += (uint32_t)r;
    }
    return (int32_t)got;
}

void *zs_zalloc(const zs_mem_t *mem, size_t n) {
    volatile uint8_t *p = mem->alloc(mem->ctx, n);       /* volatile: memset çağrısına dönüşmesin */
    for (size_t i = 0; p && i < n; i++) p[i] = 0;
    return (void *)p;
}

typedef struct {
    zs_dec_t d;
    uint32_t left;                       /* okunmamış veri baytı */
    uint32_t bytes, frame;               /* örnek ve kare boyu */
    uint8_t  buf[ZS_CHUNK * FRAME_MAX];
} wav_t;

static uint32_t le(const uint8_t *p, int n) {
    uint32_t v = 0;
    while (n--) v = (v << 8) | p[n];
    return v;
}

static int tag_is(const uint8_t *p, const char *s) { return p[0] == s[0] && p[1] == s[1] && p[2] == s[2] && p[3] == s[3]; }

static int32_t wav_read(zs_dec_t *d, int16_t *out, uint32_t frames) {
    wav_t *w = (wav_t *)d;
    uint32_t done = 0;
    while (done < frames && w->left >= w->frame) {
        uint32_t n = frames - done;
        if (n > ZS_CHUNK) n = ZS_CHUNK;
        if (n > w->left / w->frame) n = w->left / w->frame;
        int32_t got = zs_io_full(&d->io, w->buf, n * w->frame);
        if (got < 0) return done ? (int32_t)done : got;
        if ((uint32_t)got < n * w->frame) { w->left = 0; n = (uint32_t)got / w->frame; }   /* dosya kısa */
        else w->left -= n * w->frame;

        const uint8_t *p = w->buf;
        for (uint32_t i = 0; i < n; i++, out += 2) {
            for (uint32_t c = 0; c < d->channels; c++, p += w->bytes)
                out[c] = w->bytes == 1 ? (int16_t)((p[0] - 128) * 256) : (int16_t)le(p + w->bytes - 2, 2);
            if (d->channels == 1) out[1] = out[0];
        }
        done += n;
        if (n == 0) break;
    }
    return (int32_t)done;
}

static int skip(wav_t *w, uint32_t n) {
    while (n) {
        uint32_t k = n < sizeof(w->buf) ? n : (uint32_t)sizeof(w->buf);
        int32_t r = zs_io_full(&w->d.io, w->buf, k);
        if (r < 0) return r;
        if ((uint32_t)r < k) return ZS_ERR_FORMAT;
        n -= k;
    }
    return 0;
}

static int wav_header(wav_t *w) {
    uint8_t h[40];
    for (;;) {
        int32_t r = zs_io_full(&w->d.io, h, 8);
        if (r < 0) return r;
        if (r < 8) return ZS_ERR_FORMAT;
        uint32_t len = le(h + 4, 4);
        if (tag_is(h, "data")) {
            if (!w->frame) return ZS_ERR_FORMAT;
            w->left = len ? len : 0xFFFFFFFFu;           /* yarım kalmış kayıt: dosyanın sonuna kadar */
            return 0;
        }
        if (len > 0x7FFFFFFFu) return ZS_ERR_FORMAT;
        uint32_t rest = len + (len & 1);
        if (tag_is(h, "fmt ")) {
            uint32_t k = len < 40 ? 16 : 40;
            if (len < 16) return ZS_ERR_FORMAT;
            if ((r = zs_io_full(&w->d.io, h, k)) < 0) return r;
            if ((uint32_t)r < k) return ZS_ERR_FORMAT;
            rest -= k;
            uint32_t tag = le(h, 2), bits = le(h + 14, 2);
            if (tag == 0xFFFE && k == 40) tag = le(h + 24, 2);       /* WAVE_FORMAT_EXTENSIBLE */
            w->d.channels = le(h + 2, 2);
            w->d.rate = le(h + 4, 4);
            if (tag != 1 || w->d.channels < 1 || w->d.channels > 2 || w->d.rate < ZS_RATE_MIN || w->d.rate > ZS_RATE_MAX ||
                (bits != 8 && bits != 16 && bits != 24 && bits != 32)) return ZS_ERR_UNSUP;
            w->bytes = bits / 8;
            w->frame = w->bytes * w->d.channels;
        }
        int s = skip(w, rest);
        if (s < 0) return s;
    }
}

int zs_wav_open(zs_dec_t **out, const zs_io_t *io, const zs_mem_t *mem, const uint8_t head[12]) {
    (void)head;
    wav_t *w = zs_zalloc(mem, sizeof(*w));
    if (!w) return ZS_ERR_MEM;
    w->d.read = wav_read;
    w->d.mem = *mem;
    w->d.io = *io;
    w->d.type = ZS_WAV;
    int r = wav_header(w);
    if (r < 0) { mem->free(mem->ctx, w); return r; }
    *out = &w->d;
    return 0;
}

uint32_t zs_wav_left(const zs_dec_t *d) {
    const wav_t *w = (const wav_t *)d;
    return d->type == ZS_WAV ? w->left / w->frame : 0;
}

uint32_t zs_wav_skip(zs_dec_t *d, uint32_t frames) {
    wav_t *w = (wav_t *)d;
    uint32_t left = zs_wav_left(d), n = frames < left ? frames : left;
    if (!n) return 0;
    w->left -= n * w->frame;
    return n * w->frame;
}

/* ── Ortak giriş ────────────────────────────────────────────────────────── */

int zs_open(zs_dec_t **out, const zs_io_t *io, const zs_mem_t *mem) {
    uint8_t h[12] = { 0 };
    if (!out || !io || !io->read || !mem || !mem->alloc || !mem->free) return ZS_ERR_ARG;
    *out = NULL;
    int32_t r = zs_io_full(io, h, 12);
    if (r < 0) return r;
    if (r < 12) return ZS_ERR_FORMAT;
    if (tag_is(h, "RIFF") && tag_is(h + 8, "WAVE")) return zs_wav_open(out, io, mem, h);
    return zs_mp3_open(out, io, mem, h);
}

int32_t  zs_read(zs_dec_t *d, int16_t *out, uint32_t frames) {
    if (!d || !out || frames > 0x1000000u) return ZS_ERR_ARG;
    return d->read(d, out, frames);
}
uint32_t zs_rate(const zs_dec_t *d)     { return d->rate; }
uint32_t zs_channels(const zs_dec_t *d) { return d->channels; }
int      zs_type(const zs_dec_t *d)     { return d->type; }
void     zs_close(zs_dec_t *d) {
    if (d) { zs_mem_t m = d->mem; m.free(m.ctx, d); }
}
