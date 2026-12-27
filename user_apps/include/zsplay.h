/* =============================================================================
 * ZeruX OS — libsound: oynatıcı (dosya + karıştırıcı + ses aygıtı)
 * File: user_apps/include/zsplay.h
 * =============================================================================
 * zsound.h'nin ZeruX'a bağlı üst katmanı. Hiçbir işlev beklemez: program, çalma sürerken
 * zs_player_pump()'ı en geç 100 ms'de bir çağırır. Aygıt yalnızca ses çıkarken açık tutulur;
 * duraklatınca ya da parça bitince başka programlara kalır.
 */
#ifndef ZSPLAY_H
#define ZSPLAY_H

#include "zsound.h"

typedef struct {
    zs_mixer_t *mix;
    int      pcm, fd, voice;             /* -1 / -1 / 0: kapalı */
    int      paused;
    uint32_t volume;                     /* 0..100 */
    /* Açık dosya */
    uint32_t size, at, start;            /* bayt: boy, çözücüye verilen, sesin başladığı yer */
    uint32_t got, used;                  /* buf'taki ve ondan verilen bayt */
    uint32_t mixed, base_ms, total_ms;   /* başlangıçtan beri üretilen kare; başlangıcın yeri; süre (0: bilinmiyor) */
    int      seeked, type;
    uint32_t rate, channels;
    uint8_t  buf[16384];
} zs_player_t;

int      zs_player_init(zs_player_t *p);                    /* 0 | ZS_ERR_MEM */
int      zs_player_open(zs_player_t *p, const char *path);  /* baştan çalar. 0 | ZS_ERR_* (ZS_ERR_IO: neden errno'da) */
int      zs_player_seek(zs_player_t *p, uint32_t permille); /* parçanın binde kaçından */
void     zs_player_pause(zs_player_t *p, int on);
void     zs_player_volume(zs_player_t *p, uint32_t volume);
/* Aygıtı doldurur. 1 = çalıyor, 0 = duruyor ya da bitti, -1 = aygıt açılamadı ya da sustu (errno) */
int      zs_player_pump(zs_player_t *p);
int      zs_player_active(const zs_player_t *p);            /* parça bitmedi (duraklatılmış da olabilir) */
uint32_t zs_player_ms(const zs_player_t *p);                /* geçen süre */
void     zs_player_close(zs_player_t *p);                   /* dosyayı ve aygıtı bırakır; yeniden open edilebilir */
void     zs_player_free(zs_player_t *p);
const char *zs_error(int r);                                /* ZS_ERR_* için Türkçe metin */

#endif /* ZSPLAY_H */
