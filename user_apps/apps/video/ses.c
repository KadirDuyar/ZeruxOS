/* =============================================================================
 * ZeruX OS — Video: ses
 * File: user_apps/apps/video/ses.c
 * =============================================================================
 * AVI ham PCM taşır; libsound WAV bekler: başına bir WAV başlığı konur. MP3 olduğu gibi verilir.
 * Aygıtı ayrı bir thread besler: büyük bir karenin açılması uzasa da ses kesilmez.
 * Duyulan zaman = karıştırılan ses - aygıtın kuyruğunda bekleyen ses.
 */
#include "ses.h"
#include "errno.h"
#include "lang.h"
#include "onden.h"
#include "poll.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "zsound.h"
#include <pthread.h>

#define STEP     512u                            /* aygıt "yazılabilir" dediğinde en az 1024 kare yer vardır */
#define QUEUE_MS 150u                            /* aygıtın dolu kuyruğu (kernel hda.c: HDA_QUEUE_MAX) */

static void *heap_alloc(void *ctx, size_t n) { (void)ctx; return malloc(n); }
static void  heap_free(void *ctx, void *p)   { (void)ctx; free(p); }
static const zs_mem_t HEAP = { heap_alloc, heap_free, 0 };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;     /* aşağıdakilerin hepsi */
static zs_mixer_t *g_mix;
static avi_t      *g_avi;
static int         g_pcm = -1, g_voice;
static uint32_t    g_chunk, g_off, g_head, g_volume = 80;    /* okunan parça ve içindeki yer; verilen başlık baytı */
static uint8_t     g_wav[44];
static uint32_t    g_base, g_mixed, g_fed_ms;                /* başlangıç zamanı (ms), karıştırılan kare, kuyruğun son dolduğu an */
static const char *g_note = "";

static void put(uint8_t *p, uint32_t v, int n) { while (n--) { *p++ = (uint8_t)v; v >>= 8; } }

static int32_t feed_read(void *ctx, void *out, uint32_t n) {
    (void)ctx;
    if (g_head < sizeof(g_wav)) {
        if (n > sizeof(g_wav) - g_head) n = sizeof(g_wav) - g_head;
        memcpy(out, g_wav + g_head, (int)n);
        g_head += n;
        return (int32_t)n;
    }
    while (g_chunk < g_avi->audio.n && g_off >= g_avi->audio.c[g_chunk].len) { g_chunk++; g_off = 0; }
    if (g_chunk >= g_avi->audio.n) return 0;
    const avi_chunk_t *c = &g_avi->audio.c[g_chunk];
    if (n > c->len - g_off) n = c->len - g_off;
    int r = onden_read(g_avi->fd, out, n, c->at + g_off);
    if (r > 0) g_off += (uint32_t)r;
    return r;
}

static void stop(void) {
    static int16_t out[256 * 2];
    if (g_voice) { zs_voice_stop(g_mix, g_voice); zs_mix(g_mix, out, 256); }       /* çözücü kapanmadan dosya kapanmasın */
    g_voice = 0;
    if (g_pcm >= 0) close(g_pcm);
    g_pcm = -1;
}

/* Yer oldukça yazar; beklemez */
static void feed_device(void) {
    static int16_t out[STEP * 2];
    struct pollfd p = { .events = POLLOUT };
    if (g_voice && !zs_voice_active(g_mix, g_voice)) stop();
    if (!g_voice) return;
    if (g_pcm < 0 && (g_pcm = pcm_open()) < 0) {
        g_note = errno == ENOENT ? tr("No sound device") : errno == EBUSY ? tr("Too many programs are playing sound") : strerror(errno);
        stop();
        return;
    }
    p.fd = g_pcm;
    while (zs_voice_active(g_mix, g_voice) && poll(&p, 1, 0) > 0) {
        zs_mix(g_mix, out, STEP);
        if (write(g_pcm, out, sizeof(out)) != (int)sizeof(out)) { g_note = strerror(errno); stop(); return; }
        g_mixed += STEP;
        g_fed_ms = (uint32_t)uptime_ms();
    }
}

static void *feeder(void *arg) {
    for (;;) {
        pthread_mutex_lock(&g_lock);
        feed_device();
        pthread_mutex_unlock(&g_lock);
        sleep(15);
    }
    return arg;
}

int ses_init(int device) {
    pthread_t t;
    g_mix = zs_mixer_new(&HEAP);
    return g_mix && (!device || pthread_create(&t, 0, feeder, 0) == 0) ? 0 : -1;
}

void ses_stop(void) {
    pthread_mutex_lock(&g_lock);
    stop();
    pthread_mutex_unlock(&g_lock);
}

static void begin(avi_t *a, uint32_t ms) {
    static const char HEAD[] = "RIFF....WAVEfmt ";
    zs_io_t io = { feed_read, 0 };
    zs_dec_t *d = 0;
    stop();
    g_avi = a;
    g_base = ms;
    g_mixed = 0;
    g_note = "";
    if (!a->tag) { if (a->hz) g_note = tr("The sound format of this video is not supported."); return; }

    uint32_t skip = avi_muldiv(ms, a->bytes_sec, 1000);
    if (a->tag == 1) skip -= skip % a->align;
    if (skip >= a->audio_bytes) return;                      /* ses videodan kısa */
    for (g_chunk = 0, g_off = skip; g_chunk < a->audio.n && g_off >= a->audio.c[g_chunk].len; g_chunk++) g_off -= a->audio.c[g_chunk].len;
    g_head = sizeof(g_wav);
    if (a->tag == 1) {
        uint32_t left = a->audio_bytes - skip;
        memcpy(g_wav, HEAD, 16);
        put(g_wav + 4, left + 36, 4);
        put(g_wav + 16, 16, 4); put(g_wav + 20, 1, 2); put(g_wav + 22, a->channels, 2); put(g_wav + 24, a->hz, 4);
        put(g_wav + 28, a->bytes_sec, 4); put(g_wav + 32, a->align, 2); put(g_wav + 34, a->bits, 2);
        memcpy(g_wav + 36, "data", 4);
        put(g_wav + 40, left, 4);
        g_head = 0;
    }
    int r = zs_open(&d, &io, &HEAP);
    if (r == 0) r = zs_play(g_mix, d, g_volume);
    if (r > 0) g_voice = r;
    else g_note = tr("The sound of this video cannot be played.");         /* çözücüyü zs_play kapatmıştır */
}

void ses_start(avi_t *a, uint32_t ms) {
    pthread_mutex_lock(&g_lock);
    begin(a, ms);
    pthread_mutex_unlock(&g_lock);
}

void ses_volume(uint32_t volume) {
    pthread_mutex_lock(&g_lock);
    g_volume = volume > 100 ? 100 : volume;
    if (g_voice) zs_voice_volume(g_mix, g_voice, g_volume);
    pthread_mutex_unlock(&g_lock);
}

int ses_clock(uint32_t *ms) {
    pthread_mutex_lock(&g_lock);
    int on = g_voice && g_mixed;
    if (on) {
        uint32_t done = g_mixed / (ZS_RATE / 1000), since = (uint32_t)uptime_ms() - g_fed_ms;
        if (since > QUEUE_MS) since = QUEUE_MS;              /* kuyruk boşaldıysa ses de durmuştur */
        *ms = g_base + (done + since > QUEUE_MS ? done + since - QUEUE_MS : 0);
    }
    pthread_mutex_unlock(&g_lock);
    return on;
}

const char *ses_note(void) { return g_note; }

int32_t ses_test_mix(int16_t *out, uint32_t frames) {
    zs_mix(g_mix, out, frames);
    return (int32_t)zs_mixer_active(g_mix);
}
