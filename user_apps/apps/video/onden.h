/* =============================================================================
 * ZeruX OS — Video: önden okuma
 * File: user_apps/apps/video/onden.h
 * =============================================================================
 */
#ifndef VIDEO_ONDEN_H
#define VIDEO_ONDEN_H

#include <stdint.h>

void     onden_start(int fd, uint32_t size);     /* bir anda bir dosya; önceki bırakılır */
void     onden_stop(void);                       /* dosya kapatılmadan önce çağrılmalı */
int      onden_read(int fd, void *buf, uint32_t n, uint32_t at);     /* pread gibi; istenenden az dönebilir */
uint32_t onden_ready(void);                      /* bellekte hazır bayt (denetim için) */

#endif /* VIDEO_ONDEN_H */
