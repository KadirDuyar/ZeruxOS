/* =============================================================================
 * ZeruX OS — libsound: oynatıcı (dosya + karıştırıcı + ses aygıtı)
 * File: user_apps/libsound/zs_play.c
 * =============================================================================
 */
#include "zsplay.h"
#include "zs_internal.h"
#include "poll.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "lang.h"

#define STEP 512u                        /* aygıt "yazılabilir" dediğinde en az 1024 kare yer vardır */

static void *heap_alloc(void *ctx, size_t n) { (void)ctx; return malloc(n); }
static void  heap_free(void *ctx, void *p)   { (void)ctx; free(p); }
static const zs_mem_t HEAP = { heap_alloc, heap_free, 0 };

const char *zs_error(int r) {
    switch (r) {
        case ZS_ERR_MEM:    return tr("Out of memory");
        case ZS_ERR_IO:     return strerror(errno);
        case ZS_ERR_FORMAT: return tr("Not a sound file, or it is damaged");
        case ZS_ERR_UNSUP:  return tr("Unsupported WAV format");
        default:            return tr("Cannot play");
    }
}

/* ── Dosya ──────────────────────────────────────────────────────────────── */

static int32_t file_read(void *ctx, void *out, uint32_t n) {
    zs_player_t *p = ctx;
    if (p->used == p->got) {
        int r = read(p->fd, p->buf, sizeof(p->buf));
        if (r <= 0) return r;
        p->got = (uint32_t)r;
        p->used = 0;
    }
    if (n > p->got - p->used) n = p->got - p->used;
    memcpy(out, p->buf + p->used, (int)n);
    p->used += n;
    p->at += n;
    return (int32_t)n;
}

static int file_goto(zs_player_t *p, uint32_t at) {
    p->got = p->used = 0;
    p->at = at;
    return lseek(p->fd, (int)at, SEEK_SET) < 0 ? ZS_ERR_IO : 0;
}

/* ── Aygıt ──────────────────────────────────────────────────────────────── */

static void release(zs_player_t *p) {
    if (p->pcm >= 0) close(p->pcm);      /* sıradaki son sesler yine de çalınır */
    p->pcm = -1;
}

static int feed(zs_player_t *p, uint32_t frames) {
    static int16_t out[STEP * 2];
    zs_mix(p->mix, out, frames);
    p->mixed += frames;
    int bytes = (int)frames * 4;
    return p->pcm < 0 || write(p->pcm, out, bytes) == bytes ? 0 : -1;
}

/* Çalan parçayı 5 ms'de söndürüp bitirir: çözücü aynı dosya tamponunu kullanır, yenisinden önce kapanmalı */
static void voice_end(zs_player_t *p) {
    if (!p->voice) return;
    zs_voice_stop(p->mix, p->voice);
    if (zs_voice_active(p->mix, p->voice)) feed(p, 256);
    p->voice = 0;
}

int zs_player_pump(zs_player_t *p) {
    struct pollfd pf = { .events = POLLOUT };
    if (p->paused || !zs_mixer_active(p->mix)) { release(p); return 0; }
    if (p->pcm < 0 && (p->pcm = pcm_open()) < 0) return -1;
    pf.fd = p->pcm;
    while (zs_mixer_active(p->mix) && poll(&pf, 1, 0) > 0)
        if (feed(p, STEP) < 0) { release(p); return -1; }

    /* MP3'ün süresi dosyada yazmaz: çözülen baytların oranından tahmin edilir */
    if (p->type == ZS_MP3 && !p->seeked && p->mixed > ZS_RATE / 2 && p->at > p->start)
        p->total_ms = zs_muldiv(p->mixed / (ZS_RATE / 1000), p->size - p->start, p->at - p->start);
    return 1;
}

/* ── Oynatma ────────────────────────────────────────────────────────────── */

int zs_player_init(zs_player_t *p) {
    memset(p, 0, sizeof(*p));
    p->pcm = p->fd = -1;
    p->volume = 80;
    p->mix = zs_mixer_new(&HEAP);
    return p->mix ? 0 : ZS_ERR_MEM;
}

static int start(zs_player_t *p, uint32_t permille) {
    zs_io_t io = { file_read, p };
    zs_dec_t *d = 0;
    voice_end(p);
    int r = file_goto(p, 0);
    if (r == 0) r = zs_open(&d, &io, &HEAP);
    if (r < 0) return r;
    p->type = zs_type(d);
    p->rate = zs_rate(d);
    p->channels = zs_channels(d);
    if (p->type == ZS_WAV) {
        uint32_t frames = zs_wav_left(d);
        p->total_ms = zs_muldiv(frames, 1000, p->rate);
        uint32_t skip = zs_wav_skip(d, frames / 1000 * permille);
        if (skip) r = file_goto(p, p->at + skip);
    } else if (permille) {               /* çözücü rastgele bir yerden de sıradaki çerçeveyi bulur */
        zs_close(d);
        d = 0;
        r = file_goto(p, p->start + (p->size - p->start) / 1000 * permille);
        if (r == 0) r = zs_open(&d, &io, &HEAP);
    } else {
        p->start = p->at;
    }
    if (r < 0) { zs_close(d); return r; }
    p->base_ms = p->total_ms / 1000 * permille;
    p->mixed = 0;
    r = zs_play(p->mix, d, p->volume);
    p->voice = r > 0 ? r : 0;
    return r > 0 ? 0 : r;
}

int zs_player_open(zs_player_t *p, const char *path) {
    voice_end(p);
    if (p->fd >= 0) close(p->fd);
    p->size = p->start = p->total_ms = 0;
    p->seeked = p->paused = 0;
    p->fd = open(path, O_RDONLY);
    if (p->fd < 0) return ZS_ERR_IO;
    int size = lseek(p->fd, 0, SEEK_END);
    if (size < 0) return ZS_ERR_IO;
    p->size = (uint32_t)size;
    return start(p, 0);
}

int zs_player_seek(zs_player_t *p, uint32_t permille) {
    if (p->fd < 0) return ZS_ERR_ARG;
    p->seeked = 1;
    return start(p, permille > 999 ? 999 : permille);
}

void zs_player_pause(zs_player_t *p, int on) { p->paused = on; }

void zs_player_volume(zs_player_t *p, uint32_t volume) {
    p->volume = volume > 100 ? 100 : volume;
    zs_voice_volume(p->mix, p->voice, p->volume);
}

int      zs_player_active(const zs_player_t *p) { return p->mix && zs_mixer_active(p->mix) != 0; }
uint32_t zs_player_ms(const zs_player_t *p)     { return p->base_ms + p->mixed / (ZS_RATE / 1000); }

void zs_player_close(zs_player_t *p) {
    voice_end(p);
    release(p);
    if (p->fd >= 0) close(p->fd);
    p->fd = -1;
}

void zs_player_free(zs_player_t *p) {
    zs_player_close(p);
    zs_mixer_free(p->mix);
    p->mix = 0;
}
