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
#include "net.h"                         /* kmemcpy */
#include "poll.h"
#include "task.h"
#include "kheap.h"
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
    uint8_t     *fifo;                   /* OSS: programın tamponu, cap bayt; yoksa NULL */
    uint32_t     cap, frag, in, out, heard;   /* giren, sürücüye geçen, duyulan bayt (sıfırlamadan beri) */
    uint32_t     rate, phase;            /* programın hızı; son iki karesinin (from, to) arasındaki yer, 1/65536 */
    int16_t      from[2], to[2];
    char         app[32];                /* açan program */
} stream_t;
static stream_t g_stream[PCM_STREAMS];

#define ONE 65536u

/* En çok n kare 48000 Hz ses: programın kareleri arasında doğrusal geçiş. Dönen: üretilen kare */
static uint32_t convert(stream_t *s, int16_t *to, uint32_t n) {
    uint32_t step = s->rate * 512u / 375u /* ONE / 48000 */, i;
    for (i = 0; i < n; i++, s->phase += step) {
        for (; s->phase >= ONE; s->phase -= ONE, s->out += 4) {
            if (s->in == s->out) return i;
            const int16_t *next = (const int16_t *)(s->fifo + s->out % s->cap);
            for (int c = 0; c < 2; c++) { s->from[c] = s->to[c]; s->to[c] = next[c]; }
        }
        for (int c = 0; c < 2; c++) to[i * 2 + c] = (int16_t)(s->from[c] + (s->to[c] - s->from[c]) * (int32_t)(s->phase / 2) / 32768);
    }
    return n;
}

/* OSS tamponundan sürücüye. Kesmeler kapalı */
static void pump(stream_t *s) {
    while (s->rate != 48000) {
        int16_t part[256 * 2];
        uint32_t n = hda_pcm_space(&s->pos);
        if (!(n = convert(s, part, n < 256 ? n : 256))) break;
        hda_pcm_write(&s->pos, part, n);
    }
    while (s->rate == 48000 && s->in != s->out) {
        uint32_t at = s->out % s->cap, n = s->in - s->out;
        if (n > s->cap - at) n = s->cap - at;
        n = hda_pcm_write(&s->pos, (const int16_t *)(s->fifo + at), n / 4);
        if (!n) break;
        s->out += n * 4;
    }
    uint32_t heard = s->out - (HDA_QUEUE_MAX - hda_pcm_space(&s->pos)) * s->rate / 48000u * 4;
    if ((int32_t)(heard - s->heard) > 0) s->heard = heard;       /* geri gitmez */
    if (s->heard >= 1u << 30) {                                  /* sayaçlar taşmasın: tamponun katı kadar geri alınır */
        uint32_t back = s->heard / s->cap * s->cap;
        s->heard -= back; s->in -= back; s->out -= back;
    }
}

static void on_space(void) {                                     /* sürücünün kesmesinden */
    for (stream_t *s = g_stream; s < g_stream + PCM_STREAMS; s++) if (s->open && s->fifo) pump(s);
    wake_up_all(&g_wait);
}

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
    stream_t *s = n->device_data;
    hda_pcm_start();                     /* birikmeyi bekleyen kısa ses de çalınsın */
    uint32_t fl = irq_save();
    uint8_t *fifo = s->fifo;
    s->fifo = NULL;
    s->open = 0;
    irq_restore(fl);
    kfree(fifo);
}

static int pcm_poll(vfs_node_t *n, short events) {
    return hda_pcm_space(&((stream_t *)n->device_data)->pos) >= POLL_ROOM ? (events & POLLOUT) : 0;
}

static vfs_node_ops_t g_ops = { .write = pcm_write, .close = pcm_close, .poll = pcm_poll };

static int32_t open_with(vfs_node_ops_t *ops, uint32_t flags) {
    if (!hda_present()) return -ZX_ENOENT;
    stream_t *s = g_stream;
    uint32_t fl = irq_save();
    while (s < g_stream + PCM_STREAMS && s->open) s++;
    if (s < g_stream + PCM_STREAMS) s->open = 1;
    irq_restore(fl);
    if (s == g_stream + PCM_STREAMS) return -ZX_EBUSY;
    s->pos = (hda_stream_t){ 0, 0 };
    s->node = (vfs_node_t){ .name = "pcm", .flags = VFS_CHARDEVICE, .ops = ops, .device_data = s };
    s->fifo = NULL;
    s->in = s->out = s->heard = s->phase = 0;
    s->rate = 48000;
    kmemset(s->to, 0, sizeof(s->to));
    int32_t fd = vfs_alloc_fd(&s->node, ZX_O_WRONLY | flags);
    if (fd < 0) { s->open = 0; return -ZX_ENFILE; }
    hda_set_notify(on_space);
    const char *path = task_get_current()->proc->app, *name = path;
    while (*path) if (*path++ == '/') name = path;
    uint32_t i = 0;                      /* /live/sound içindeki tırnaklı metni bozmasın */
    for (; name[i] && i < sizeof(s->app) - 1; i++) s->app[i] = name[i] <= ' ' || name[i] == '"' || name[i] == '\\' ? '_' : name[i];
    s->app[i] = '\0';
    return fd;
}

int32_t pcm_open(void) { return open_with(&g_ops, 0); }

/* ── /dev/dsp (OSS) ─────────────────────────────────────────────────────── */

#define OSS_MAX   131072u                /* en büyük tampon: 0,7 sn */
#define OSS_FRAG  4096u
#define OSS_COUNT 4u
#define ENOTTY    25

static int set_buffer(stream_t *s, uint32_t frag, uint32_t count) {
    if (count > OSS_MAX / frag) count = OSS_MAX / frag;
    uint8_t *fifo = kmalloc(frag * count), *old;
    if (!fifo) return -ZX_ENOMEM;
    uint32_t fl = irq_save();
    old = s->fifo;
    s->fifo = fifo;
    s->frag = frag;
    s->cap  = frag * count;
    s->in = s->out = s->heard = 0;
    irq_restore(fl);
    kfree(old);
    return 0;
}

static uint32_t room(stream_t *s) {
    uint32_t fl = irq_save();
    pump(s);
    uint32_t n = s->cap - (s->in - s->heard);
    irq_restore(fl);
    return n;
}

static int32_t oss_write(vfs_node_t *node, uint32_t off, uint32_t size, const uint8_t *buf) {
    stream_t *s = node->device_data;
    uint32_t done = 0, n;
    (void)off;
    size &= ~3u;
    if (!size) return -ZX_EINVAL;
    if (!s->fifo && set_buffer(s, OSS_FRAG, OSS_COUNT) < 0) return -ZX_ENOMEM;
    for (int stuck = 0; done < size; ) {
        if (!(n = room(s))) {
            if (node->nonblock) break;
            if (!wait_event_timeout(&g_wait, 20)) hda_pcm_poll();
            if (++stuck > STUCK_MAX) return done ? (int32_t)done : -ZX_EIO;
            continue;
        }
        stuck = 0;
        uint32_t at = s->in % s->cap;
        if (n > size - done) n = size - done;
        if (n > s->cap - at) n = s->cap - at;
        kmemcpy(s->fifo + at, buf + done, n);
        s->in += n;
        done  += n;
    }
    (void)room(s);
    return done ? (int32_t)done : -ZX_EAGAIN;
}

static int oss_poll(vfs_node_t *n, short events) {
    stream_t *s = n->device_data;
    return !s->fifo || room(s) >= s->frag ? (events & POLLOUT) : 0;
}

static vfs_node_ops_t g_oss_ops = { .write = oss_write, .close = pcm_close, .poll = oss_poll };

int32_t pcm_oss_open(uint32_t flags) { return open_with(&g_oss_ops, flags & ZX_O_NONBLOCK); }

int pcm_oss_ioctl(int32_t kfd, uint32_t op, uint32_t v[4]) {
    vfs_node_t *node = vfs_get_node(kfd);
    if (!node || node->ops != &g_oss_ops || (op >> 8 & 0xFF) != 'P') return -ENOTTY;
    stream_t *s = node->device_data;
    if (!s->fifo && (op & 0xFF) != 10 && set_buffer(s, OSS_FRAG, OSS_COUNT) < 0) return -ZX_ENOMEM;
    uint32_t left = s->fifo ? room(s) : 0;
    switch (op & 0xFF) {
        case 0:  s->in = s->out = s->heard = 0; return 0;                            /* RESET: sürücüye geçmiş son parça duyulur */
        case 1:                                                                      /* SYNC: hepsi duyulana dek */
            hda_pcm_start();
            for (int i = 0; room(s) < s->cap && i < STUCK_MAX; i++) if (!wait_event_timeout(&g_wait, 20)) hda_pcm_poll();
            return 0;
        case 2:                                                                      /* SPEED */
            s->rate = v[0] < 8000 ? 8000 : v[0] > 192000 ? 192000 : v[0];
            v[0] = s->rate;
            return 4;
        case 3:  v[0] = 1; return 4;                                                 /* STEREO, CHANNELS, SETFMT: yalnız bunlar */
        case 6:  v[0] = 2; return 4;
        case 5: case 11: v[0] = 0x10; return 4;                                      /* AFMT_S16_LE */
        case 4:  v[0] = s->frag; return 4;
        case 8:  hda_pcm_start(); return 0;                                          /* POST */
        case 10: {                                                                   /* SETFRAGMENT: adet << 16 | log2(boy) */
            uint32_t shift = v[0] & 0xFFFF, count = v[0] >> 16;
            if (shift < 4) shift = 4;
            if (shift > 15) shift = 15;
            int r = set_buffer(s, 1u << shift, count < 2 ? 2 : count);
            return r < 0 ? r : 4;
        }
        case 12: v[0] = left / s->frag; v[1] = s->cap / s->frag; v[2] = s->frag; v[3] = left; return 16;       /* GETOSPACE */
        case 14: node->nonblock = 1; return 0;
        case 15: v[0] = 0x1200; return 4;                                            /* GETCAPS: REALTIME | TRIGGER */
        case 16:                                                                     /* SETTRIGGER | GETTRIGGER */
            if (op >> 30 & 1) { if (v[0] & 2) hda_pcm_start(); } else v[0] = 2;
            return 4;
        case 18: v[0] = s->heard; v[1] = s->heard / s->frag; v[2] = s->heard % s->cap; return 12;              /* GETOPTR */
        case 23: v[0] = s->in - s->heard; return 4;                                  /* GETODELAY */
        default: return -ZX_EINVAL;
    }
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
