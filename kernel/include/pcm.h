/* =============================================================================
 * ZeruX OS — PCM çıkışı: ses sürücüsünü dosya tanımlayıcı olarak sunar
 * File: kernel/include/pcm.h
 * =============================================================================
 */
#ifndef PCM_H
#define PCM_H

#include <stdint.h>

/* 48000 Hz, 16 bit, stereo. Kernel fd'si | -ENOENT (ses aygıtı yok) | -EBUSY (başka program çalıyor) | -ENFILE */
int32_t pcm_open(void);

#endif /* PCM_H */
