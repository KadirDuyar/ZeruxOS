/* =============================================================================
 * ZeruX OS — Dosya önbelleği ve dosyadan eşlenen sayfalar
 * File: kernel/mm/filemap.c
 * =============================================================================
 * mmap dosyayı okumaz: sayfanın girdisine VMM_FLAG_FILE yazar. İlk dokunuşta dosyanın o
 * 64 KB'ı okunur ve RAM'de tutulur; aynı dosyayı eşleyen öteki bölgeler ve programlar aynı
 * çerçeveleri görür. Yazılabilen özel sayfa fork'taki gibi ilk yazışta kopyalanır (vmm_unshare).
 * read() de aynı sayfalardan okur. Dosyayı kullanan kalmayınca sayfalar atılmaz: program yeniden
 * açılınca diske gidilmez. Böyle boşta kalanlar RAM azalınca en eskisinden başlayarak bırakılır.
 * Yalnızca VFS_KEEPS taşıyan (ext2) dosyalar girer.
 * Çerçevenin sahibi sayaçtır (pmm_ref_block): dosya bir, her eşleme bir pay tutar.
 * =============================================================================
 */
#include "filemap.h"
#include "cpu.h"
#include "kheap.h"
#include "net.h"
#include "pmm.h"
#include "task.h"
#include "zerux/abi.h"

#define SLOTS  (VMM_PAGE_SIZE / 4)                    /* bir tablo çerçevesi: 1024 çerçeve numarası */
#define WINDOW 16u                                    /* bir kerede okunan sayfa (64 KB) */
#define IDLE_MAX 512u                                 /* boşta duran dosya; her biri dosya sisteminde bir düğümü açık tutar */

struct filemap {
    vfs_node_t *node;
    uint32_t    refs, changes;                        /* refs 0: boşta. changes: okurken dosya değişti mi */
    uint32_t    used;                                 /* son kullanış sırası */
    uint32_t    tops;
    uint32_t   *top;                                  /* iki düzeyli tablo: her girdisi 4 MB, 4 GB'a kadar */
    uint8_t     dead;                                 /* dosya silindi: boşta bekletilmez */
    filemap_t  *next;
};

const char *filemap_name(const filemap_t *m) { return m->node->name; }

static filemap_t *g_maps;
static uint32_t g_idle, g_clock;

static void *frame_of(uint32_t n) { return (void *)((uintptr_t)n * VMM_PAGE_SIZE); }      /* birebir harita */

static int grow(filemap_t *m, uint32_t page) {
    uint32_t n = page / SLOTS + 1;
    if (n <= m->tops) return 0;
    uint32_t *top = n <= SLOTS ? kzalloc(n * sizeof(*top)) : NULL;
    if (!top) return -1;
    for (uint32_t i = 0; i < m->tops; i++) top[i] = m->top[i];
    kfree(m->top);
    m->top = top;
    m->tops = n;
    return 0;
}

/* Sayfanın tablodaki yeri; create yoksa ya da bellek bittiyse NULL */
static uint32_t *slot(const filemap_t *m, uint32_t page, int create) {
    if (page / SLOTS >= m->tops) return NULL;
    uint32_t *d = &m->top[page / SLOTS];
    if (!*d && create) *d = (uint32_t)((uintptr_t)vmm_new_user_frame() / VMM_PAGE_SIZE);
    return *d ? &((uint32_t *)frame_of(*d))[page % SLOTS] : NULL;
}

static uint32_t cached(const filemap_t *m, uint32_t page) {
    const uint32_t *s = slot(m, page, 0);
    return s ? *s : 0;
}

/* [from, son) sayfalarını bırakır; unused: yalnızca kimsenin eşlemediklerini */
static uint32_t release(filemap_t *m, uint32_t from, int unused) {
    uint32_t n = 0;
    for (uint32_t i = from / SLOTS; i < m->tops; i++) {
        uint32_t *t = m->top[i] ? frame_of(m->top[i]) : NULL;
        for (uint32_t k = i == from / SLOTS ? from % SLOTS : 0; t && k < SLOTS; k++) {
            if (!t[k] || (unused && pmm_block_shared(frame_of(t[k])))) continue;
            pmm_free_block(frame_of(t[k]));
            t[k] = 0;
            n++;
        }
    }
    return n;
}

/* Boştaki (refs 0) dosyayı bırakır */
static void forget(filemap_t *m) {
    filemap_t **p = &g_maps;
    while (*p != m) p = &(*p)->next;
    *p = m->next;
    g_idle--;
    m->node->map = NULL;
    release(m, 0, 0);
    for (uint32_t i = 0; i < m->tops; i++) if (m->top[i]) pmm_free_block(frame_of(m->top[i]));
    kfree(m->top);
    if (m->node->ops->close) m->node->ops->close(m->node);
    kfree(m);
}

static int forget_oldest(void) {
    filemap_t *old = NULL;
    for (filemap_t *m = g_maps; m; m = m->next) if (!m->refs && (!old || m->used < old->used)) old = m;
    if (old) forget(old);
    return old != NULL;
}

filemap_t *filemap_open(vfs_node_t *node) {
    uint32_t fl = irq_save();
    filemap_t *m = node->map;
    if (m) {
        if (!m->refs++) g_idle--;
    } else if ((m = kzalloc(sizeof(*m))) != NULL) {
        if (node->ops->open) node->ops->open(node);
        m->node = node;
        m->refs = 1;
        m->next = g_maps;
        g_maps = node->map = m;
    }
    if (m) m->used = ++g_clock;
    irq_restore(fl);
    return m;
}

void filemap_ref(filemap_t *m) { __atomic_fetch_add(&m->refs, 1, __ATOMIC_RELAXED); }

void filemap_drop(filemap_t *m) {
    uint32_t fl = irq_save();
    if (--m->refs == 0) {
        g_idle++;
        if (m->dead) forget(m);
        else if (g_idle > IDLE_MAX) forget_oldest();
    }
    irq_restore(fl);
}

void filemap_forget(vfs_node_t *node) {
    uint32_t fl = irq_save();
    if (node->map) {
        if (node->map->refs) node->map->dead = 1;
        else forget(node->map);
    }
    irq_restore(fl);
}

void filemap_forget_idle(void) {
    uint32_t fl = irq_save();
    while (forget_oldest()) ;
    irq_restore(fl);
}

/* Çerçeve ararken çağrılabilir: kernel heap'ine ve dosya sistemine dokunmaz */
uint32_t filemap_reclaim(void) {
    uint32_t n = 0, fl = irq_save();
    for (filemap_t *m = g_maps; m; m = m->next) n += release(m, 0, 1);
    irq_restore(fl);
    return n;
}

uint32_t filemap_pages(void) {
    uint32_t n = 0, fl = irq_save();
    for (const filemap_t *m = g_maps; m; m = m->next)
        for (uint32_t i = 0; i < m->tops; i++) {
            const uint32_t *t = m->top[i] ? frame_of(m->top[i]) : NULL;
            for (uint32_t k = 0; t && k < SLOTS; k++) n += t[k] && !pmm_block_shared(frame_of(t[k]));
        }
    irq_restore(fl);
    return n;
}

/* Yeni sayfalardan önce: kullanılmayan önbellek RAM'in son sekizde birine girmez */
static void make_room(void) {
    uint32_t keep = pmm_get_total_blocks() / 8 + WINDOW;
    while (vmm_pages_available() < keep && forget_oldest()) ;
    if (vmm_pages_available() < keep) filemap_reclaim();
}

/* ── Okuma ──────────────────────────────────────────────────────────────── */

/* Sayfayı ve çevresindeki 64 KB'ı okur. 0 | -1 | -2 (bkz. filemap_fault). Kesmeler kapalı çağrılır, okurken açılır */
static int load(filemap_t *m, uint32_t page) {
    uint32_t first = page - page % WINDOW, at = first * VMM_PAGE_SIZE, have = 0, changes = m->changes;
    uint8_t *buf = task_get_current()->held_buf = kmalloc(WINDOW * VMM_PAGE_SIZE);
    if (!buf) return -1;
    cpu_sti();
    int32_t r = 1;
    while (have < WINDOW * VMM_PAGE_SIZE && (r = m->node->ops->read(m->node, at + have, WINDOW * VMM_PAGE_SIZE - have, buf + have)) > 0) have += (uint32_t)r;
    cpu_cli();
    make_room();
    int result = have > (page - first) * VMM_PAGE_SIZE ? 0 : -2;
    for (uint32_t i = 0; result == 0 && changes == m->changes && i < WINDOW; i++) {
        uint32_t p = first + (page - first + i) % WINDOW, from = (p - first) * VMM_PAGE_SIZE;      /* istenen sayfa önce */
        if (from >= have || (i && vmm_pages_available() <= VMM_USER_RESERVE)) continue;
        uint32_t *s = grow(m, p) < 0 ? NULL : slot(m, p, 1), part = have - from < VMM_PAGE_SIZE ? have - from : VMM_PAGE_SIZE;
        if (s && *s) continue;                        /* bu arada başka bir thread getirdi */
        uint8_t *f = s ? vmm_new_user_frame() : NULL;
        if (!f) { if (!i) result = -1; break; }
        kmemcpy(f, buf + from, part);
        *s = (uint32_t)((uintptr_t)f / VMM_PAGE_SIZE);
    }
    task_get_current()->held_buf = NULL;
    kfree(buf);
    return result;
}

/* Girdisi hâlâ "dosyadan" olan sayfayı bağlar: 0 | -1 */
static int map_page(page_directory_t *pdir, uintptr_t va, uint32_t frame) {
    uint32_t flags;
    vmm_page(pdir, va, &flags);
    if (!frame || !(flags & VMM_FLAG_FILE) || pmm_ref_block(frame_of(frame)) < 0) return -1;
    uint32_t give = flags & VMM_FLAG_WRITABLE ? VMM_FLAG_LAZY : 0;                         /* ilk yazan kopyalar */
    if (vmm_map_page(pdir, va, (uintptr_t)frame_of(frame), (flags & (VMM_FLAG_USER | VMM_FLAG_NOEXEC)) | VMM_FLAG_PRESENT | give) == 0) return 0;
    pmm_free_block(frame_of(frame));
    return -1;
}

int filemap_fault(page_directory_t *pdir, uintptr_t virt_addr) {
    task_t *t = task_get_current();
    uintptr_t va = virt_addr & ~(uintptr_t)0xFFF;
    uint32_t flags, fl = irq_save();
    vmm_page(pdir, va, &flags);
    if (!(flags & VMM_FLAG_FILE) || !t || t->page_directory != pdir) { irq_restore(fl); return 0; }

    /* Okurken öteki thread'ler haritayı değiştiremez. Çağrı onu zaten tutuyor olabilir */
    int mine = !t->mm_state;
    if (mine) mm_pin();
    const vm_region_t *g = vmm_region_at(&t->proc->regions, va);
    int r = 0;
    for (;;) {
        vmm_page(pdir, va, &flags);
        if (!(flags & VMM_FLAG_FILE)) { r = flags & VMM_FLAG_PRESENT ? 1 : 0; break; }     /* beklerken geldi ya da kalktı */
        if (!g || !g->file) break;
        uint64_t page = (g->offset + (va - g->start)) / VMM_PAGE_SIZE;
        if (page * VMM_PAGE_SIZE >= g->file->node->length) { r = -2; break; }
        uint32_t frame = cached(g->file, (uint32_t)page);
        if (!frame) {
            if ((r = load(g->file, (uint32_t)page)) < 0) break;
            continue;
        }
        r = map_page(pdir, va, frame) == 0 ? 1 : -1;
        /* Komşular da RAM'deyse onlar için ayrıca hata beklenmez */
        for (uint32_t i = 0; r > 0 && i < WINDOW; i++) {
            uint64_t p = page - page % WINDOW + i;
            uintptr_t at = va + (uintptr_t)(p - page) * VMM_PAGE_SIZE;
            if (p != page && at >= g->start && at < g->end) map_page(pdir, at, cached(g->file, (uint32_t)p));
        }
        break;
    }
    if (mine) mm_drop(t);
    irq_restore(fl);
    return r;
}

int32_t filemap_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *to) {
    uint32_t fl = irq_save(), done = 0;
    filemap_t *m = task_get_current() && !task_get_current()->held_buf ? filemap_open(node) : NULL;
    int r = m ? 0 : -1;
    while (r == 0 && done < size && offset + done < node->length) {
        uint32_t at = offset + done, in = at % VMM_PAGE_SIZE, part = VMM_PAGE_SIZE - in, frame = cached(m, at / VMM_PAGE_SIZE);
        if (!frame) { r = load(m, at / VMM_PAGE_SIZE); continue; }
        if (part > size - done) part = size - done;
        if (part > node->length - at) part = node->length - at;
        kmemcpy(to + done, (uint8_t *)frame_of(frame) + in, part);
        done += part;
    }
    if (m) filemap_drop(m);
    irq_restore(fl);
    return done || r == 0 ? (int32_t)done : node->ops->read(node, offset, size, to);      /* yer yok ya da disk hatası: doğrudan */
}

/* ── Dosya değişince ────────────────────────────────────────────────────── */

void filemap_written(vfs_node_t *node, uint32_t offset, const uint8_t *data, uint32_t len) {
    for (uint32_t done = 0; done < len; ) {
        uint32_t at = offset + done, in = at % VMM_PAGE_SIZE, part = VMM_PAGE_SIZE - in, fl = irq_save();
        if (part > len - done) part = len - done;
        if (node->map) {
            node->map->changes++;
            uint32_t f = cached(node->map, at / VMM_PAGE_SIZE);
            if (f) kmemcpy((uint8_t *)frame_of(f) + in, data + done, part);
        }
        irq_restore(fl);
        done += part;
    }
}

void filemap_resized(vfs_node_t *node, uint32_t size) {
    uint32_t fl = irq_save(), tail = size % VMM_PAGE_SIZE;
    if (node->map) {
        node->map->changes++;
        release(node->map, size / VMM_PAGE_SIZE + (tail != 0), 0);
        uint32_t f = tail ? cached(node->map, size / VMM_PAGE_SIZE) : 0;
        if (f) kmemset((uint8_t *)frame_of(f) + tail, 0, VMM_PAGE_SIZE - tail);
    }
    irq_restore(fl);
}
