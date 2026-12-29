/* Video'nun sesi (bkz. avi.h). Hiçbir işlev beklemez */
#ifndef VIDEO_SES_H
#define VIDEO_SES_H

#include "avi.h"

int      ses_init(int device);                   /* 0 | -1. device 0: aygıta yazan thread başlamaz (denetim) */
void     ses_start(avi_t *a, uint32_t ms);       /* ms'den başlar; dosyada ses yoksa sessiz */
void     ses_stop(void);
void     ses_volume(uint32_t volume);            /* 0..100 */
int      ses_clock(uint32_t *ms);                /* 1: *ms, şu an duyulan sesin zamanı; 0: çalan ses yok */
const char *ses_note(void);                      /* neden ses yok ("" : sorun yok) */
int32_t  ses_test_mix(int16_t *out, uint32_t frames);        /* denetim: aygıtsız. Çalan ses sayısı */

#endif /* VIDEO_SES_H */
