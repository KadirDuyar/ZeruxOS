/* =============================================================================
 * ZeruX OS — libsound: ses dosyası çözme, hız çevirme, karıştırma, ses efektleri
 * File: user_apps/include/zsound.h
 * =============================================================================
 * Kernel'e, libc'ye ve ses sürücüsüne bağlı değildir: belleği ve dosya baytlarını
 * çağıranın verdiği işlevlerden alır, 48000 Hz S16 stereo örnek üretir. Dosyayı açıp
 * ses aygıtına yazan üst katman zsplay.h'dedir. Kayan nokta kullanmaz.
 *
 *   zs_mem_t mem = { ayir, birak, 0 };
 *   zs_mixer_t *m = zs_mixer_new(&mem);
 *   zs_sfx_play(m, ZS_SFX_BOOT, 100);
 *   while (zs_mixer_active(m)) { zs_mix(m, buf, 1024); surucuye_yaz(buf, 1024); }
 *
 * "Kare" = bir andaki sol + sağ örnek (4 bayt). Bir karıştırıcı aynı anda tek iş
 * parçacığından kullanılmalıdır.
 */
#ifndef ZSOUND_H
#define ZSOUND_H

#include <stddef.h>
#include <stdint.h>

#define ZS_RATE        48000
#define ZS_RATE_MIN    8000
#define ZS_RATE_MAX    192000
#define ZS_VOICES      16

/* Hata kodları (hepsi negatif) */
#define ZS_ERR_ARG     (-1)      /* geçersiz parametre */
#define ZS_ERR_MEM     (-2)      /* bellek ayrılamadı */
#define ZS_ERR_IO      (-3)      /* okuma işlevi hata verdi */
#define ZS_ERR_FORMAT  (-4)      /* tanınmayan ya da bozuk dosya */
#define ZS_ERR_UNSUP   (-5)      /* geçerli ama desteklenmeyen biçim (ör. 5.1 WAV) */
#define ZS_ERR_BUSY    (-6)      /* boş ses kanalı yok */

typedef struct {
    void *(*alloc)(void *ctx, size_t bytes);      /* 8 bayta hizalı; olmazsa NULL */
    void  (*free)(void *ctx, void *p);
    void   *ctx;
} zs_mem_t;

/* Dosyayı baştan sona okur; geri sarma istenmez (pipe ve soket de olur) */
typedef struct {
    int32_t (*read)(void *ctx, void *buf, uint32_t bytes);   /* okunan bayt, 0 = son, <0 = hata */
    void     *ctx;
} zs_io_t;

/* ── Çözücü: WAV (PCM 8/16/24/32 bit, 1-2 kanal) ve MP3 (MPEG 1/2/2.5 Layer III) ── */
typedef struct zs_dec zs_dec_t;
enum { ZS_WAV = 1, ZS_MP3 = 2 };

int      zs_open(zs_dec_t **out, const zs_io_t *io, const zs_mem_t *mem);    /* biçimi içerikten tanır */
/* Dosyanın kendi hızında en çok `frames` stereo kare. 0 = bitti, <0 = hata */
int32_t  zs_read(zs_dec_t *d, int16_t *out, uint32_t frames);
uint32_t zs_rate(const zs_dec_t *d);
uint32_t zs_channels(const zs_dec_t *d);          /* kaynaktaki kanal sayısı */
int      zs_type(const zs_dec_t *d);
/* Yalnızca WAV: kalan kare, ve ileri atlama: çağıran girdisini dönen bayt kadar ilerletir */
uint32_t zs_wav_left(const zs_dec_t *d);
uint32_t zs_wav_skip(zs_dec_t *d, uint32_t frames);
void     zs_close(zs_dec_t *d);                   /* NULL olabilir */

/* ── Hız çevirici (tek başına da kullanılabilir) ────────────────────────── */
#define ZS_CHUNK    256u
#define ZS_HALF_MAX 97u
typedef struct {
    uint32_t in_rate, out_rate, frac, step, scale, half, count;
    int16_t  buf[(2 * ZS_HALF_MAX + ZS_CHUNK) * 2];
} zs_resampler_t;

int      zs_rs_init(zs_resampler_t *r, uint32_t in_rate, uint32_t out_rate);    /* in/out en çok 6 */
uint32_t zs_rs_max_out(const zs_resampler_t *r, uint32_t n);
/* n <= ZS_CHUNK; üretilen kare sayısı */
uint32_t zs_rs_process(zs_resampler_t *r, const int16_t *in, uint32_t n, int16_t *out);

/* ── Karıştırıcı ────────────────────────────────────────────────────────── */
typedef struct zs_mixer zs_mixer_t;

zs_mixer_t *zs_mixer_new(const zs_mem_t *mem);
void     zs_mixer_free(zs_mixer_t *m);            /* çalan çözücüleri de kapatır */
/* Dönüş: ses numarası (> 0) | hata. volume 0..100.
 * Çözücü karıştırıcıya devredilir; bitince ya da hata olursa kendisi kapatır. */
int      zs_play(zs_mixer_t *m, zs_dec_t *d, uint32_t volume);
/* pcm: stereo S16; ses bitene kadar bellekte kalmalı. loop: sonuna gelince başa döner */
int      zs_play_pcm(zs_mixer_t *m, const int16_t *pcm, uint32_t frames, uint32_t rate, uint32_t volume, int loop);
int      zs_voice_volume(zs_mixer_t *m, int voice, uint32_t volume);
int      zs_voice_pause(zs_mixer_t *m, int voice, int on);
void     zs_voice_stop(zs_mixer_t *m, int voice);           /* 5 ms'de söndürür */
int      zs_voice_active(const zs_mixer_t *m, int voice);
void     zs_master_volume(zs_mixer_t *m, uint32_t volume);  /* 0..100; 50 = -12 dB */
uint32_t zs_mixer_active(const zs_mixer_t *m);              /* çalan ses sayısı */
/* Her zaman tam `frames` kare yazar; çalan ses yoksa sessizlik */
void     zs_mix(zs_mixer_t *m, int16_t *out, uint32_t frames);

/* ── Ses efektleri (dosyasız, hesapla üretilir) ─────────────────────────── */
enum {
    ZS_SFX_BOOT,          /* açılış */
    ZS_SFX_LOGIN,         /* oturum açıldı / masaüstü hazır */
    ZS_SFX_SHUTDOWN,      /* kapanış */
    ZS_SFX_NOTIFY,        /* bildirim */
    ZS_SFX_ERROR,         /* hata */
    ZS_SFX_CLICK,         /* tık */
    ZS_SFX_OPEN,          /* pencere açıldı */
    ZS_SFX_CLOSE,         /* pencere kapandı */
    ZS_SFX_ATTACH,        /* aygıt takıldı */
    ZS_SFX_DETACH,        /* aygıt çıkarıldı */
    ZS_SFX_COUNT
};
const char *zs_sfx_name(int id);
uint32_t zs_sfx_frames(int id);                             /* 48 kHz kare; geçersizse 0 */
int      zs_sfx_render(int id, int16_t *out, uint32_t frames);   /* frames >= zs_sfx_frames(id) */
/* İlk çalışta üretir, sonra karıştırıcının içinde saklar */
int      zs_sfx_play(zs_mixer_t *m, int id, uint32_t volume);

#endif /* ZSOUND_H */
