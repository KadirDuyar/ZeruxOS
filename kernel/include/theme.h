/* =============================================================================
 * ZeruX OS — Tema renkleri (tek kaynak)
 * File: kernel/include/theme.h
 * =============================================================================
 * Palet assets/zerux_logo.png'den alınmıştır. Masaüstü, pencere çerçeveleri ve
 * yerleşik uygulamalar renklerini buradan alır; temayı değiştirmek için
 * yalnızca bu dosya düzenlenir. Biçim: 0x00RRGGBB.
 */
#ifndef THEME_H
#define THEME_H

/* Zeminler (koyudan açığa) */
#define THEME_BLACK      0x000000u   /* açılış ekranı                     */
#define THEME_BG_DEEP    0x06101Cu   /* görev çubuğu, terminal            */
#define THEME_BG         0x0B1A2Bu   /* pencere içi                       */
#define THEME_PANEL      0x10233Bu   /* başlık satırı, panel, giriş kutusu */
#define THEME_RAISED     0x1C3F5Eu   /* düğme, seçili satır               */
#define THEME_BORDER     0x2A5C80u   /* çizgi ve kenarlıklar              */

/* Vurgular */
#define THEME_ACCENT     0x35B4E6u   /* ana vurgu                         */
#define THEME_ACCENT_HI  0x6FF3FAu   /* parlak camgöbeği                  */
#define THEME_TITLE_TOP  0x2383CFu   /* etkin pencere başlığı, üst        */
#define THEME_TITLE_BOT  0x1B44CFu   /* etkin pencere başlığı, alt        */

/* Yazı */
#define THEME_TEXT       0xE4EEF7u
#define THEME_TEXT_DIM   0x8FA9C0u
#define THEME_WHITE      0xFFFFFFu

/* Durum */
#define THEME_OK         0x3DDC97u
#define THEME_WARN       0xFFC857u
#define THEME_ERROR      0xFF6B81u
#define THEME_CLOSE      0xC8364Bu   /* pencere kapatma düğmesi           */

#endif /* THEME_H */
