/* =============================================================================
 * ZeruX OS — libsound: sistem ses efektleri
 * File: user_apps/libsound/zs_sfx.c
 * =============================================================================
 * Efektler özgündür ve dosya gerektirmez: her biri aşağıdaki nota tablolarından
 * hesaplanır. Yeni efekt: bir nota tablosu yazın, g_sfx'e ve zsound.h'deki listeye ekleyin.
 */
#include "zs_internal.h"
#include "zs_tables.h"

enum { BELL, PAD, SOFT };                /* çan, yumuşak dolgu, sade ton */

typedef struct {
    uint16_t at_ms, len_ms;
    uint16_t hz10, end10;                /* 0,1 Hz; end10 != 0 ise ton oraya kayar */
    uint8_t  kind, level;                /* level 0..100 */
    int8_t   pan;                        /* -100 sol .. 100 sağ */
} note_t;

typedef struct { uint16_t mul, level, decay; } partial_t;    /* frekans katı %, düzey %, sönme ms */
typedef struct { uint16_t attack_ms; partial_t p[4]; } voice_def_t;

static const voice_def_t g_kind[] = {
    [BELL] = { 2,   { { 100, 100, 420 }, { 200, 45, 260 }, { 301, 22, 130 }, { 542, 10, 60 } } },
    [PAD]  = { 260, { { 100, 100, 1500 }, { 200, 30, 1100 }, { 300, 12, 800 }, { 50, 35, 1700 } } },
    [SOFT] = { 4,   { { 100, 100, 120 }, { 200, 18, 70 }, { 0, 0, 1 }, { 0, 0, 1 } } },
};

/* Re majör 9: alttan kurulan akor, üstünde yükselen çanlar */
static const note_t g_boot[] = {
    {    0, 2700,  1468, 0, PAD, 16, -30 }, {   60, 2640,  2200, 0, PAD, 14,  30 },
    {  160, 2540,  2937, 0, PAD, 10, -50 }, {  260, 2440,  3700, 0, PAD, 8,  50 },
    {  420, 1500,  5873, 0, BELL, 14, -40 }, {  590, 1500,  7400, 0, BELL, 13,  35 },
    {  760, 1600,  8800, 0, BELL, 13, -20 }, {  960, 1700, 13185, 0, BELL, 14,  25 },
    { 1240, 1500, 11747, 0, BELL, 12,   0 },
};
static const note_t g_login[] = {
    {   0,  900,  5873, 0, BELL, 24, -25 }, { 110, 900,  8800, 0, BELL, 24, 25 }, { 230, 1000, 11747, 0, BELL, 26, 0 },
};
/* Açılışın tersi: çanlar iner, akor söner */
static const note_t g_shutdown[] = {
    {   0, 1700,  1468, 0, PAD, 16, -30 }, {   0, 1700,  2200, 0, PAD, 13, 30 },
    {   0,  900, 11747, 0, BELL, 14,  20 }, { 200, 900,  8800, 0, BELL, 14, -20 },
    { 400, 1000,  7400, 0, BELL, 14, 20 }, { 620, 1080,  5873, 0, BELL, 15, 0 },
};
static const note_t g_notify[] = { { 0, 600, 8800, 0, BELL, 27, -15 }, { 120, 700, 13185, 0, BELL, 24, 15 } };
static const note_t g_error[]  = {
    { 0, 200, 3111, 0, SOFT, 31, 0 }, { 0, 200, 2200, 0, SOFT, 24, 0 },
    { 170, 330, 2333, 0, SOFT, 33, 0 }, { 170, 330, 1650, 0, SOFT, 25, 0 },
};
/* Takılınca iki nota yükselir, çıkarılınca aynı ikisi iner */
static const note_t g_attach[] = { { 0, 300, 5233, 0, BELL, 26, -20 }, { 110, 480, 7840, 0, BELL, 28, 20 } };
static const note_t g_detach[] = { { 0, 300, 7840, 0, BELL, 26, 20 }, { 110, 480, 5233, 0, BELL, 28, -20 } };
static const note_t g_click[]  = { { 0, 24, 21000, 14000, SOFT, 30, 0 } };
static const note_t g_open[]   = { { 0, 150, 5000, 9000, SOFT, 30, 0 }, { 40, 150, 10000, 13500, SOFT, 12, 0 } };
static const note_t g_close[]  = { { 0, 150, 9000, 4500, SOFT, 30, 0 }, { 0, 110, 13500, 8000, SOFT, 10, 0 } };

#define NOTES(t) t, (uint16_t)(sizeof(t) / sizeof((t)[0]))
static const struct { const char *name; const note_t *notes; uint16_t count, ms, echo; } g_sfx[ZS_SFX_COUNT] = {
    [ZS_SFX_BOOT]     = { "startup",  NOTES(g_boot),     3100, 38 },
    [ZS_SFX_LOGIN]    = { "login",  NOTES(g_login),    1500, 28 },
    [ZS_SFX_SHUTDOWN] = { "shutdown", NOTES(g_shutdown), 2100, 34 },
    [ZS_SFX_NOTIFY]   = { "notify", NOTES(g_notify),  1100, 25 },
    [ZS_SFX_ERROR]    = { "error",    NOTES(g_error),     500, 0 },
    [ZS_SFX_CLICK]    = { "click",     NOTES(g_click),      30, 0 },
    [ZS_SFX_OPEN]     = { "open",      NOTES(g_open),      200, 0 },
    [ZS_SFX_CLOSE]    = { "close",   NOTES(g_close),     160, 0 },
    [ZS_SFX_ATTACH]   = { "attach",   NOTES(g_attach),    650, 12 },
    [ZS_SFX_DETACH]   = { "detach",   NOTES(g_detach),    650, 12 },
};

#define MS (ZS_RATE / 1000)

const char *zs_sfx_name(int id)   { return id >= 0 && id < ZS_SFX_COUNT ? g_sfx[id].name : ""; }
uint32_t    zs_sfx_frames(int id) { return id >= 0 && id < ZS_SFX_COUNT ? g_sfx[id].ms * (uint32_t)MS : 0; }

/* phase: 2^32 = tam devir. Q15 */
static int32_t sine(uint32_t phase) {
    uint32_t p = phase - (1u << 30), i = p >> 25;                    /* cos tablosundan */
    int32_t a = zt_cos64[i] >> 13, b = zt_cos64[(i + 1) & 127] >> 13;
    return a + (((b - a) * (int32_t)((p >> 13) & 0xFFF)) >> 12);
}

static void add_partial(int16_t *out, uint32_t frames, const note_t *n, const partial_t *p, uint32_t attack) {
    uint32_t start = n->at_ms * (uint32_t)MS, len = n->len_ms * (uint32_t)MS, rise = attack * MS;
    if (!p->level || start >= frames) return;
    if (len > frames - start) len = frames - start;
    out += start * 2;

    uint32_t f0 = zs_muldiv(n->hz10 * 8948u, p->mul, 100), f1 = n->end10 ? zs_muldiv(n->end10 * 8948u, p->mul, 100) : f0;
    uint32_t pl = 0, pr = 0, step = f0;
    int32_t amp = 32768 * n->level / 100 * p->level / 100, env = 1 << 30;
    int32_t gl = n->pan > 0 ? 100 - n->pan / 2 : 100, gr = n->pan < 0 ? 100 + n->pan / 2 : 100;
    int32_t loss = (int32_t)(65536u * 16 / (p->decay * (uint32_t)MS));      /* 16 karede sönme, Q16 */
    const uint32_t fade = 5 * MS;

    for (uint32_t i = 0; i < len; i++, out += 2) {
        if (i % 16 == 0) {
            env -= (int32_t)(((int64_t)env * loss) >> 16);
            step = f0 + (uint32_t)((int32_t)(f1 - f0) / (int32_t)(len / 16 + 1) * (int32_t)(i / 16));
        }
        int32_t e = env >> 15;
        if (i < rise) e = (int32_t)((uint32_t)e * (i >> 2) / (rise >> 2));
        if (len - i < fade) e = e * (int32_t)(len - i) / (int32_t)fade;     /* sonda çıtlama olmasın */
        e = (e * (amp >> 1)) >> 14;
        out[0] = zs_clip16(out[0] + ((sine(pl) * e >> 15) * gl) / 100);
        out[1] = zs_clip16(out[1] + ((sine(pr) * e >> 15) * gr) / 100);
        pl += step;
        pr += step + (step >> 10);                                          /* hafif akort farkı: genişlik */
    }
}

int zs_sfx_render(int id, int16_t *out, uint32_t frames) {
    uint32_t total = zs_sfx_frames(id);
    if (!total || !out || frames < total) return ZS_ERR_ARG;
    for (uint32_t i = 0; i < frames * 2; i++) ((volatile int16_t *)out)[i] = 0;
    for (uint32_t k = 0; k < g_sfx[id].count; k++) {
        const note_t *n = &g_sfx[id].notes[k];
        const voice_def_t *v = &g_kind[n->kind];
        for (uint32_t j = 0; j < 4; j++) add_partial(out, total, n, &v->p[j], v->attack_ms);
    }
    /* Çapraz yankı: sol sağa, sağ sola döner. Yerinde yapılır, ek bellek istemez */
    int32_t echo = g_sfx[id].echo;
    const uint32_t delay = 137 * MS;
    for (uint32_t i = delay; echo && i < total; i++) {
        out[i * 2]     = zs_clip16(out[i * 2] + out[(i - delay) * 2 + 1] * echo / 100);
        out[i * 2 + 1] = zs_clip16(out[i * 2 + 1] + out[(i - delay) * 2] * echo / 100);
    }
    const uint32_t fade = 40 * MS < total / 4 ? 40 * MS : total / 4;
    for (uint32_t i = 0; i < fade; i++) {
        int16_t *p = out + (total - 1 - i) * 2;
        p[0] = (int16_t)(p[0] * (int32_t)i / (int32_t)fade);
        p[1] = (int16_t)(p[1] * (int32_t)i / (int32_t)fade);
    }
    return 0;
}
