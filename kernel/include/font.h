/* =============================================================================
 * ZeruX OS — Kernel yazı tipi (8x16)
 * File: kernel/include/font.h
 * =============================================================================
 */
#ifndef FONT_H
#define FONT_H

#include <stdint.h>

extern const uint8_t font8x16[256][16];

/* UTF-8 metindeki sıradaki harfin font8x16 sırası; *text ilerler. Tabloda olmayan harf '?' */
uint8_t font_next(const char **text);

#endif /* FONT_H */
