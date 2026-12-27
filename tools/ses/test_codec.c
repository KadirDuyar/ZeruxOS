/* =============================================================================
 * ZeruX OS — Codec katmanını geliştirme bilgisayarında sınar
 * File: tools/ses/test_codec.c
 * =============================================================================
 * Kullanım: test_codec DOSYA...   (DOSYA: Linux'ta /proc/asound/card0/codec#0 çıktısı)
 * Dökümdeki codec taklit edilir, sürücü ona karşı çalıştırılır ve sonuçta sesin gerçekten geçip geçmediği, sürücünün
 * bulduğu yola güvenmeden, yazılan ayarlardan hesaplanır.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hda_codec.h"

static int g_fail;
static void check(int ok, const char *what) { printf("[%s] %s\n", ok ? "PASS" : "FAIL", what); g_fail += !ok; }

/* ── Taklit codec ───────────────────────────────────────────────────────── */
typedef struct { unsigned caps, ain, aout, pincap, cfg, conn[32], nconn, sel, ctl, eapd, stream, fmt, gin[32], gout; } sim_t;
static sim_t S[256];
static unsigned g_vendor, g_rev, g_sub, g_dain, g_daout, g_first, g_last, g_coef_i, g_coef[256];

static int sim_cmd(hda_codec_t *c, uint32_t v, uint32_t *r) {
    unsigned nid = (v >> 20) & 0xFF, verb = (v >> 8) & 0xFFF, d = v & 0xFF, v4 = (v >> 16) & 0xF, d16 = v & 0xFFFF;
    sim_t *s = &S[nid];
    (void)c;
    *r = 0;
    if (v4 == 2) { s->fmt = d16; return 0; }
    if (v4 == 3) {
        if (d16 & 0x4000) s->gin[(d16 >> 8) & 0xF] = d16 & 0xFF;
        if (d16 & 0x8000) s->gout = d16 & 0xFF;
        return 0;
    }
    if (v4 == 4) { g_coef[g_coef_i & 255] = d16; return 0; }
    if (v4 == 5) { g_coef_i = d16; return 0; }
    if (v4 == 0xC) { *r = g_coef[g_coef_i & 255]; return 0; }
    switch (verb) {
        case 0xF00:
            if (d == 0) *r = g_vendor;
            else if (d == 2) *r = g_rev;
            else if (d == 4) *r = nid == 0 ? 0x10001 : (g_first << 16) | (g_last - g_first + 1);
            else if (d == 5) *r = 1;
            else if (d == 9) *r = s->caps;
            else if (d == 0xC) *r = s->pincap;
            else if (d == 0xD) *r = nid == 1 ? g_dain : s->ain;
            else if (d == 0x12) *r = nid == 1 ? g_daout : s->aout;
            else if (d == 0xE) *r = s->nconn;
            break;
        case 0xF02: for (int i = 0; i < 4; i++) if (d + i < s->nconn) *r |= s->conn[d + i] << (8 * i); break;
        case 0xF1C: *r = s->cfg; break;
        case 0xF20: *r = g_sub; break;
        case 0xF07: *r = s->ctl; break;
        case 0xF0C: *r = s->eapd; break;
        case 0x701: s->sel = d; break;
        case 0x706: s->stream = d; break;
        case 0x707: s->ctl = d; break;
        case 0x70C: s->eapd = d; break;
    }
    return 0;
}
static void no_delay(uint32_t us) { (void)us; }

static unsigned amp_caps(const char *l) {
    unsigned o, n, st, m;
    const char *p = strstr(l, "ofs=");
    return p && sscanf(p, "ofs=0x%x, nsteps=0x%x, stepsize=0x%x, mute=%u", &o, &n, &st, &m) == 4
           ? o | n << 8 | st << 16 | m << 31 : 0;
}

static int load(const char *path) {
    FILE *f = fopen(path, "r");
    char l[1024];
    int cur = 0, conn = 0;
    if (!f) return -1;
    memset(S, 0, sizeof(S));
    g_vendor = g_dain = g_daout = g_last = 0;
    g_first = 255;
    while (fgets(l, sizeof(l), f)) {
        unsigned a;
        if (!strncmp(l, "Codec:", 6) && g_vendor) break;            /* yalnızca ilk codec */
        if (sscanf(l, "Vendor Id: 0x%x", &a) == 1) g_vendor = a;
        if (sscanf(l, "Subsystem Id: 0x%x", &a) == 1) g_sub = a;
        if (sscanf(l, "Revision Id: 0x%x", &a) == 1) g_rev = a;
        if (!strncmp(l, "Default Amp-In", 14)) g_dain = amp_caps(l);
        if (!strncmp(l, "Default Amp-Out", 15)) g_daout = amp_caps(l);
        if (sscanf(l, "Node 0x%x", &a) == 1 && a < 256) {
            cur = (int)a;
            conn = 0;
            if (a < g_first) g_first = a;
            if (a > g_last) g_last = a;
            char *p = strstr(l, "wcaps 0x");
            S[a].caps = p ? (unsigned)strtoul(p + 6, 0, 16) : 0;
            for (int i = 0; i < 32; i++) S[a].gin[i] = 0x80;         /* açılışta her şey kapalı */
            S[a].gout = 0x80;
            continue;
        }
        if (!cur) continue;
        char *p;
        if (strstr(l, "Amp-In caps")) S[cur].ain = amp_caps(l);
        if (strstr(l, "Amp-Out caps")) S[cur].aout = amp_caps(l);
        if ((p = strstr(l, "Pincap 0x"))) S[cur].pincap = (unsigned)strtoul(p + 7, 0, 16);
        if ((p = strstr(l, "Pin Default 0x"))) S[cur].cfg = (unsigned)strtoul(p + 12, 0, 16);
        if (conn) {
            for (p = l; (p = strstr(p, "0x")); p += 2) if (S[cur].nconn < 32) S[cur].conn[S[cur].nconn++] = (unsigned)strtoul(p, 0, 16);
            conn = 0;
        }
        if (strstr(l, "  Connection:")) conn = 1;
    }
    fclose(f);
    return g_vendor && g_last ? 0 : -1;
}

/* Ses `nid`'e gerçekten ulaşıyor mu? Kaynakları (DAC etiketi / jak) geriye doğru izler;
 * bulunan kaynakların bit kümesini döndürür: 1 = doğru etiketli DAC, 2 = açık giriş jakı */
static int trace(unsigned nid, int depth, unsigned *mic) {
    sim_t *s = &S[nid];
    unsigned type = (s->caps >> 20) & 0xF;
    int got = 0;
    if (depth > 8) return 0;
    if (depth && type != 4 && (s->caps & 4) && (s->gout & 0x80)) return 0;
    if (type == 0) return s->stream >> 4 == 1 && s->fmt == 0x11 ? 1 : 0;
    if (type == 4 && depth) { if (s->ctl & 0x20) { *mic = *mic ? 255 : nid; return 2; } return 0; }
    for (unsigned i = 0; i < s->nconn; i++) {
        if (type != 2 && s->nconn > 1 && i != s->sel) continue;
        if ((s->caps & 2) && type != 4 && (s->gin[type == 2 ? i : 0] & 0x80)) continue;
        got |= trace(s->conn[i], depth + 1, mic);
    }
    return got;
}

/* Kernel'deki karşılığı shell_parser.c'dedir */
void cmd_printf(char *out, uint32_t max, const char *fmt, ...) { va_list a; (void)out; (void)max; va_start(a, fmt); vprintf(fmt, a); va_end(a); }

static void test_dump(const char *path) {
    static hda_codec_t c;
    char msg[200];
    if (load(path) < 0) { printf("%s: codec dokumu okunamadi\n", path); g_fail++; return; }
    memset(&c, 0, sizeof(c));
    c.cmd = sim_cmd;
    c.delay_us = no_delay;
    g_coef[0] = 0x30; g_coef[4] = 0xFFFF;
    printf("\n== %s (%08x)\n", path, g_vendor);
    int r = hda_codec_probe(&c);
    hda_codec_setup(&c, 1);
    if (getenv("VERBOSE")) hda_codec_dump(&c, NULL, 0, 1);
    check(r == 0 && c.nout > 0, "cikis yolu bulundu");
    for (unsigned i = 0; i < c.nout; i++) {
        unsigned pin = c.out[i].nid[0], m = 0;
        int ok = (S[pin].ctl & 0x40) && !((S[pin].caps & 4) && (S[pin].gout & 0x80)) && trace(pin, 0, &m) == 1 &&
                 (!(S[pin].pincap & 0x10000) || (S[pin].eapd & 2));
        snprintf(msg, sizeof(msg), "jak %02x (cfg %08x): DAC sesi ulasiyor, mikrofon karismiyor", pin, S[pin].cfg);
        check(ok, msg);
    }
    if (g_vendor == 0x10ec0662) check(!(g_coef[4] & 0x400), "ALC662-VC EAPD ayari uygulandi");
}

int main(int argc, char **argv) {
    if (argc < 2) printf("kullanim: test_codec CODEC_DOKUMU...\n");
    for (int i = 1; i < argc; i++) test_dump(argv[i]);
    printf("\n%s (%d hata)\n", g_fail ? "BASARISIZ" : "BASARILI", g_fail);
    return g_fail != 0;
}
