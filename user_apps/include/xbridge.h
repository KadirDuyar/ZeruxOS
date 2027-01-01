/* =============================================================================
 * ZeruX OS — Linux penceresi: köprünün iletileri
 * File: user_apps/include/xbridge.h
 * =============================================================================
 * linuxekran.elf (ZeruX programı) xbridge.elf'i (Linux programı) başlatır:
 *
 *     xbridge <ortak bellek fd'si> <en çok en> <en çok boy> <en> <boy> <program> [argümanlar]
 *
 * Köprü X sunucusunu ve programı açar. Ekranın değişen yerlerini X sunucusu doğrudan ortak belleğe yazar;
 * iki boruda yalnızca bu sabit boylu iletiler gider. Satır boyu XB_SIZE ile bildirilen endir.
 */
#ifndef _XBRIDGE_H
#define _XBRIDGE_H

#include <stdint.h>

struct xb_msg { uint32_t type; int32_t a, b, c; };

/* Köprüye (standart girdi). c = ZX_MOD_* */
#define XB_KEY      1       /* a = ZX_KEY_* ya da ASCII, b = Unicode karakter */
#define XB_KEY_UP   2       /* aynı; a = b = 0: basılı ne varsa bırak */
#define XB_MOVE     3       /* a, b = x, y */
#define XB_BUTTON   4       /* a = ZX_BTN_*, b = 1 basıldı, 0 bırakıldı */
#define XB_WHEEL    5       /* a = + yukarı, - aşağı */
#define XB_RESIZE   6       /* a, b = en, boy */
#define XB_CLOSE    7       /* öndeki pencereye kapanma isteği */
#define XB_SHOWN    8       /* son XB_FRAME gösterildi: sıradaki gelebilir */

/* Köprüden (standart çıktı) */
#define XB_SIZE     16      /* a, b = ekranın yeni boyu; bundan sonraki kareler bu boydadır */
#define XB_FRAME    17      /* a, b = y, boy; c = x | en << 16 */
#define XB_TITLE    18      /* a = bayt sayısı; ardından o kadar UTF-8 */
#define XB_FULL     19      /* a = 1: program tam ekran istiyor, 0: bıraktı */
#define XB_FAIL     20      /* a = XB_NO_*: açılamadı */

#define XB_NO_SERVER  1     /* /usr/bin/Xvfb yok ya da açılmadı */
#define XB_NO_FEATURE 2     /* X sunucusunda gereken eklenti yok */
#define XB_NO_PROGRAM 3

#define XB_TITLE_MAX 128

#endif
