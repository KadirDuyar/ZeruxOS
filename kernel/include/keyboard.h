/* =============================================================================
 * ZeruX OS — PS/2 Keyboard Driver Header
 * File: kernel/include/keyboard.h
 * =============================================================================
 *
 * PS/2 klavye kontrolcüsünden IRQ1 vasıtasıyla gelen scancode'ları yakalar,
 * seçili düzene (Türkçe Q / ABD) göre karaktere çevirir.
 * =============================================================================
 */

#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdint.h>
#include <stdbool.h>

/* PS/2 Keyboard Port Sabitleri */
#define KEYBOARD_DATA_PORT   0x60  /* Scancode Veri Portu */
#define KEYBOARD_STATUS_PORT 0x64  /* Kontrolcü Durum Portu */

/* Public API Bildirimleri */
void keyboard_init(void);
char keyboard_getchar(void);
bool keyboard_has_char(void);

/* Pencere sistemi için tuş olayı (karakter + özel tuş kodu + değiştiriciler) */
typedef struct {
    uint32_t code;     /* ZX_KEY_* veya ASCII; ASCII dışı harfte 0 */
    uint32_t ch;       /* Unicode karakter (yoksa 0) */
    uint8_t  pressed;  /* 1 = basıldı, 0 = bırakıldı */
    uint8_t  mods;     /* ZX_MOD_* */
} kbd_event_t;

bool keyboard_get_event(kbd_event_t *out);
uint8_t keyboard_get_mods(void);

/* Düzen: "trq" ya da "us"; bilinmeyen adda false */
bool        keyboard_set_layout(const char *name);
const char *keyboard_layout(void);

/* Kesmeden gelen (ya da testin verdiği) bir scancode baytını işler */
void keyboard_feed(uint8_t scancode);

/* Num Lock ve Caps Lock ışıklarını sürücünün durumuna getirir */
void keyboard_sync_leds(void);

/* USB klavye için: bit0 Num Lock, bit1 Caps Lock (HID ışık raporu) */
uint8_t keyboard_leds(void);

/* Panic ekranı için: kesmesiz, bekleyerek */
void keyboard_set_leds(uint8_t leds);    /* bit0 Scroll, bit1 Num, bit2 Caps; yalnızca panik */

extern volatile bool shell_interrupt_requested;

#endif /* KEYBOARD_H */
