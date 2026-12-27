/* =============================================================================
 * ZeruX OS — Tab ile tamamlama (terminal, telnetd)
 * File: user_apps/include/complete.h
 * =============================================================================
 * İlk sözcük: yerleşik komutlar, $PATH'teki programlar ve kernel komutları. Ötekiler: dosya ve klasörler
 * ("cd"den sonra yalnızca klasörler). Harf büyüklüğüne bakmaz; adında boşluk olan sözcük tırnağa alınır.
 */
#ifndef _COMPLETE_H
#define _COMPLETE_H

#include <stdint.h>

/* İmlecin solundaki sözcüğü ortak olan yere kadar uzatır; tek aday varsa bitirir ("/" ya da boşluk ekler).
 * builtins: NULL ile biter. Dönüş: aday sayısı; satır değişmediyse ve birden çoksa adaylar gösterilmelidir */
int  complete_line(char *buf, int32_t cap, int32_t *len, int32_t *cur, const char *const *builtins);
void complete_print(int cols, void (*put)(const char *s));      /* son adaylar, sütunlar halinde */

#endif /* _COMPLETE_H */
