/* =============================================================================
 * ZeruX OS — Intel HD Audio sürücüsü: yalnızca PCM çalma
 * File: kernel/include/hda.h
 * =============================================================================
 * Biçim sabittir: 48000 Hz, 16 bit işaretli, stereo. "Kare" = 4 bayt (sol, sağ).
 * Sürücü dosya açmaz, çözmez; bunlar kullanıcı alanındaki libsound'un işidir. Farklı programların
 * sesini DMA halkasında toplar: her programın halkadaki yazma yeri ayrıdır (hda_stream_t).
 *
 * Hiçbir işlev beklemez. Programı uyutan katman pcm.c'dir.
 */
#ifndef HDA_H
#define HDA_H

#include <stdint.h>

#define HDA_RATE        48000u
#define HDA_RING_FRAMES 8192u            /* DMA halkası: 170 ms */
#define HDA_QUEUE_MAX   (HDA_RING_FRAMES - 1024u)   /* aynı anda bekleyebilen kare: ~149 ms */

/* Denetleyiciyi ve codec'i açar. 0 = hazır, -1 = kullanılabilir aygıt yok (neden kernel günlüğünde).
 * Kesme altyapısı kurulduktan sonra, ilk kullanıcı işleminden önce bir kez çağrılır:
 * yazmaçların haritası, sonra oluşturulan bütün adres alanlarına kopyalanır. */
int      hda_init(void);
int      hda_present(void);

/* Ayarlar ve 'sound' komutu için: aygıt neden yok, adı, çıkışları */
enum { HDA_READY, HDA_NO_CARD, HDA_OFF, HDA_FAILED };              /* OFF: boot.cfg sound=0 */
int         hda_state(void);
const char *hda_name(void);
/* i. çıkışın türü ("line-out", "speaker"...), yoksa NULL. plugged: 1 takılı, 0 boş, -1 bilinmiyor */
const char *hda_output(uint32_t i, int *plugged);
/* Genel ses çarpanı, 32768 = olduğu gibi. Kuyruktakileri değiştirmez: ~150 ms sonra duyulur */
void        hda_set_gain(uint32_t q15);

/* Bir programın halkadaki yeri. Sıfırlanmış yapı yeni başlayan sestir */
typedef struct { uint32_t w, epoch; } hda_stream_t;

/* Sıraya en çok n kare koyar (varsa oradaki sesin üstüne ekler), konan kare sayısını döndürür (0 = yer yok).
 * İki periyot (43 ms) birikince ya da hda_pcm_start() ile çalma başlar. Veri zamanında
 * gelmezse sessizlik çalınır, eski ses yinelenmez. */
uint32_t hda_pcm_write(hda_stream_t *s, const int16_t *frames, uint32_t n);
void     hda_pcm_start(void);            /* kısa seste birikmeyi bekleme */
void     hda_pcm_stop(void);             /* sıradakini at, hemen sus */

uint32_t hda_pcm_space(const hda_stream_t *s);   /* beklemeden yazılabilecek kare */
uint32_t hda_pcm_queued(void);           /* hiçbir programın duyulmamış karesi kalmadıysa 0 */
uint32_t hda_pcm_played(void);           /* açılıştan beri duyulan kare (ses/görüntü eşitleme) */
uint32_t hda_pcm_underruns(void);

/* Yer açıldıkça (~21 ms'de bir) kesme içinden çağrılır; uyutmamalı. Ör. wake_up_all() */
void     hda_set_notify(void (*fn)(void));

/* Kesme gelmeyen makinede ilerlemeyi sağlar: çalma sürerken 10-50 ms'de bir çağrılabilir.
 * Kesme çalışıyorken de zararsızdır. hda_irq_count() 0'da kalıyorsa gereklidir. */
void     hda_pcm_poll(void);
uint32_t hda_irq_count(void);

/* 'sound' komutu: çıkış yolları; all: codec'in bütün parçaları */
void     hda_dump(char *out, uint32_t max, int all);

#endif /* HDA_H */
