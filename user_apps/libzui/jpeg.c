/* =============================================================================
 * ZeruX OS — libzui JPEG yükleyici
 * File: user_apps/libzui/jpeg.c
 * =============================================================================
 * Çözücü zjpeg.c'dir. Burada yalnızca boş belleğe göre açma boyutu seçilir: 12 MP bir
 * fotoğraf tam boyda 70 MB ister, küçültülerek açılınca birkaç MB yeter.
 */
#include "zui.h"
#include "zjpeg.h"
#include "stdlib.h"

#define SPARE (8u * 1024u * 1024u)               /* açarken diğer programlara kalması gereken bellek */

static void *jpeg_alloc(uint32_t n) { return malloc(n); }
static void  jpeg_release(void *p)  { free(p); }

/* Resim en çok box x box açılırsa gereken bellek (üstten tahmin) */
static uint32_t need(const zjpeg_image_t *i, uint32_t box) {
    uint32_t w = i->orig_width, h = i->orig_height, big = w > h ? w : h, k = 1;
    while (k < 8 && (big + k - 1) / k > box) k *= 2;
    uint32_t out = (w / k + 1) * (h / k + 1);
    uint32_t coef = i->progressive ? w * h / 1024 * 6 : 0;                   /* KB; küçültmek azaltmaz */
    return out / 1024 * 7 + coef;
}

zui_surface_t *zui_jpeg_load_mem(const uint8_t *data, uint32_t len) {
    zjpeg_image_t img;
    if (zjpeg_info(data, len, &img) != ZJPEG_OK || img.orig_width > ZJPEG_MAX_DIM || img.orig_height > ZJPEG_MAX_DIM) return 0;

    zjpeg_opts_t opts = { jpeg_alloc, jpeg_release, 4096, 4096 };            /* libzui'nin en büyük kenarı */
    for (;; opts.max_w = opts.max_h /= 2) {
        uint32_t kb = need(&img, opts.max_w);
        void *room = kb < 512u * 1024u ? malloc(kb * 1024u + SPARE) : 0;
        free(room);
        if (room) break;
        if (opts.max_w <= 512) return 0;
    }
    if (zjpeg_decode(data, len, &opts, &img) != ZJPEG_OK) return 0;

    zui_surface_t *s = (zui_surface_t *)malloc(sizeof(*s));
    if (!s) { free(img.pixels); return 0; }
    s->pixels = img.pixels;
    s->w = s->pitch = (int32_t)img.width;
    s->h = (int32_t)img.height;
    s->owns_pixels = 1;
    s->file_w = s->file_h = 0;
    if (img.width * img.height < img.orig_width * img.orig_height) {
        int turned = (img.width > img.height) != (img.orig_width > img.orig_height);     /* EXIF yönü uygulanmış */
        s->file_w = (int32_t)(turned ? img.orig_height : img.orig_width);
        s->file_h = (int32_t)(turned ? img.orig_width : img.orig_height);
    }
    zui_reset_clip(s);
    return s;
}
