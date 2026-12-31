/* =============================================================================
 * ZeruX OS — Video: AVI dosyası
 * File: user_apps/apps/video/avi.h
 * =============================================================================
 *   main.c   pencere, liste, düğmeler, hangi karenin ne zaman gösterileceği
 *   avi.c    dosya biçimi: karelerin ve ses parçalarının yeri
 *   onden.c  dosyanın sıradaki 1 MB'ını ayrı bir thread bellekte hazır tutar
 *   ses.c    ses parçalarını çözüp aygıta yazar; videonun saati sestir
 *
 * Görüntü: MJPEG (her kare bir JPEG). Ses: PCM WAV ya da MP3. Dosya güvenilmez veridir:
 * dizindeki her kayıt dosyanın boyuyla sınanır, bozuk kayıt atlanır.
 */
#ifndef VIDEO_AVI_H
#define VIDEO_AVI_H

#include <stdint.h>

#define AVI_MAX_CHUNK (8u * 1024u * 1024u)       /* bir kare en çok bu kadar bayt olabilir */
#define AVI_MAX_INDEX 1000000u

enum { AVI_OK = 0, AVI_ERR_IO = -1, AVI_ERR_FORMAT = -2, AVI_ERR_CODEC = -3, AVI_ERR_MEM = -4, AVI_ERR_BIG = -5 };

typedef struct { uint32_t at, len; } avi_chunk_t;                /* verinin dosyadaki yeri */
typedef struct { avi_chunk_t *c; uint32_t n, cap; } avi_list_t;

typedef struct {
    int        fd;
    uint32_t   size;
    uint32_t   w, h, rate, scale;        /* saniyede rate / scale kare */
    char       codec[5];                 /* AVI_ERR_CODEC: dosyadaki görüntü biçimi */
    avi_list_t video, audio;
    /* Ses: tag 0 ise yok */
    uint32_t   tag, hz, channels, bits, align, bytes_sec, audio_bytes;
} avi_t;

int      avi_open(avi_t *a, const char *path);                   /* 0 | AVI_ERR_*; hata olsa da avi_close çağrılabilir */
void     avi_close(avi_t *a);
/* i. kareyi buf'a okur (en az AVI_ROOM(len) bayt): JPEG'in boyu | -1. Huffman tablosu eksik kareye ekler */
#define AVI_ROOM(n) ((n) + 512u)
int      avi_frame(avi_t *a, uint32_t i, uint8_t *buf, uint32_t cap);
uint32_t avi_ms(const avi_t *a, uint32_t frame);                 /* karenin zamanı */
uint32_t avi_at(const avi_t *a, uint32_t ms);                    /* o anda görünen kare */
uint32_t avi_muldiv(uint32_t a, uint32_t b, uint32_t c);         /* a * b / c; taşarsa en büyük değer */

#endif /* VIDEO_AVI_H */
