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

/* Genel ses düzeyi: hangi program çalarsa çalsın geçerlidir. "volume 0-100" | "mute 0|1" -> 0 | -EINVAL */
int         pcm_control(const char *cmd);
int         pcm_volume(void);
int         pcm_muted(void);
const char *pcm_app(void);               /* aygıtı açık tutan program, yoksa "" */

#endif /* PCM_H */
