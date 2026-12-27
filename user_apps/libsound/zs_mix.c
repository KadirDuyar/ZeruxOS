/* =============================================================================
 * ZeruX OS — libsound: hız çevirici ve karıştırıcı
 * File: user_apps/libsound/zs_mix.c
 * =============================================================================
 * Hız çevirme pencereli sinc süzgeciyledir: her çıkış karesi, zamanda denk geldiği noktanın
 * iki yanındaki giriş karelerinin ağırlıklı toplamıdır. Hız düşerken süzgeç aynı oranda
 * genişler, yeni hızda temsil edilemeyen tizler katlanmadan silinir. Zaman kesri out_rate
 * paydalı tam sayıdır; uzun parçalarda kayma birikmez.
 */
#include "zs_internal.h"
#include "zs_tables.h"

/* ── Hız çevirici ───────────────────────────────────────────────────────── */

int zs_rs_init(zs_resampler_t *r, uint32_t in, uint32_t out) {
    const uint32_t unit = ZT_SINC_STEPS << 12;
    if (in < ZS_RATE_MIN || in > ZS_RATE_MAX || out < ZS_RATE_MIN || out > ZS_RATE_MAX || in > out * 6) return ZS_ERR_ARG;
    r->in_rate = in;
    r->out_rate = out;
    r->frac = 0;
    r->step = unit;
    r->scale = 32768;
    r->half = ZT_SINC_ZERO;
    if (out < in) {
        r->step = zs_muldiv(unit, out, in);
        r->scale = zs_muldiv(32768, out, in);
        r->half = zs_muldiv(ZT_SINC_ZERO, in, out) + 1;
    }
    r->count = r->half - 1;                              /* ilk karenin sol yanı sessizlik */
    for (uint32_t i = 0; i < r->count * 2; i++) r->buf[i] = 0;
    return 0;
}

uint32_t zs_rs_max_out(const zs_resampler_t *r, uint32_t n) { return zs_muldiv(n, r->out_rate, r->in_rate) + 2; }

static inline int32_t sinc_at(uint32_t q12) {
    uint32_t i = q12 >> 12;
    int32_t a = zt_sinc[i];
    return a + (((zt_sinc[i + 1] - a) * (int32_t)(q12 & 0xFFF)) >> 12);
}

uint32_t zs_rs_process(zs_resampler_t *r, const int16_t *in, uint32_t n, int16_t *out) {
    if (n > ZS_CHUNK) n = ZS_CHUNK;
    if (r->in_rate == r->out_rate) {                     /* aynı hız: örneklere dokunma */
        for (uint32_t i = 0; i < n * 2; i++) out[i] = in[i];
        return n;
    }
    for (uint32_t i = 0; i < n * 2; i++) r->buf[r->count * 2 + i] = in[i];
    r->count += n;

    const uint32_t end = (ZT_SINC_ZERO * ZT_SINC_STEPS) << 12;
    uint32_t pos = r->half - 1, made = 0;                /* çıkış anının hemen solundaki kare */
    while (pos + r->half < r->count) {
        uint32_t f = (uint32_t)(((uint64_t)zs_muldiv(r->frac, 1u << 14, r->out_rate) * r->step) >> 14);
        int64_t sl = 0, sr = 0;
        for (uint32_t side = 0; side < 2; side++) {
            uint32_t q = side ? r->step - f : f;
            for (uint32_t k = 0; q < end && k < r->half; q += r->step, k++) {
                const int16_t *p = r->buf + (side ? pos + 1 + k : pos - k) * 2;
                int32_t c = sinc_at(q);
                sl += c * p[0];
                sr += c * p[1];
            }
        }
        out[made * 2]     = zs_clip16((int32_t)((sl * (int32_t)r->scale + (1 << 29)) >> 30));
        out[made * 2 + 1] = zs_clip16((int32_t)((sr * (int32_t)r->scale + (1 << 29)) >> 30));
        made++;
        r->frac += r->in_rate;
        while (r->frac >= r->out_rate) { r->frac -= r->out_rate; pos++; }
    }
    uint32_t drop = pos - (r->half - 1);
    for (uint32_t i = 0; i < (r->count - drop) * 2; i++) r->buf[i] = r->buf[i + drop * 2];
    r->count -= drop;
    return made;
}

/* ── Karıştırıcı ────────────────────────────────────────────────────────── */

#define BLOCK   256u
#define OUT_MAX (ZS_CHUNK * 6 + 2)                       /* 8000 -> 48000 */

typedef struct {
    int       used, paused, stopping, ended;
    uint32_t  serial;
    zs_dec_t *dec;                                       /* ya çözücü ya bellekteki ses */
    const int16_t *pcm;
    uint32_t  frames, at;
    int       loop;
    int32_t   gain, target;                              /* Q15; blok boyunca kayar */
    uint32_t  tail;                                      /* bitişte süzgece itilecek sessizlik */
    zs_resampler_t rs;
    uint32_t  have, from;
    int16_t   ready[OUT_MAX * 2];                        /* 48 kHz'e çevrilmiş, karıştırılmayı bekleyen */
} voice_t;

struct zs_mixer {
    zs_mem_t mem;
    voice_t *voice[ZS_VOICES];                           /* ilk kullanımda ayrılır */
    uint32_t serial;
    int32_t  gain, target;
    int16_t *sfx[ZS_SFX_COUNT];
    int16_t  in[ZS_CHUNK * 2];
    int32_t  acc[BLOCK * 2];
};

/* Kulak logaritmik duyar: karesel eğri, 100 -> 0 dB, 50 -> -12 dB */
static int32_t gain_of(uint32_t percent) {
    if (percent > 100) percent = 100;
    return (int32_t)(percent * percent * 32768u / 10000u);
}

zs_mixer_t *zs_mixer_new(const zs_mem_t *mem) {
    if (!mem || !mem->alloc || !mem->free) return NULL;
    zs_mixer_t *m = zs_zalloc(mem, sizeof(*m));
    if (!m) return NULL;
    m->mem = *mem;
    m->gain = m->target = 32768;
    return m;
}

static void voice_end(voice_t *v) {
    zs_close(v->dec);
    v->dec = NULL;
    v->pcm = NULL;
    v->used = 0;
}

void zs_mixer_free(zs_mixer_t *m) {
    if (!m) return;
    zs_mem_t mem = m->mem;
    for (int i = 0; i < ZS_VOICES; i++)
        if (m->voice[i]) { if (m->voice[i]->used) voice_end(m->voice[i]); mem.free(mem.ctx, m->voice[i]); }
    for (int i = 0; i < ZS_SFX_COUNT; i++) if (m->sfx[i]) mem.free(mem.ctx, m->sfx[i]);
    mem.free(mem.ctx, m);
}

/* Boş kanal hazırlar; dönüş ses numarası ya da hata. Numara yeniden kullanılmaz:
 * bitmiş bir sesin numarası, aynı kanaldaki yeni sesi etkilemez. */
static int voice_new(zs_mixer_t *m, uint32_t rate, uint32_t volume, voice_t **out) {
    int i = 0;
    while (i < ZS_VOICES && m->voice[i] && m->voice[i]->used) i++;
    if (i == ZS_VOICES) return ZS_ERR_BUSY;
    if (!m->voice[i] && !(m->voice[i] = zs_zalloc(&m->mem, sizeof(voice_t)))) return ZS_ERR_MEM;
    voice_t *v = m->voice[i];
    int r = zs_rs_init(&v->rs, rate, ZS_RATE);
    if (r < 0) return r;
    m->serial = (m->serial + 1) & 0x3FFFFFF;
    if (!m->serial) m->serial = 1;
    v->serial = m->serial;
    v->used = 1;
    v->paused = v->stopping = v->ended = v->loop = 0;
    v->dec = NULL;
    v->pcm = NULL;
    v->at = v->frames = v->have = v->from = 0;
    v->gain = v->target = gain_of(volume);
    v->tail = rate == ZS_RATE ? 0 : v->rs.half;
    *out = v;
    return (int)(v->serial * ZS_VOICES + (uint32_t)i);
}

static voice_t *voice_get(const zs_mixer_t *m, int id) {
    if (!m || id <= 0) return NULL;
    voice_t *v = m->voice[id % ZS_VOICES];
    return v && v->used && v->serial == (uint32_t)id / ZS_VOICES ? v : NULL;
}

int zs_play(zs_mixer_t *m, zs_dec_t *d, uint32_t volume) {
    voice_t *v;
    if (!m || !d) { zs_close(d); return ZS_ERR_ARG; }
    int id = voice_new(m, d->rate, volume, &v);
    if (id < 0) zs_close(d);
    else v->dec = d;
    return id;
}

int zs_play_pcm(zs_mixer_t *m, const int16_t *pcm, uint32_t frames, uint32_t rate, uint32_t volume, int loop) {
    voice_t *v;
    if (!m || !pcm || !frames) return ZS_ERR_ARG;
    int id = voice_new(m, rate, volume, &v);
    if (id < 0) return id;
    v->pcm = pcm;
    v->frames = frames;
    v->loop = loop;
    return id;
}

int zs_voice_volume(zs_mixer_t *m, int id, uint32_t volume) {
    voice_t *v = voice_get(m, id);
    if (!v) return ZS_ERR_ARG;
    if (!v->stopping) v->target = gain_of(volume);
    return 0;
}
int zs_voice_pause(zs_mixer_t *m, int id, int on) {
    voice_t *v = voice_get(m, id);
    if (!v) return ZS_ERR_ARG;
    v->paused = on != 0;
    return 0;
}
void zs_voice_stop(zs_mixer_t *m, int id) {
    voice_t *v = voice_get(m, id);
    if (!v) return;
    if (v->paused) { voice_end(v); return; }
    v->stopping = 1;
    v->target = 0;
}
int  zs_voice_active(const zs_mixer_t *m, int id) { return voice_get(m, id) != NULL; }
void zs_master_volume(zs_mixer_t *m, uint32_t volume) { if (m) m->target = gain_of(volume); }

uint32_t zs_mixer_active(const zs_mixer_t *m) {
    uint32_t n = 0;
    for (int i = 0; m && i < ZS_VOICES; i++) if (m->voice[i] && m->voice[i]->used) n++;
    return n;
}

/* Kaynaktan bir parça al, 48 kHz'e çevir. 0 = kaynak bitti */
static int refill(zs_mixer_t *m, voice_t *v) {
    uint32_t n = 0;
    if (!v->ended) {
        if (v->dec) {
            int32_t r = zs_read(v->dec, m->in, ZS_CHUNK);
            if (r > 0) n = (uint32_t)r;
        } else {
            while (n < ZS_CHUNK) {
                if (v->at == v->frames) { if (!v->loop) break; v->at = 0; }
                m->in[n * 2] = v->pcm[v->at * 2];
                m->in[n * 2 + 1] = v->pcm[v->at * 2 + 1];
                n++;
                v->at++;
            }
        }
        if (n == 0) v->ended = 1;
    }
    if (v->ended) {                                      /* süzgeçte kalan son kareler de çıksın */
        n = v->tail < ZS_CHUNK ? v->tail : ZS_CHUNK;
        if (!n) return 0;
        for (uint32_t i = 0; i < n * 2; i++) m->in[i] = 0;
        v->tail -= n;
    }
    v->have = zs_rs_process(&v->rs, m->in, n, v->ready);
    v->from = 0;
    return 1;
}

static void mix_voice(zs_mixer_t *m, voice_t *v, uint32_t n) {
    int32_t from = v->gain, diff = v->target - v->gain;
    uint32_t done = 0;
    while (done < n) {
        if (!v->have) { if (!refill(m, v)) break; continue; }
        const int16_t *p = v->ready + v->from * 2;
        uint32_t k = v->have < n - done ? v->have : n - done;
        for (uint32_t i = 0; i < k; i++, done++, p += 2) {
            int32_t g = from + diff * (int32_t)done / (int32_t)n;
            m->acc[done * 2]     += (p[0] * g) >> 15;
            m->acc[done * 2 + 1] += (p[1] * g) >> 15;
        }
        v->from += k;
        v->have -= k;
    }
    v->gain = v->target;
    if (done < n || v->stopping) voice_end(v);
}

void zs_mix(zs_mixer_t *m, int16_t *out, uint32_t frames) {
    while (m && out && frames) {
        uint32_t n = frames < BLOCK ? frames : BLOCK;
        for (uint32_t i = 0; i < n * 2; i++) m->acc[i] = 0;
        for (int i = 0; i < ZS_VOICES; i++)
            if (m->voice[i] && m->voice[i]->used && !m->voice[i]->paused) mix_voice(m, m->voice[i], n);
        int32_t diff = m->target - m->gain;
        for (uint32_t i = 0; i < n; i++) {
            int32_t g = m->gain + diff * (int32_t)i / (int32_t)n;
            *out++ = zs_clip16((int32_t)(((int64_t)m->acc[i * 2] * g) >> 15));
            *out++ = zs_clip16((int32_t)(((int64_t)m->acc[i * 2 + 1] * g) >> 15));
        }
        m->gain = m->target;
        frames -= n;
    }
}

int zs_sfx_play(zs_mixer_t *m, int id, uint32_t volume) {
    uint32_t n = zs_sfx_frames(id);
    if (!m || !n) return ZS_ERR_ARG;
    if (!m->sfx[id]) {
        int16_t *p = m->mem.alloc(m->mem.ctx, (size_t)n * 4);
        if (!p) return ZS_ERR_MEM;
        zs_sfx_render(id, p, n);
        m->sfx[id] = p;
    }
    return zs_play_pcm(m, m->sfx[id], n, ZS_RATE, volume, 0);
}
