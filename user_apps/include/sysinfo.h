/* =============================================================================
 * ZeruX OS — Ağ ve ses durumu, genel ses düzeyi (libsysinfo.a)
 * File: user_apps/include/sysinfo.h
 * =============================================================================
 * Üst çubuk, paneller ve Ayarlar aynı bilgiyi buradan okur (/live/netstats, /live/sound).
 */
#ifndef _SYSINFO_H
#define _SYSINFO_H

#include "net.h"

typedef struct {
    char ip[NET_IP_TEXT], mask[NET_IP_TEXT], gateway[NET_IP_TEXT], dns[NET_IP_TEXT];
    char mac[20], nic[16];
    int  link, up, dhcp;
    unsigned rx_packets, tx_packets, rx_dropped;
} net_info_t;

int         net_info(net_info_t *v);                         /* 0 | -1 */
int         net_info_parse(const char *json, net_info_t *v);
const char *net_state_text(const net_info_t *v);

/* cfg/net.cfg: adres ayarı. Boş metin = belirtilmemiş */
typedef struct { int dhcp; char ip[NET_IP_TEXT], mask[NET_IP_TEXT], gateway[NET_IP_TEXT], dns[NET_IP_TEXT]; } net_cfg_t;
int         net_cfg_load(net_cfg_t *c);                      /* 0; dosya yoksa DHCP */
const char *net_cfg_check(const net_cfg_t *c);               /* NULL: geçerli, yoksa neden değil (kernel'in kurallarıyla aynı) */
int         net_cfg_save(const net_cfg_t *c);                /* yazar ve uygulatır; ZX_CAP_NETWORK. 0 | -1 */

/* cfg/uzak.cfg: "TELNET=0|1", "FTP=0|1". init saniyede bir okur ve uygular */
enum { REMOTE_TELNET, REMOTE_FTP, REMOTE_COUNT };
int         remote_cfg(int which);                           /* dosyadaki değer; satır yoksa -1 */
int         remote_running(int which);                       /* servis şu an çalışıyor mu */
int         remote_on(int which);                            /* açık olması isteniyor mu; dosyada yoksa çalışıyor mu */
/* ready: girebilecek hesap var mı (hesap_remote_ready). NULL: oldu, yoksa neden olmadığı */
const char *remote_set(int which, int on, int ready);

#define SOUND_OUTPUTS 6
typedef struct {
    char state[8];                       /* "ready" | "none" | "off" | "error" */
    char name[32], app[128];             /* kart; ses çalan programlar "a.elf, b.elf" ya da "" */
    int  ready, volume, mute, outputs;
    struct { char kind[12]; int plugged; } out[SOUND_OUTPUTS];   /* plugged: 1 takılı, 0 boş, -1 bilinmiyor */
} sound_info_t;

int         sound_info(sound_info_t *v);                     /* 0 | -1 */
int         sound_info_parse(const char *json, sound_info_t *v);
const char *sound_state_text(const sound_info_t *v);         /* kart adı ya da neden ses olmadığı */
const char *sound_output_text(const char *kind);
int         sound_waves(const sound_info_t *v);              /* zui_draw_speaker için: -1 sessiz ya da aygıt yok */

/* Bütün programların sesini etkiler; ZX_CAP_SOUND ister. 0 | -1 */
int         sound_volume(int volume);                        /* 0-100, sınırlara çekilir */
int         sound_mute(int on);

/* cfg/sound.cfg: init açılışta yükler, masaüstü değişince kaydeder */
int         sound_save(const sound_info_t *v);
int         sound_load(void);

/* ── Aygıtlar ───────────────────────────────────────────────────────────── */
int         sys_read_text(const char *path, char *text, int cap);    /* uzunluk | -1; sonuna '\0' konur */
char       *sys_field(char **p);                             /* satırın sekmeyle ayrılmış sıradaki alanı; bitince "" */
const char *usb_kind_text(const char *kind);                 /* /live/usb'deki tür -> ekranda görünen ad */
#define USB_DRIVES 4
int         usb_drives(int out[USB_DRIVES]);                 /* takılı ve açılmış USB belleklerin numaraları: /disk/usbN. Sayı */

#define EJECT_BUSY 2                                         /* eject.elf'in çıkış kodu: açık dosya var */

/* ── Makinenin adı (cfg/hostname.cfg) ve kabuk istemi ───────────────────── */
#define HOST_MAX 32
void        host_name(char out[HOST_MAX]);                   /* dosya yoksa ya da bozuksa "zerux" */
const char *host_set(const char *ad);                        /* NULL: oldu, yoksa neden olmadığı */

/* Linux'taki gibi "ali@zerux:~$ "; system için sondaki işaret '#' (terminal, telnetd) */
void        shell_prompt(char *out, int cap);

#endif /* _SYSINFO_H */
