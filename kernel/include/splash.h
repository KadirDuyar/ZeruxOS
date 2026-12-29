/* =============================================================================
 * ZeruX OS — Açılış ve kapanış ekranı
 * File: kernel/include/splash.h
 * =============================================================================
 */
#ifndef SPLASH_H
#define SPLASH_H

#include "surface.h"

#define SPLASH_CELLS  24      /* çubuktaki kare sayısı            */
#define SPLASH_CELL   12      /* karenin kenarı (piksel)          */
#define SPLASH_GAP     4      /* kareler arası boşluk             */
#define SPLASH_BAR_W  (SPLASH_CELLS * (SPLASH_CELL + SPLASH_GAP) - SPLASH_GAP)
#define SPLASH_STEP_MS 60     /* bir karenin dolma süresi         */

/* Logoyu gösterir, altındaki çubuğu kare kare doldurur (24 x 60 ms) ve döner. */
void splash_run(void);

/* Çubuğu (x, y)'den başlayarak ilk 'filled' karesi dolu çizer. */
void splash_draw_bar(gfx_surface_t *s, int32_t x, int32_t y, uint32_t filled);

/* "Kapatılıyor" / "Yeniden başlatılıyor" ekranı; çizilince döner. Masaüstü o sırada çizmez.
 * ms içinde kapanılmazsa masaüstü geri gelir (0: splash_goodbye_end çağrılana dek kalır) */
void splash_goodbye(int restart, uint32_t ms);
void splash_goodbye_end(void);

/* Masaüstü thread'i her karede çağırır. 1: kapanış ya da "sistem diski yok" ekranı var, masaüstünü çizme.
 * Disk 2 saniye içinde dönmezse uyarı ve son günlük satırları çıkar: artık diske yazılamayan günlük
 * yalnızca buradan okunabilir. Disk dönünce ya da Esc ile masaüstü geri gelir */
int  splash_frame(void);

#endif /* SPLASH_H */
