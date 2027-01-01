/* =============================================================================
 * ZeruX OS — Olay kanalı ve poll() için ortak bekleme
 * File: kernel/include/events.h
 * =============================================================================
 * Kernel olup biteni kısa metin satırlarıyla duyurur:
 *
 *     <sıra> <ms> <konu> <olay> [ayrıntı]\n
 *     17 5230 disk mount /disk/usb0
 *     18 9120 proc crash music.elf 42
 *
 * İki okuma yolu vardır:
 *   /live/events       son EVENT_RING olay; beklemez (cat ile bakmak için)
 *   ZX_SYS_EVENT_OPEN  yalnızca yeni olaylar; read() bekler, poll() ile dinlenir
 */
#ifndef EVENTS_H
#define EVENTS_H

#include <stdint.h>
#include <stddef.h>

struct vfs_node;

#define EVENT_RING  64           /* geçmişte tutulan olay */
#define EVENT_LINE  128          /* '\n' dahil en uzun satır */
#define EVENT_SUBS  16           /* aynı anda dinleyen */

/* Olay duyurur. Kesme ve hata bağlamında da çağrılabilir: bellek ayırmaz, beklemez.
 * detail NULL olabilir; boşluk dışındaki denetim karakterleri '_' yapılır. */
void    kevent(const char *topic, const char *what, const char *detail);
void    kevent_num(const char *topic, const char *what, const char *detail, uint32_t num);

/* Bağlama noktası eklendi (up=1) ya da kalktı: yalnızca /disk altı duyurulur */
void    kevent_mount(const char *path, int up);

/* Yeni dinleyici -> kernel fd'si | -errno. history: geçmişteki olaylar da okunur */
int32_t event_open(int history);

/* Ağ bağlantısı, adres ve azalan bellek; klogd saniyede bir çağırır */
void    events_tick(void);

/* /live/events içeriği; dönüş: uzunluk */
uint32_t events_dump(char *out, uint32_t max);

/* ── poll() ─────────────────────────────────────────────────────────────────
 * Bir şey hazır olabilir: poll() bekleyenler yeniden baksın. wake_up() ve
 * wake_up_all() kendiliğinden çağırır; sürücünün ayrıca bildirmesi gerekmez. */
void    poll_notify(const void *queue);
uint32_t poll_seq(void);                 /* bugüne dek kaç bildirim geldi */
/* En çok ms uyur; bildirimle erken döner. Kesmeler kapalı çağrılmalıdır: denetim
 * ile uyku arasında gelen bildirim kaybolmaz. */
int     poll_wait(uint32_t ms);      /* -ZX_EINTR: Linux sinyali kesti */

/* ── Pencere olayları ───────────────────────────────────────────────────── */
void    win_event_ready(int32_t id);
void    win_event_wait(int32_t id, uint32_t ms);

/* Bildirimi kaçan bir kaynak olursa poll() en geç bu kadar sonra yeniden bakar */
#define POLL_RECHECK_MS 100u

#endif /* EVENTS_H */
