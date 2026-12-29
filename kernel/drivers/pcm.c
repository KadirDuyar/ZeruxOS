/* =============================================================================
 * ZeruX OS — PCM çıkışı: ses sürücüsünü dosya tanımlayıcı olarak sunar
 * File: kernel/drivers/pcm.c
 * =============================================================================
 * write(), poll() ve close() var olan VFS yolundan geçer. Her açan kendi yerini alır, sesler
 * sürücüde toplanır; program ölürse fd'si kapanır, yeri boşalır.
 */
#include "pcm.h"
#include "hda.h"
#include "cpu.h"
#include "libc.h"
#include "poll.h"
#include "task.h"
#include "vfs.h"
#include "wait.h"
#include "zerux/abi.h"

#define POLL_ROOM 1024u                  /* POLLOUT: bu kadar kare beklemeden yazılabilir */
#define STUCK_MAX 100                    /* 20 ms'lik beklemeler: 2 sn ilerleme yoksa aygıt durmuştur */

static wait_queue_head_t g_wait;
static int g_volume = 100, g_mute;

typedef struct {
    hda_stream_t pos;
    vfs_node_t   node;
    int          open;
    char         app[32];                /* açan program */
} stream_t;
static stream_t g_stream[PCM_STREAMS];

static void on_space(void) { wake_up_all(&g_wait); }             /* sürücünün kesmesinden */

static int32_t pcm_write(vfs_node_t *n, uint32_t off, uint32_t size, const uint8_t *buf) {
    hda_stream_t *s = &((stream_t *)n->device_data)->pos;
    (void)off;
    uint32_t frames = size / 4, done = 0;
    int stuck = 0;
    if (!frames) return -ZX_EINVAL;
    while ((done += hda_pcm_write(s, (const int16_t *)buf + done * 2, frames - done)) < frames) {
        /* Süreli bekleme: kesme gelmeyen makinede hda_pcm_poll() ilerletir */
        uint32_t left = hda_pcm_space(s);
        if (!wait_event_timeout(&g_wait, 20)) hda_pcm_poll();
        stuck = hda_pcm_space(s) != left ? 0 : stuck + 1;
        if (stuck > STUCK_MAX) return done ? (int32_t)(done * 4) : -ZX_EIO;
    }
    return (int32_t)(done * 4);
}

static void pcm_close(vfs_node_t *n) {
    hda_pcm_start();                     /* birikmeyi bekleyen kısa ses de çalınsın */
    ((stream_t *)n->device_data)->open = 0;
}

static int pcm_poll(vfs_node_t *n, short events) {
    return hda_pcm_space(&((stream_t *)n->device_data)->pos) >= POLL_ROOM ? (events & POLLOUT) : 0;
}

static vfs_node_ops_t g_ops = { .write = pcm_write, .close = pcm_close, .poll = pcm_poll };

int32_t pcm_open(void) {
    if (!hda_present()) return -ZX_ENOENT;
    stream_t *s = g_stream;
    uint32_t fl = irq_save();
    while (s < g_stream + PCM_STREAMS && s->open) s++;
    if (s < g_stream + PCM_STREAMS) s->open = 1;
    irq_restore(fl);
    if (s == g_stream + PCM_STREAMS) return -ZX_EBUSY;
    s->pos = (hda_stream_t){ 0, 0 };
    s->node = (vfs_node_t){ .name = "pcm", .flags = VFS_CHARDEVICE, .ops = &g_ops, .device_data = s };
    int32_t fd = vfs_alloc_fd(&s->node, ZX_O_WRONLY);
    if (fd < 0) { s->open = 0; return -ZX_ENFILE; }
    hda_set_notify(on_space);
    const char *path = task_get_current()->proc->app, *name = path;
    while (*path) if (*path++ == '/') name = path;
    uint32_t i = 0;                      /* /live/sound içindeki tırnaklı metni bozmasın */
    for (; name[i] && i < sizeof(s->app) - 1; i++) s->app[i] = name[i] <= ' ' || name[i] == '"' || name[i] == '\\' ? '_' : name[i];
    s->app[i] = '\0';
    return fd;
}

int         pcm_volume(void) { return g_volume; }
int         pcm_muted(void)  { return g_mute; }
const char *pcm_app(uint32_t i) { return i < PCM_STREAMS ? g_stream[i].open ? g_stream[i].app : "" : NULL; }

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
