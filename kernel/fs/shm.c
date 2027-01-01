/* =============================================================================
 * ZeruX OS — Paylaşılan bellek dosyası (memfd)
 * File: kernel/fs/shm.c
 * =============================================================================
 * Diskte yeri olmayan, sayfaları RAM'de duran dosya. fd'yi miras alan her program aynı
 * sayfaları MAP_SHARED ile görür. Çerçevenin sahibi sayaçtır (pmm_ref_block): dosya bir,
 * her eşleme bir pay tutar. Dosya kapansa da küçülse de eşlenmiş sayfa yaşar.
 * =============================================================================
 */
#include "shm.h"
#include "cpu.h"
#include "kheap.h"
#include "net.h"
#include "pmm.h"
#include "vmm.h"
#include "zerux/abi.h"

#define SLOTS 1024u                                       /* bir dizin çerçevesi: 4 MB'lık yer */

typedef struct {
    vfs_node_t node;                                      /* ilk alan: node == shm_t */
    uint32_t   refs;                                      /* kapanmamış sahip sayısı */
    shm_quota_t *quota;                                   /* NULL: sınırsız */
    uint32_t   dir[ZX_SHM_MAX / VMM_PAGE_SIZE / SLOTS];   /* dizin çerçevelerinin numaraları, 0: yok */
} shm_t;

static uint32_t *slots(uint32_t frame) { return (uint32_t *)((uintptr_t)frame * VMM_PAGE_SIZE); }      /* birebir harita */
static void      drop(uint32_t frame)  { pmm_free_block((void *)((uintptr_t)frame * VMM_PAGE_SIZE)); }

static uint32_t find(const shm_t *s, uint32_t page) {
    uint32_t d = s->dir[page / SLOTS];
    return d ? slots(d)[page % SLOTS] : 0;
}

uintptr_t shm_frame(vfs_node_t *n, uint32_t page) {
    shm_t *s = (shm_t *)n;
    if (page >= (n->length + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE) return 0;
    uint32_t *d = &s->dir[page / SLOTS];
    if (!*d) *d = (uint32_t)((uintptr_t)vmm_new_user_frame() / VMM_PAGE_SIZE);
    if (!*d) return 0;
    uint32_t *f = &slots(*d)[page % SLOTS];
    if (!*f) {
        if (s->quota && s->quota->pages >= s->quota->max) return 0;
        *f = (uint32_t)((uintptr_t)vmm_new_user_frame() / VMM_PAGE_SIZE);
        if (*f && s->quota) s->quota->pages++;
    }
    return (uintptr_t)*f * VMM_PAGE_SIZE;
}

int shm_resize(vfs_node_t *n, uint32_t bytes) {
    shm_t *s = (shm_t *)n;
    if (bytes > ZX_SHM_MAX) return -ZX_EINVAL;
    uint32_t fl = irq_save(), keep = (bytes + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE, tail = bytes % VMM_PAGE_SIZE;
    if (bytes < n->length) {
        for (uint32_t i = keep / SLOTS; i < sizeof(s->dir) / sizeof(s->dir[0]); i++) {
            if (!s->dir[i]) continue;
            uint32_t *f = slots(s->dir[i]), from = i == keep / SLOTS ? keep % SLOTS : 0;
            for (uint32_t k = from; k < SLOTS; k++) if (f[k]) { drop(f[k]); f[k] = 0; if (s->quota) s->quota->pages--; }
            if (!from) { drop(s->dir[i]); s->dir[i] = 0; }
        }
        /* Yeniden büyüyünce kesilen baytlar geri gelmesin */
        uint32_t last = tail ? find(s, keep - 1) : 0;
        if (last) kmemset((uint8_t *)slots(last) + tail, 0, VMM_PAGE_SIZE - tail);
    }
    n->length = bytes;
    irq_restore(fl);
    return 0;
}

/* Programın tamponu dokununca dolabilir: kopya sayfa sayfa, her biri kesmeler kapalı */
static int32_t shm_read(vfs_node_t *n, uint32_t off, uint32_t size, uint8_t *buf) {
    uint32_t done = 0;
    while (done < size) {
        uint32_t fl = irq_save(), at = off + done, in = at % VMM_PAGE_SIZE, part = VMM_PAGE_SIZE - in;
        if (at >= n->length) { irq_restore(fl); break; }
        if (part > size - done) part = size - done;
        if (part > n->length - at) part = n->length - at;
        uint32_t f = find((shm_t *)n, at / VMM_PAGE_SIZE);
        if (f) kmemcpy(buf + done, (uint8_t *)slots(f) + in, part);
        else   kmemset(buf + done, 0, part);
        irq_restore(fl);
        done += part;
    }
    return (int32_t)done;
}

static int32_t shm_write(vfs_node_t *n, uint32_t off, uint32_t size, const uint8_t *buf) {
    uint32_t done = 0;
    if (off > ZX_SHM_MAX || size > ZX_SHM_MAX - off) return -ZX_ENOSPC;
    while (done < size) {
        uint32_t fl = irq_save(), at = off + done, in = at % VMM_PAGE_SIZE, part = VMM_PAGE_SIZE - in, old = n->length;
        if (part > size - done) part = size - done;
        if (at + part > old) n->length = at + part;
        uintptr_t f = shm_frame(n, at / VMM_PAGE_SIZE);
        if (f) kmemcpy((uint8_t *)f + in, buf + done, part);
        else   n->length = old;
        irq_restore(fl);
        if (!f) break;
        done += part;
    }
    return done || !size ? (int32_t)done : -ZX_ENOSPC;
}

static void shm_close(vfs_node_t *n) {
    shm_t *s = (shm_t *)n;
    if (--s->refs) return;
    shm_resize(n, 0);
    if (s->quota) s->quota->files--;
    kfree(n);                                             /* vfs_close() bundan sonra node'a dokunmaz */
}

static vfs_node_ops_t g_ops = { .read = shm_read, .write = shm_write, .close = shm_close, .truncate = shm_resize };

int shm_is(const vfs_node_t *n) { return n && n->ops == &g_ops; }

void shm_ref(vfs_node_t *n) { ((shm_t *)n)->refs++; }

void shm_set_quota(vfs_node_t *n, shm_quota_t *q) {
    ((shm_t *)n)->quota = q;
    q->files++;
}

vfs_node_t *shm_new(void) {
    shm_t *s = kzalloc(sizeof(*s));
    if (!s) return NULL;
    s->node = (vfs_node_t){ .name = "memfd", .flags = VFS_FILE, .ops = &g_ops };
    s->refs = 1;
    return &s->node;
}

int32_t shm_create(void) {
    vfs_node_t *n = shm_new();
    if (!n) return -ZX_ENOMEM;
    int32_t fd = vfs_alloc_fd(n, ZX_O_RDWR);
    if (fd < 0) kfree(n);
    return fd < 0 ? -ZX_ENFILE : fd;
}
