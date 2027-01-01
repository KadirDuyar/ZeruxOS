/* =============================================================================
 * ZeruX OS — PCM çıkışı: ses sürücüsünü dosya tanımlayıcı olarak sunar
 * File: kernel/include/pcm.h
 * =============================================================================
 */
#ifndef PCM_H
#define PCM_H

#include <stdint.h>

#define PCM_STREAMS 8                    /* aynı anda çalabilen program */

/* 48000 Hz, 16 bit, stereo. Kernel fd'si | -ENOENT (ses aygıtı yok) | -EBUSY (boş yer yok) | -ENFILE */
int32_t pcm_open(void);

/* Linux programlarının /dev/dsp'si (OSS): aynı çıkış, ama programın seçtiği boyda tamponu ve konumu vardır.
 * flags: ZX_O_NONBLOCK. ioctl: v ilk 4 baytıyla girer, sonuç v'dedir -> geri yazılacak bayt | -EINVAL, başka dosyaysa -ENOTTY (25) */
int32_t pcm_oss_open(uint32_t flags);
int     pcm_oss_ioctl(int32_t kfd, uint32_t op, uint32_t v[4]);

/* Genel ses düzeyi: hangi program çalarsa çalsın geçerlidir. "volume 0-100" | "mute 0|1" -> 0 | -EINVAL */
int         pcm_control(const char *cmd);
int         pcm_volume(void);
int         pcm_muted(void);
const char *pcm_app(uint32_t i);         /* i. yeri açık tutan program, boşsa ""; i >= PCM_STREAMS: NULL */

#endif /* PCM_H */
