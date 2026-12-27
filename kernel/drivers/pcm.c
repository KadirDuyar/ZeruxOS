/* =============================================================================
 * ZeruX OS — PCM çıkışı: ses sürücüsünü dosya tanımlayıcı olarak sunar
 * File: kernel/drivers/pcm.c
 * =============================================================================
 * write(), poll() ve close() var olan VFS yolundan geçer. Aynı anda tek program açabilir;
 * program ölürse fd'si kapanır, aygıt boşalır. Sesleri karıştırmak programın işidir (libsound).
 */
#include "pcm.h"
#include "hda.h"
#include "libc.h"
#include "poll.h"
#include "task.h"
#include "vfs.h"
#include "wait.h"
#include "zerux/abi.h"

#define POLL_ROOM 1024u                  /* POLLOUT: bu kadar kare beklemeden yazılabilir */
#define STUCK_MAX 100                    /* 20 ms'lik beklemeler: 2 sn ilerleme yoksa aygıt durmuştur */

static wait_queue_head_t g_wait;
static int g_open, g_volume = 100, g_mute;
static char g_app[32];                  /* aygıtı açan program */

static void on_space(void) { wake_up_all(&g_wait); }             /* sürücünün kesmesinden */

static int32_t pcm_write(vfs_node_t *n, uint32_t off, uint32_t size, const uint8_t *buf) {
    (void)n; (void)off;
    uint32_t frames = size / 4, done = 0;
    int stuck = 0;
    if (!frames) return -ZX_EINVAL;
    while ((done += hda_pcm_write((const int16_t *)buf + done * 2, frames - done)) < frames) {
        /* Süreli bekleme: kesme gelmeyen makinede hda_pcm_poll() ilerletir */
        uint32_t left = hda_pcm_space();
        if (!wait_event_timeout(&g_wait, 20)) hda_pcm_poll();
        stuck = hda_pcm_space() != left ? 0 : stuck + 1;
        if (stuck > STUCK_MAX) return done ? (int32_t)(done * 4) : -ZX_EIO;
    }
    return (int32_t)(done * 4);
}

static void pcm_close(vfs_node_t *n) {
    (void)n;
    hda_pcm_start();                     /* birikmeyi bekleyen kısa ses de çalınsın */
    g_open = 0;
}

static int pcm_poll(vfs_node_t *n, short events) {
    (void)n;
    return hda_pcm_space() >= POLL_ROOM ? (events & POLLOUT) : 0;
}

static vfs_node_ops_t g_ops = { .write = pcm_write, .close = pcm_close, .poll = pcm_poll };
static vfs_node_t g_node = { .name = "pcm", .flags = VFS_CHARDEVICE, .ops = &g_ops };

int32_t pcm_open(void) {
    if (!hda_present()) return -ZX_ENOENT;
    if (g_open) return -ZX_EBUSY;
    int32_t fd = vfs_alloc_fd(&g_node, ZX_O_WRONLY);
    if (fd < 0) return -ZX_ENFILE;
    hda_set_notify(on_space);
    const char *path = task_get_current()->app, *name = path;
    while (*path) if (*path++ == '/') name = path;
    uint32_t i = 0;                      /* /live/sound içindeki tırnaklı metni bozmasın */
    for (; name[i] && i < sizeof(g_app) - 1; i++) g_app[i] = name[i] <= ' ' || name[i] == '"' || name[i] == '\\' ? '_' : name[i];
    g_app[i] = '\0';
    g_open = 1;
    return fd;
}

int         pcm_volume(void) { return g_volume; }
int         pcm_muted(void)  { return g_mute; }
const char *pcm_app(void)    { return g_open ? g_app : ""; }

/* "volume 0-100" | "mute 0|1". Karesel eğri: kulağa düzgün gelir, libsound ile aynıdır */
int pcm_control(const char *cmd) {
    int volume = !kstrncmp(cmd, "volume ", 7), v = 0, n = 0;
    if (!volume && kstrncmp(cmd, "mute ", 5)) return -ZX_EINVAL;
    for (cmd += volume ? 7 : 5; *cmd >= '0' && *cmd <= '9' && n < 4; cmd++, n++) v = v * 10 + (*cmd - '0');
    if (!n || *cmd || v > (volume ? 100 : 1)) return -ZX_EINVAL;
    if (volume) g_volume = v; else g_mute = v;
    hda_set_gain(g_mute ? 0 : (uint32_t)(g_volume * g_volume) * 32768u / 10000u);
    return 0;
}
