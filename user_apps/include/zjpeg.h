/* =============================================================================
 * ZeruX OS — zjpeg: JPEG çözücü
 * File: user_apps/include/zjpeg.h      Uygulama: user_apps/libzui/zjpeg.c
 * =============================================================================
 * Programlar bunu doğrudan değil zui_image_load() üzerinden kullanır. Belleği çağıranın
 * verdiği işlevlerle ayırır, dosya açmaz. Yalnızca tam sayı kullanır (FPU/SSE yok).
 *
 * Desteklenen : baseline, extended (Huffman, 8 bit) ve progressive JPEG;
 *               gri, YCbCr, RGB, CMYK, YCCK; her örnekleme (4:4:4 ... 4:1:1);
 *               restart işaretleri; EXIF yönü; açarken 1/2, 1/4, 1/8 küçültme.
 * Desteklenmeyen (hata kodu döner): 12 bit, aritmetik kodlama, kayıpsız JPEG.
 */
#ifndef _ZJPEG_H
#define _ZJPEG_H

#include <stdint.h>

typedef enum {
    ZJPEG_OK = 0,
    ZJPEG_ERR_NOT_JPEG,      /* imza yok */
    ZJPEG_ERR_CORRUPT,       /* başlık ya da tablo bozuk, hiç görüntü verisi yok */
    ZJPEG_ERR_UNSUPPORTED,   /* 12 bit, aritmetik, kayıpsız */
    ZJPEG_ERR_TOO_BIG,       /* sınırların üstünde */
    ZJPEG_ERR_NO_MEMORY
} zjpeg_status_t;

typedef struct {
    void *(*alloc)(uint32_t size);     /* başarısızsa NULL döner */
    void  (*release)(void *p);
    uint32_t max_w, max_h;             /* >0: görüntü bu kutuya sığana dek 1/2, 1/4, 1/8 küçültülür.
                                        * 1/8 de sığmazsa 1/8 boyutunda döner. 0: sınır yok. */
} zjpeg_opts_t;

typedef struct {
    uint32_t *pixels;                  /* 0xFFRRGGBB, satır aralığı = width; opts->release ile bırakılır */
    uint32_t  width, height;           /* EXIF yönü ve küçültme uygulanmış */
    uint32_t  orig_width, orig_height; /* dosyadaki boyut (EXIF yönü uygulanmamış) */
    uint8_t   scale;                   /* 1, 2, 4 ya da 8 */
    uint8_t   progressive;
    uint8_t   damaged;                 /* veri eksik ya da bozuk: açılabilen kısım gösterilir */
} zjpeg_image_t;

#define ZJPEG_MAX_DIM     16384u       /* dosyadaki en büyük kenar */
#define ZJPEG_MAX_PIXELS  (4096u * 4096u)   /* çıktıdaki en çok piksel */

/* İlk baytlar JPEG'e benziyor mu? */
int zjpeg_probe(const uint8_t *data, uint32_t len);

/* Boyutu okur, görüntüyü açmaz (yalnızca *_orig ve progressive doldurulur). */
zjpeg_status_t zjpeg_info(const uint8_t *data, uint32_t len, zjpeg_image_t *out);

/* Görüntüyü açar. Hata durumunda out->pixels NULL'dır ve bellek sızmaz. */
zjpeg_status_t zjpeg_decode(const uint8_t *data, uint32_t len, const zjpeg_opts_t *opts, zjpeg_image_t *out);

#endif /* _ZJPEG_H */
