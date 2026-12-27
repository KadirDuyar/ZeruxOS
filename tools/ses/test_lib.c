/* =============================================================================
 * ZeruX OS — libsound testleri (geliştirme bilgisayarında çalışır)
 * File: tools/ses/test_lib.c
 * =============================================================================
 *   test_lib                        yerleşik testler
 *   test_lib wav DOSYA CIKIS.wav    çöz ve WAV yaz (karşılaştırma ve dinleme için)
 *   test_lib sfx KLASOR             bütün efektleri WAV olarak yaz
 *   test_lib fuzz N TOHUM DOSYA...  dosyaları rastgele bozarak N kez çöz
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zsound.h"

static int g_fail, g_live, g_budget = -1;
static void check(int ok, const char *what) { printf("[%s] %s\n", ok ? "PASS" : "FAIL", what); g_fail += !ok; }

static void *t_alloc(void *c, size_t n) { (void)c; if (g_budget == 0) return NULL; if (g_budget > 0) g_budget--; g_live++; return malloc(n); }
static void t_free(void *c, void *p) { (void)c; g_live--; free(p); }
static const zs_mem_t MEM = { t_alloc, t_free, 0 };

typedef struct { const uint8_t *p; uint32_t n, at, piece, fail_at; } mem_t;
static int32_t m_read(void *c, void *buf, uint32_t n) {
    mem_t *m = c;
    if (m->fail_at && m->at >= m->fail_at) return -1;
    if (n > m->n - m->at) n = m->n - m->at;
    if (m->piece && n > m->piece) n = m->piece;          /* pipe gibi parça parça */
    memcpy(buf, m->p + m->at, n);
    m->at += n;
    return (int32_t)n;
}

static uint8_t *load(const char *path, uint32_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END); *n = (uint32_t)ftell(f); rewind(f);
    uint8_t *p = malloc(*n + 1);
    if (fread(p, 1, *n, f) != *n) exit(2);
    fclose(f);
    return p;
}

static void put(uint8_t *p, uint32_t v, int n) { while (n--) { *p++ = (uint8_t)v; v >>= 8; } }
static uint32_t header(uint8_t *h, uint32_t rate, uint32_t ch, uint32_t bits, uint32_t len) {
    memcpy(h, "RIFF", 4); put(h + 4, 36 + len, 4); memcpy(h + 8, "WAVEfmt ", 8); put(h + 16, 16, 4); put(h + 20, 1, 2);
    put(h + 22, ch, 2); put(h + 24, rate, 4); put(h + 28, rate * ch * bits / 8, 4); put(h + 32, ch * bits / 8, 2);
    put(h + 34, bits, 2); memcpy(h + 36, "data", 4); put(h + 40, len, 4);
    return 44;
}
static void save(const char *path, const int16_t *s, uint32_t frames, uint32_t rate) {
    uint8_t h[44];
    FILE *f = fopen(path, "wb");
    header(h, rate, 2, 16, frames * 4);
    fwrite(h, 1, 44, f); fwrite(s, 4, frames, f); fclose(f);
}

/* 1 kHz ton taşıyan WAV */
static uint8_t *tone(uint32_t rate, uint32_t ch, uint32_t bits, uint32_t frames, uint32_t *n) {
    uint8_t *p = calloc(1, 44 + (size_t)frames * ch * bits / 8 + 64), *q = p + 44;
    header(p, rate, ch, bits, frames * ch * bits / 8);
    for (uint32_t i = 0; i < frames; i++)
        for (uint32_t c = 0; c < ch; c++, q += bits / 8) {
            double v = 0.5 * sin(2 * M_PI * 1000 * i / rate) * (c ? -1 : 1);
            if (bits == 8) *q = (uint8_t)(128 + lrint(v * 127));
            else put(q, (uint32_t)(int32_t)llrint(v * (pow(2, bits - 1) - 1)), (int)bits / 8);
        }
    *n = (uint32_t)(q - p);
    return p;
}

/* Tonun genliği ve ton dışında kalan (dB) */
static void fit(const int16_t *s, uint32_t from, uint32_t n, uint32_t ch, double f, uint32_t rate, double *amp, double *noise) {
    double a = 0, b = 0, e = 0;
    for (uint32_t i = 0; i < n; i++) { double w = 2 * M_PI * f * i / rate; a += s[(from + i) * 2 + ch] * sin(w); b += s[(from + i) * 2 + ch] * cos(w); }
    a *= 2.0 / n; b *= 2.0 / n;
    for (uint32_t i = 0; i < n; i++) { double w = 2 * M_PI * f * i / rate, d = s[(from + i) * 2 + ch] - a * sin(w) - b * cos(w); e += d * d; }
    *amp = sqrt(a * a + b * b);
    *noise = 10 * log10((e / n + 1e-9) / (*amp * *amp / 2 + 1e-9));
}

static void test_wav(void) {
    static int16_t out[48000 * 4];
    char msg[120];
    for (uint32_t bits = 8; bits <= 32; bits += 8)
        for (uint32_t ch = 1; ch <= 2; ch++) {
            uint32_t n; uint8_t *p = tone(44100, ch, bits, 20000, &n);
            mem_t src = { p, n, 0, 7, 0 };
            zs_io_t io = { m_read, &src };
            zs_dec_t *d = NULL;
            int r = zs_open(&d, &io, &MEM);
            int32_t got = r ? r : zs_read(d, out, 48000);
            double a = 0, e = 0, a2 = 0, e2;
            if (got == 20000) { fit(out, 0, 17640, 0, 1000, 44100, &a, &e); fit(out, 0, 17640, 1, 1000, 44100, &a2, &e2); }
            snprintf(msg, sizeof(msg), "WAV %u bit %u kanal: genlik %.0f, gurultu %.0f dB", bits, ch, a, e);
            check(got == 20000 && fabs(a - 16384) < 200 && fabs(a2 - a) < 2 && e < (bits == 8 ? -40 : -85) && zs_read(d, out, 10) == 0, msg);
            zs_close(d);
            free(p);
        }
    uint32_t n; uint8_t *p = tone(44100, 2, 16, 1000, &n);
    struct { const char *what; uint32_t at, v; int len, want; } bad[] = {
        { "6 kanal", 22, 6, 2, ZS_ERR_UNSUP }, { "0 kanal", 22, 0, 2, ZS_ERR_UNSUP }, { "0 Hz", 24, 0, 4, ZS_ERR_UNSUP },
        { "12 bit", 34, 12, 2, ZS_ERR_UNSUP }, { "float", 20, 3, 2, ZS_ERR_UNSUP }, { "kisa fmt", 16, 4, 4, ZS_ERR_FORMAT },
        { "dev fmt parcasi", 16, 0xFFFFFFF0, 4, ZS_ERR_FORMAT }, { "veri parcasi yok", 36, 0x41414141, 4, ZS_ERR_FORMAT },
        { "RIFF degil", 0, 0x41414141, 4, ZS_ERR_FORMAT } };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        uint8_t *q = malloc(n);
        memcpy(q, p, n);
        put(q + bad[i].at, bad[i].v, bad[i].len);
        mem_t src = { q, n, 0, 0, 0 }; zs_io_t io = { m_read, &src }; zs_dec_t *d = NULL;
        int r = zs_open(&d, &io, &MEM);
        snprintf(msg, sizeof(msg), "WAV reddi: %s", bad[i].what);
        check(r == bad[i].want && !d, msg);
        free(q);
    }
    mem_t src = { p, n, 0, 0, 0 }; zs_io_t io = { m_read, &src }; zs_dec_t *d = NULL;
    put(p + 40, 0x7FFFFFFF, 4);
    check(zs_open(&d, &io, &MEM) == 0 && zs_read(d, out, 48000) == 1000, "WAV: abartilmis veri boyu dosya sonunda kesilir");
    zs_close(d);
    src = (mem_t){ p, n, 0, 0, 2000 };
    int o = zs_open(&d, &io, &MEM), part = zs_read(d, out, 48000);
    check(o == 0 && part > 0 && part < 1000 && zs_read(d, out, 48000) == ZS_ERR_IO, "okuma hatasi bildirilir");
    zs_close(d);
    free(p);
}

static void test_mixer(void) {
    static int16_t out[48000 * 2 * 3];
    double a, e, a2, e2;
    static const uint32_t rates[] = { 8000, 11025, 22050, 44100, 48000, 96000, 192000 };
    char msg[120];
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        uint32_t n; uint8_t *p = tone(rates[i], 2, 16, rates[i], &n);
        mem_t src = { p, n, 0, 0, 0 }; zs_io_t io = { m_read, &src }; zs_dec_t *d = NULL;
        zs_mixer_t *m = zs_mixer_new(&MEM);
        zs_open(&d, &io, &MEM);
        int id = zs_play(m, d, 100);
        uint32_t len = 0;
        while (zs_mixer_active(m) && len < 140000) { zs_mix(m, out + len * 2, 100); len += 100; }
        fit(out, 1000, 43200, 0, 1000, 48000, &a, &e);
        snprintf(msg, sizeof(msg), "%6u Hz -> 48000: %.2f dB, gurultu %.0f dB, sure dogru", rates[i], 20 * log10(a / 16383.5), e);
        check(id > 0 && fabs(20 * log10(a / 16383.5)) < 0.05 && e < -72 && len >= 47900 && len <= 48300 && !zs_voice_active(m, id), msg);
        zs_mixer_free(m);
        free(p);
    }
    static int16_t s1[48000 * 2], s2[48000 * 2];
    for (int i = 0; i < 48000; i++) {
        s1[i * 2] = s1[i * 2 + 1] = (int16_t)lrint(8000 * sin(2 * M_PI * 1000 * i / 48000));
        s2[i * 2] = s2[i * 2 + 1] = (int16_t)lrint(8000 * sin(2 * M_PI * 3000 * i / 48000));
    }
    zs_mixer_t *m = zs_mixer_new(&MEM);
    int v1 = zs_play_pcm(m, s1, 48000, 48000, 100, 0), v2 = zs_play_pcm(m, s2, 48000, 48000, 50, 1);
    zs_mix(m, out, 48000 * 2);
    fit(out, 0, 48000 - 480, 0, 1000, 48000, &a, &e);
    fit(out, 0, 48000 - 480, 0, 3000, 48000, &a2, &e2);
    check(fabs(a - 8000) < 5 && fabs(a2 - 2000) < 5, "iki ses toplaniyor, 50 = -12 dB");
    check(!zs_voice_active(m, v1) && zs_voice_active(m, v2) && v1 != v2, "biten ses kapaniyor, dongu suruyor");
    fit(out, 48000, 47520, 0, 3000, 48000, &a2, &e2);
    check(fabs(a2 - 2000) < 5 && e2 < -65, "dongu eklenti yerinde citlamiyor");
    zs_voice_stop(m, v2);
    zs_mix(m, out, 1024);
    int step = 0;
    for (int i = 1; i < 1024; i++) if (abs(out[i * 2] - out[i * 2 - 2]) > step) step = abs(out[i * 2] - out[i * 2 - 2]);
    check(!zs_voice_active(m, v2) && step < 900 && out[600] == 0, "durdurma yumusak");
    int full = 0, last = 0;
    for (int i = 0; i < ZS_VOICES; i++) full += zs_play_pcm(m, s1, 48000, 48000, 100, 0) > 0;
    last = zs_play_pcm(m, s1, 48000, 48000, 100, 0);
    check(full == ZS_VOICES && last == ZS_ERR_BUSY, "17. ses reddediliyor");
    zs_mix(m, out, 48);
    int peak = 0;
    for (int i = 0; i < 48; i++) if (out[i * 2] > peak) peak = out[i * 2];
    check(peak == 32767, "asiri yuksek toplam kirpiliyor, tasmiyor");
    check(zs_voice_volume(m, v2, 100) == ZS_ERR_ARG && zs_voice_volume(m, -5, 1) == ZS_ERR_ARG, "eski ve gecersiz ses numarasi reddedilir");
    check(zs_play_pcm(m, s1, 10, 100, 100, 0) < 0 && zs_play(m, NULL, 100) < 0, "gecersiz parametreler reddedilir");
    zs_mixer_free(m);
    m = zs_mixer_new(&MEM);
    g_budget = 0;
    check(zs_sfx_play(m, ZS_SFX_CLICK, 100) == ZS_ERR_MEM && zs_mixer_new(&MEM) == NULL, "bellek bitince hata doner");
    g_budget = -1;
    zs_mixer_free(m);
}

static void test_sfx(const char *dir) {
    static int16_t s[48000 * 2 * 4];
    char msg[400];
    for (int id = 0; id < ZS_SFX_COUNT; id++) {
        uint32_t n = zs_sfx_frames(id);
        int peak = 0, clip = 0, jump = 0;
        double dc = 0;
        int r = zs_sfx_render(id, s, n);
        for (uint32_t i = 0; i < n * 2; i++) {
            int v = abs(s[i]);
            dc += s[i];
            if (v > peak) peak = v;
            if (v >= 32700) clip++;
            if (i >= 2 && abs(s[i] - s[i - 2]) > jump) jump = abs(s[i] - s[i - 2]);
        }
        snprintf(msg, sizeof(msg), "efekt %-8s %4u ms, tepe %%%d, kirpilma yok, bas/son sessiz", zs_sfx_name(id), n / 48, peak * 100 / 32768);
        check(r == 0 && peak > 4000 && !clip && abs(s[0]) < 50 && abs(s[n * 2 - 1]) < 50 && fabs(dc / n) < 100, msg);
        if (dir) { snprintf(msg, sizeof(msg), "%s/%s.wav", dir, zs_sfx_name(id)); save(msg, s, n, 48000); }
    }
    check(zs_sfx_frames(99) == 0 && zs_sfx_frames(-1) == 0 && zs_sfx_render(0, s, 10) == ZS_ERR_ARG, "gecersiz efekt reddedilir");
}

static int decode(const uint8_t *p, uint32_t n, int16_t **out, uint32_t *rate, uint32_t piece) {
    mem_t src = { p, n, 0, piece, 0 }; zs_io_t io = { m_read, &src }; zs_dec_t *d = NULL;
    int r = zs_open(&d, &io, &MEM);
    if (r < 0) return r;
    uint32_t cap = 0, len = 0;
    int16_t *s = NULL;
    for (;;) {
        if (len + 4096 > cap) s = realloc(s, (cap = cap * 2 + 8192) * 4);
        int32_t k = zs_read(d, s + len * 2, 4096);
        if (k <= 0) break;
        len += (uint32_t)k;
        if (len > 200000000u / 4) break;
    }
    *rate = zs_rate(d);
    zs_close(d);
    if (out) *out = s; else free(s);
    return (int)len;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "wav")) {
        uint32_t n, rate; int16_t *s; uint8_t *p = load(argv[2], &n);
        int r = decode(p, n, &s, &rate, 0);
        if (r < 0) { printf("hata %d\n", r); return 1; }
        save(argv[3], s, (uint32_t)r, rate);
        free(s);
        free(p);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "sfx")) { test_sfx(argv[2]); return g_fail != 0; }
    if (argc > 4 && !strcmp(argv[1], "fuzz")) {
        int rounds = atoi(argv[2]), opened = 0;
        srand((unsigned)atoi(argv[3]));
        for (int k = 0; k < rounds; k++) {
            uint32_t n, rate; uint8_t *p = load(argv[4 + k % (argc - 4)], &n);
            uint32_t from = n > 30000 ? (uint32_t)rand() % (n - 30000) : 0;
            if (k % 3 == 0) from = 0;
            uint32_t len = n - from < 30000 ? n - from : 30000;
            uint8_t *q = malloc(len);                                 /* tam boy: taşma hemen yakalansın */
            memcpy(q, p + from, len);
            for (int c = rand() % 60; c > 0; c--) q[(uint32_t)rand() % (c % 4 ? len : len < 200 ? len : 200)] = (uint8_t)rand();
            if (rand() % 4 == 0) len = (uint32_t)rand() % len;
            opened += decode(q, len, NULL, &rate, (uint32_t)rand() % 50) >= 0;
            free(q); free(p);
        }
        printf("[%s] fuzz: %d bozuk dosya, %d tanesi acildi, cokme ve sizinti yok\n", g_live ? "FAIL" : "PASS", rounds, opened);
        return g_live != 0;
    }
    test_wav();
    test_mixer();
    test_sfx(NULL);
    check(g_live == 0, "bellek sizintisi yok");
    printf("%s (%d hata)\n", g_fail ? "BASARISIZ" : "BASARILI", g_fail);
    return g_fail != 0;
}
