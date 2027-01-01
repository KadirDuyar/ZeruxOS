/* =============================================================================
 * ZeruX OS — ext2 dosya sistemi (okuma + yazma)
 * File: kernel/fs/ext2.c
 * =============================================================================
 * Linux programlarının kök bölümü: harf büyüklüğüne duyarlı adlar, bağlar, izin ve sahip alanları.
 * ext2 rev 1, 1/2/4 KB blok. Tanınmayan "incompat" özelliği (ext4 extents, kurtarma bekleyen
 * günlük...) olan birim bağlanmaz; tanınmayan "ro_compat" özelliği olan salt okunur bağlanır.
 *
 * Diskteki hiçbir sayıya güvenilmez: her blok ve inode numarası sınırlarla denetlenir, serbest
 * bırakılmış blok ikinci kez bırakılamaz (döngülü dolaylı blok böyle durur). Yapısal bozukluk
 * görülünce işlem -EIO verir ve birim salt okunur olur: hata yayılmaz.
 *
 * Ertelenmiş yazma: dosyaların tam blokları hemen diske gider; yarım bloklar, inode'lar, dizinler ve
 * haritalar önbellekte birikir, en geç 1 saniye sonra (flushd) ya da fsync ile iner. İniş sırası
 * veri ve haritalar, inode'lar, dizinlerdir. Günlük (journal) yoktur: arada elektrik kesilirse
 * fsync edilen dosyalar durur, gerisini e2fsck onarır. İlk yazmadan önce birim "temiz değil" diye
 * işaretlenir; her şey inince işaret geri alınır.
 *
 * Silinen dosya açıksa içeriği son kapanışa kadar durur. Aynı inode'un bütün adları tek düğümdür.
 */
#include "ext2.h"
#include "filemap.h"
#include "vfs.h"
#include "blk.h"
#include "kheap.h"
#include "task.h"
#include "scheduler.h"
#include "klog.h"
#include "cpu.h"
#include "wait.h"
#include "rtc.h"
#include "libc.h"
#include "net.h"                         /* kmemcpy, kmemset */
#include "zerux/abi.h"

#define NONE           0xFFFFFFFFu
#define ROOT_INO       2u
#define INCOMPAT_KNOWN 0x0002u           /* dizin girdisinde dosya türü */
#define ROCOMPAT_KNOWN 0x0003u           /* seyrek superblock kopyaları, 2 GB üstü dosya */
#define STATE_VALID    1u
#define FL_INDEX       0x1000u           /* dizinin arama ağacı var: dizine yazınca geçersizdir */
#define XATTR_MAGIC    0xEA020000u
#define FAST_LINK      60u               /* bundan kısa bağ inode'un içinde durur */
#define MAX_LINKS      32000u

#define MAX_VOLUMES    3                 /* sistem diskininki ve testteki iki bellek diski */
#define BUFS           64u
#define CHUNK          64u               /* düğümler bu kadar kadar ayrılır, geri verilmez: açık fd'ler onları gösterir */
#define CHUNKS         32u
#define IDLE_MIN       64u               /* boştaki düğüm bundan azsa eskisi alınmaz, yer açılır: çekirdek görevlerinin elindekiler de korunur */

typedef struct {
    uint32_t inodes, blocks, reserved, free_blocks, free_inodes, first_block, log_block, log_frag;
    uint32_t group_blocks, group_frags, group_inodes, mount_time, write_time;
    uint16_t mounts, max_mounts, magic, state, errors, minor;
    uint32_t checked, interval, creator, revision;
    uint16_t uid, gid;
    uint32_t first_inode;
    uint16_t inode_size, group;
    uint32_t compat, incompat, ro_compat;
} super_t;

typedef struct {
    uint32_t block_map, inode_map, inode_table;
    uint16_t free_blocks, free_inodes, dirs, pad[7];
} group_t;

typedef struct {
    uint16_t mode, uid;
    uint32_t size, atime, ctime, mtime, dtime;
    uint16_t gid, links;
    uint32_t sectors, flags, os1, block[15], generation, xattr, size_high, frag;
    uint16_t os2[2], uid_high, gid_high;
    uint32_t os3;
} inode_t;

typedef struct {
    uint32_t ino;
    uint16_t len;
    uint8_t  name_len, type;
    char     name[];
} entry_t;

_Static_assert(sizeof(super_t) == 104 && sizeof(group_t) == 32 && sizeof(inode_t) == 128 && sizeof(entry_t) == 8, "ext2 disk bicimi");

enum { K_DATA, K_INODE, K_DIR, KINDS };  /* diske iniş sırası */

typedef struct { uint32_t block, used; uint8_t dirty, kind; } buf_t;

struct vol;
typedef struct {
    struct vol *vol;
    uint32_t    ino;
    inode_t     in;
    uint8_t     in_use, orphan;          /* orphan: adı kalmadı, son kapanışta silinecek */
    uint32_t    open_count, last_used, stamp;            /* stamp: vfs_node_stamp() */
    uint32_t    goal;                    /* dosyanın sıradaki bloğu için en iyi yer */
    uint32_t    list_index, list_at;     /* sırayla listelemenin kaldığı yer */
    vfs_node_t  node;
} file_t;

typedef struct vol {
    uint8_t     mounted, read_only;
    uint8_t     was_clean, clean;        /* bağlanırken; şu an diskte */
    uint8_t     counts_dirty, failed;    /* failed: bir yazma başarısız oldu, henüz kimseye bildirilmedi */
    uint8_t     lost;                    /* ertelenmiş bir yazma kayboldu: fsync artık hep hata verir */
    uint32_t    orphans;
    volatile uint8_t lazy;               /* diske inmeyi bekleyen bir şey var */
    char        path[16];
    blk_dev_t  *dev;
    uint32_t    start, sectors, bs, shift, per_block;    /* per_block: blok başına sektör */
    uint32_t    blocks, inodes, first_block, first_data, first_inode, inode_size;
    uint32_t    group_blocks, group_inodes, groups, table_blocks;
    uint32_t    free_blocks, free_inodes;
    uint8_t     typed;                   /* dizin girdileri tür taşır */

    buf_t       buf[BUFS];
    uint8_t    *mem;
    uint32_t    clock;

    task_t * volatile owner;
    volatile uint32_t depth;
    wait_queue_head_t waiters;

    file_t     *chunk[CHUNKS];
    uint32_t    chunks;
    vfs_node_t *root;
} vol_t;

static vol_t g_vol[MAX_VOLUMES];

#define FOR_FILES(v, f) for (uint32_t i_ = 0; i_ < (v)->chunks * CHUNK; i_++) for (file_t *f = &(v)->chunk[i_ / CHUNK][i_ % CHUNK]; f; f = NULL)

/* ── Kilit ──────────────────────────────────────────────────────────────── */

static void lock(vol_t *v) {
    task_t *me = task_get_current();
    uint32_t fl = irq_save();
    while (v->owner && v->owner != me) wait_event_timeout(&v->waiters, 1000);      /* süre yalnızca güvencedir */
    v->owner = me;
    v->depth++;
    irq_restore(fl);
}

static void unlock(vol_t *v) {
    uint32_t fl = irq_save();
    int waited = 0;
    if (v->depth && --v->depth == 0) {
        waited = v->waiters.head != NULL;
        v->owner = NULL;
        wake_up(&v->waiters);
    }
    irq_restore(fl);
    if (waited) schedule();              /* art arda işlem yapan görev bekleyeni aç bırakmasın */
}

int ext2_lock_held_by(const task_t *t) {
    for (int i = 0; t && i < MAX_VOLUMES; i++) if (g_vol[i].owner == t) return 1;
    return 0;
}

void ext2_release_locks_of(task_t *t) {
    uint32_t fl = irq_save();
    for (int i = 0; t && i < MAX_VOLUMES; i++) {
        if (g_vol[i].owner != t) continue;
        g_vol[i].owner = NULL;
        g_vol[i].depth = 0;
        wake_up_all(&g_vol[i].waiters);
    }
    irq_restore(fl);
}

/* Uzun işlerin arasında: dizin çağrıları kesmeler kapalı gelir, fare ve öteki görevler beklemesin */
static void breathe(void) {
    uint32_t fl = irq_save();
    cpu_sti();
    schedule();
    irq_restore(fl);
}

/* ── Blok önbelleği ─────────────────────────────────────────────────────── */

static int corrupt(vol_t *v, const char *what) {
    if (!v->read_only) kerr("ext2", "%s is damaged (%s): read-only from now on, run e2fsck", v->path, what);
    v->read_only = 1;
    return -ZX_EIO;
}

static uint8_t *buf_data(const vol_t *v, const buf_t *b) { return v->mem + ((uint32_t)(b - v->buf) << v->shift); }

static void buf_write(vol_t *v, buf_t *b) {
    b->dirty = 0;
    if (blk_write(v->dev, v->start + b->block * v->per_block, v->per_block, buf_data(v, b)) == 0) return;
    if (!v->dev->gone) corrupt(v, "write error");
    v->failed = v->lost = 1;
}

/* Kirli blokları sırasıyla yazar; her türden sonra aygıtın önbelleği de boşalır */
static void flush(vol_t *v) {
    for (int kind = 0; kind < KINDS; kind++) {
        int any = 0;
        for (uint32_t i = 0; i < BUFS; i++) if (v->buf[i].dirty && v->buf[i].kind == kind) { buf_write(v, &v->buf[i]); any = 1; }
        if (any && blk_flush(v->dev) != 0) v->failed = 1;
    }
}

static buf_t *buf_find(vol_t *v, uint32_t block) {
    for (uint32_t i = 0; i < BUFS; i++) if (v->buf[i].block == block) return &v->buf[i];
    return NULL;
}

/* En eski temiz yer; hepsi kirliyse önce hepsi iner (tek tek inseydi sıra bozulurdu) */
static buf_t *buf_take(vol_t *v, uint32_t block, int kind) {
    buf_t *b = NULL;
    while (!b) {
        for (uint32_t i = 0; i < BUFS; i++) if (!v->buf[i].dirty && (!b || v->buf[i].used < b->used)) b = &v->buf[i];
        if (!b) flush(v);
    }
    *b = (buf_t){ .block = block, .used = ++v->clock, .kind = (uint8_t)kind };
    return b;
}

/* Bloğun önbellekteki verisi. Gösterici, ardından BUFS'tan çok daha az blok istendiği sürece geçerlidir */
static void *get(vol_t *v, uint32_t block, int kind) {
    if (block >= v->blocks) { corrupt(v, "block number out of range"); return NULL; }
    buf_t *b = buf_find(v, block);
    if (!b) {
        b = buf_take(v, NONE, kind);     /* okuma yarıda kalırsa geçersiz */
        if (blk_read(v->dev, v->start + block * v->per_block, v->per_block, buf_data(v, b)) != 0) return NULL;
        b->block = block;
    }
    b->used = ++v->clock;
    b->kind = (uint8_t)kind;
    return buf_data(v, b);
}

/* Yeni ayrılmış blok: eski içeriği okunmaz, sıfırdır */
static void *get_zero(vol_t *v, uint32_t block, int kind) {
    buf_t *b = buf_find(v, block);
    if (!b) b = buf_take(v, block, kind);
    b->used  = ++v->clock;
    b->kind  = (uint8_t)kind;
    b->dirty = v->lazy = 1;
    kmemset(buf_data(v, b), 0, v->bs);
    return buf_data(v, b);
}

static void mark(vol_t *v, const void *p) {
    v->buf[(uint32_t)((const uint8_t *)p - v->mem) >> v->shift].dirty = 1;
    v->lazy = 1;
}

/* Bu bloklar önbelleğe uğramadan okunacak (kirli kopya önce insin) ya da yazılacak (kopya eskidi) */
static void bypass(vol_t *v, uint32_t block, uint32_t n, int writing) {
    for (uint32_t i = 0; i < BUFS; i++) {
        buf_t *b = &v->buf[i];
        if (b->block < block || b->block - block >= n) continue;
        if (writing) { b->block = NONE; b->dirty = 0; b->used = 0; }
        else if (b->dirty) buf_write(v, b);
    }
}

/* ── Superblock ve bloklar ──────────────────────────────────────────────── */

static super_t *super(vol_t *v) {
    uint8_t *p = get(v, v->first_block, K_DATA);
    return p ? (super_t *)(p + (v->bs > 1024 ? 1024 : 0)) : NULL;
}

/* "Temiz" işareti hemen diske gider: 0 | -EIO */
static int set_clean(vol_t *v, int clean) {
    super_t *s = super(v);
    if (!s) return -ZX_EIO;
    s->state = (uint16_t)(clean ? s->state | STATE_VALID : s->state & ~STATE_VALID);
    buf_write(v, buf_find(v, v->first_block));
    if (v->failed || blk_flush(v->dev) != 0) return -ZX_EIO;
    v->clean = (uint8_t)clean;
    return 0;
}

static int vol_sync(vol_t *v) {
    v->lazy = 0;
    super_t *s = v->counts_dirty ? super(v) : NULL;
    if (s) {
        s->free_blocks = v->free_blocks;
        s->free_inodes = v->free_inodes;
        mark(v, s);
        v->counts_dirty = 0;
    }
    flush(v);
    v->lazy = 0;
    int r = blk_flush(v->dev) != 0 || v->failed ? -ZX_EIO : 0;
    v->failed = 0;
    return r;
}

static int block_ok(const vol_t *v, uint32_t b) { return b >= v->first_data && b < v->blocks; }

static uint32_t group_start(const vol_t *v, uint32_t g) { return v->first_block + g * v->group_blocks; }

static uint32_t group_size(const vol_t *v, uint32_t g) {
    return g == v->groups - 1 ? v->blocks - group_start(v, g) : v->group_blocks;
}

static group_t *group(vol_t *v, uint32_t g) {
    uint32_t per = v->bs / sizeof(group_t);
    group_t *d = get(v, v->first_block + 1 + g / per, K_DATA);
    if (!d) return NULL;
    d += g % per;
    if (block_ok(v, d->block_map) && block_ok(v, d->inode_map) && block_ok(v, d->inode_table) && v->table_blocks <= v->blocks - d->inode_table) return d;
    corrupt(v, "group descriptor");
    return NULL;
}

/* Haritalar ve inode tablosu hiçbir dosyaya verilmez, geri de alınmaz */
static int is_meta(const vol_t *v, const group_t *d, uint32_t b) {
    return b == d->block_map || b == d->inode_map || (b >= d->inode_table && b - d->inode_table < v->table_blocks);
}

/* map'te from'dan sonraki ilk sıfır bit; yoksa n */
static uint32_t zero_bit(const uint8_t *map, uint32_t from, uint32_t n) {
    while (from < n) {
        if (map[from >> 3] == 0xFF) from = (from | 7) + 1;
        else if (map[from >> 3] & (1u << (from & 7))) from++;
        else return from;
    }
    return n;
}

static int block_alloc(vol_t *v, file_t *f, uint32_t *out) {
    uint32_t goal = block_ok(v, f->goal) ? f->goal : group_start(v, (f->ino - 1) / v->group_inodes);
    uint32_t first = (goal - v->first_block) / v->group_blocks;
    for (uint32_t n = 0; n <= v->groups; n++) {                  /* ilk gruba sonunda baştan bakılır */
        uint32_t g = (first + n) % v->groups, size = group_size(v, g);
        group_t *d = group(v, g);
        if (!d) return -ZX_EIO;
        if (!d->free_blocks) continue;
        uint8_t *map = get(v, d->block_map, K_DATA);
        if (!map) return -ZX_EIO;
        uint32_t bit = zero_bit(map, n ? 0 : (goal - v->first_block) % v->group_blocks, size), b = group_start(v, g) + bit;
        if (bit >= size) continue;
        if (!block_ok(v, b) || is_meta(v, d, b)) return corrupt(v, "block bitmap");
        map[bit >> 3] |= (uint8_t)(1u << (bit & 7));
        mark(v, map);
        d->free_blocks--;
        mark(v, d);
        if (v->free_blocks) v->free_blocks--;
        v->counts_dirty = 1;
        f->in.sectors += v->per_block;
        f->goal = b + 1;
        *out = b;
        return 0;
    }
    return -ZX_ENOSPC;
}

static int block_free(vol_t *v, file_t *f, uint32_t b) {
    if (!block_ok(v, b)) return corrupt(v, "block number out of range");
    uint32_t g = (b - v->first_block) / v->group_blocks, bit = (b - v->first_block) % v->group_blocks;
    group_t *d = group(v, g);
    uint8_t *map = d ? get(v, d->block_map, K_DATA) : NULL;
    if (!map) return -ZX_EIO;
    if (is_meta(v, d, b) || !(map[bit >> 3] & (1u << (bit & 7)))) return corrupt(v, "block used twice");
    map[bit >> 3] &= (uint8_t)~(1u << (bit & 7));
    mark(v, map);
    d->free_blocks++;
    mark(v, d);
    v->free_blocks++;
    v->counts_dirty = 1;
    f->in.sectors -= f->in.sectors < v->per_block ? f->in.sectors : v->per_block;
    return 0;
}

/* ── Dosyanın blokları ──────────────────────────────────────────────────── */

/* Dosyanın n. bloğunun diskteki yeri; 0 = delik. fresh verilirse delik doldurulur ve *fresh, blok
 * şimdi ayrıldıysa 1 olur: içinde eski bir dosyanın verisi vardır. */
static int map_block(vol_t *v, file_t *f, uint32_t n, uint32_t *out, int *fresh) {
    uint32_t sh = v->shift - 2, parent = 0, index[4], *slot;
    int depth = 0;
    if (n < 12) index[0] = n;
    else {
        for (n -= 12, depth = 1; n >> (sh * (uint32_t)depth); depth++) {
            n -= 1u << (sh * (uint32_t)depth);
            if (depth == 3) return -ZX_EFBIG;
        }
        index[0] = 11 + (uint32_t)depth;
        for (int d = 1; d <= depth; d++) index[d] = (n >> (sh * (uint32_t)(depth - d))) & ((1u << sh) - 1);
    }
    if (fresh) *fresh = 0;
    for (int d = 0; ; d++) {
        slot = d ? get(v, parent, K_DATA) : f->in.block;
        if (!slot) return -ZX_EIO;
        uint32_t b = slot[index[d]];
        if (!b && !fresh) { *out = 0; return 0; }
        if (!b) {
            int r = block_alloc(v, f, &b);
            if (r < 0) return r;
            if (d < depth) get_zero(v, b, K_DATA);
            slot = d ? get(v, parent, K_DATA) : f->in.block;     /* ayırırken önbellek değişmiş olabilir */
            if (!slot) return -ZX_EIO;
            slot[index[d]] = b;
            if (d) mark(v, slot);
            *fresh = d == depth;
        }
        if (!block_ok(v, b)) return corrupt(v, "block number out of range");
        if (d == depth) { *out = b; return 0; }
        parent = b;
    }
}

/* b'nin altındaki ağacın from. bloğundan sonrasını bırakır; from 0 ise b'yi de. b önce bırakılır:
 * kendisini gösteren dolaylı blok ikinci gelişte "zaten boş" çıkar ve döngü biter. */
static int free_tree(vol_t *v, file_t *f, uint32_t b, uint32_t depth, uint32_t from) {
    int r = from ? 0 : block_free(v, f, b);
    if (r < 0 || !depth) return r;
    if (!block_ok(v, b)) return corrupt(v, "block number out of range");
    uint32_t sh = (v->shift - 2) * (depth - 1), first = from >> sh;
    if (depth == 1) breathe();
    for (uint32_t i = first; i < v->bs / 4; i++) {
        uint32_t *p = get(v, b, K_DATA), sub = i == first ? from & ((1u << sh) - 1) : 0;
        if (!p) return -ZX_EIO;
        uint32_t c = p[i];
        if (!c) continue;
        if (from && !sub) { p[i] = 0; mark(v, p); }
        if ((r = free_tree(v, f, c, depth - 1, sub)) < 0) return r;
    }
    return 0;
}

/* Dosyanın first. bloğundan sonrasını bırakır */
static int free_from(vol_t *v, file_t *f, uint32_t first) {
    int r = 0;
    for (uint32_t i = first; i < 12 && r == 0; i++) {
        uint32_t b = f->in.block[i];
        f->in.block[i] = 0;
        if (b) r = free_tree(v, f, b, 0, 0);
    }
    for (uint32_t d = 1, base = 12; d <= 3 && r == 0; d++) {
        uint32_t span = 1u << ((v->shift - 2) * d), b = f->in.block[11 + d];
        if (b && first < base + span) {
            uint32_t from = first > base ? first - base : 0;
            if (!from) f->in.block[11 + d] = 0;
            r = free_tree(v, f, b, d, from);
        }
        base += span;
    }
    f->goal = 0;
    return r;
}

/* ── Inode ──────────────────────────────────────────────────────────────── */

/* Saat ayarsızsa 2020-09: silinme zamanı küçük bir sayı olursa e2fsck onu inode numarası sanar */
static uint32_t now(void) {
    rtc_time_t t;
    rtc_read_time(&t);
    if (t.year < 1980 || t.year > 2105 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31) return 1600000000u;
    uint32_t y = t.year - (t.month <= 2), m = (t.month + 9u) % 12u;                    /* yıl marttan başlar: artık gün sonda */
    uint32_t days = y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + t.day - 1 - 719468u;
    return days * 86400u + t.hour * 3600u + t.minute * 60u + t.second;
}

static uint32_t type_of(const file_t *f) { return f->in.mode & ZX_S_IFMT; }

static inode_t *inode_at(vol_t *v, uint32_t ino) {
    group_t *d = group(v, (ino - 1) / v->group_inodes);
    if (!d) return NULL;
    uint32_t at = (ino - 1) % v->group_inodes * v->inode_size;
    uint8_t *p = get(v, d->inode_table + (at >> v->shift), K_INODE);
    return p ? (inode_t *)(p + (at & (v->bs - 1))) : NULL;
}

static int inode_write(vol_t *v, file_t *f) {
    inode_t *p = inode_at(v, f->ino);
    if (!p) return -ZX_EIO;
    kmemcpy(p, &f->in, sizeof(*p));
    mark(v, p);
    return 0;
}

/* dir'in grubundan başlar; yeni dizin en boş gruba gider ki içindekilere yer kalsın */
static int inode_alloc(vol_t *v, uint32_t dir, int is_dir, uint32_t *ino) {
    uint32_t first = (dir - 1) / v->group_inodes, most = 0;
    for (uint32_t g = 0; is_dir && g < v->groups; g++) {
        const group_t *d = group(v, g);
        if (!d) return -ZX_EIO;
        if (d->free_inodes && d->free_blocks > most) { most = d->free_blocks; first = g; }
    }
    for (uint32_t n = 0; n < v->groups; n++) {
        uint32_t g = (first + n) % v->groups;
        group_t *d = group(v, g);
        if (!d) return -ZX_EIO;
        if (!d->free_inodes) continue;
        uint8_t *map = get(v, d->inode_map, K_DATA);
        if (!map) return -ZX_EIO;
        uint32_t bit = zero_bit(map, 0, v->group_inodes);
        if (bit >= v->group_inodes) continue;
        *ino = g * v->group_inodes + bit + 1;
        if (*ino < v->first_inode) return corrupt(v, "inode bitmap");
        map[bit >> 3] |= (uint8_t)(1u << (bit & 7));
        mark(v, map);
        d->free_inodes--;
        if (is_dir) d->dirs++;
        mark(v, d);
        if (v->free_inodes) v->free_inodes--;
        v->counts_dirty = 1;
        return 0;
    }
    return -ZX_ENOSPC;
}

static int inode_free(vol_t *v, uint32_t ino, int is_dir) {
    uint32_t g = (ino - 1) / v->group_inodes, bit = (ino - 1) % v->group_inodes;
    group_t *d = group(v, g);
    uint8_t *map = d ? get(v, d->inode_map, K_DATA) : NULL;
    if (!map) return -ZX_EIO;
    if (ino < v->first_inode || !(map[bit >> 3] & (1u << (bit & 7)))) return corrupt(v, "inode bitmap");
    map[bit >> 3] &= (uint8_t)~(1u << (bit & 7));
    mark(v, map);
    d->free_inodes++;
    if (is_dir && d->dirs) d->dirs--;
    mark(v, d);
    v->free_inodes++;
    v->counts_dirty = 1;
    return 0;
}

static int is_fast_link(const vol_t *v, const file_t *f) {
    return type_of(f) == ZX_S_IFLNK && f->in.sectors == (f->in.xattr ? v->per_block : 0);
}

/* Genişletilmiş öznitelik bloğunu birkaç inode paylaşabilir */
static int xattr_drop(vol_t *v, file_t *f) {
    uint32_t b = f->in.xattr, *p;
    if (!b) return 0;
    f->in.xattr = 0;
    if (!block_ok(v, b) || !(p = get(v, b, K_DATA)) || p[0] != XATTR_MAGIC || !p[1]) return corrupt(v, "extended attributes");
    if (p[1] == 1) return block_free(v, f, b);
    p[1]--;
    mark(v, p);
    return 0;
}

/* Adı ve açık fd'si kalmayan dosyayı diskten siler */
static int destroy(vol_t *v, file_t *f) {
    int fast = is_fast_link(v, f), blocks = type_of(f) == ZX_S_IFREG || type_of(f) == ZX_S_IFDIR || (type_of(f) == ZX_S_IFLNK && !fast);
    if (f->orphan) { f->orphan = 0; v->orphans--; }
    f->in_use = 0;
    int r = xattr_drop(v, f);
    if (r == 0 && blocks) r = free_from(v, f, 0);
    if (r < 0) return r;
    f->in.size = f->in.size_high = 0;
    f->in.dtime = now();
    if ((r = inode_write(v, f)) < 0) return r;
    return inode_free(v, f->ino, type_of(f) == ZX_S_IFDIR);
}

/* Açıkken silinip sonra kapanan dosyalar; kapanış kesmeler kapalı gelir ve diske dokunamaz */
static void reap(vol_t *v, int all) {
    if (v->orphans && !v->read_only) FOR_FILES(v, f) if (f->orphan && (all || !f->open_count)) destroy(v, f);
}

/* ── Düğümler ───────────────────────────────────────────────────────────── */

static vfs_node_ops_t g_file_ops, g_dir_ops, g_link_ops, g_other_ops;

static void touch(vol_t *v, file_t *f) {
    f->last_used = ++v->clock;
    f->stamp     = vfs_node_stamp();
}

static file_t *file_slot(vol_t *v) {
    file_t *idle = NULL;
    uint32_t count = 0, oldest = task_oldest_lookup();
    FOR_FILES(v, f) {
        if (f->open_count || f->orphan || vfs_node_held(f->stamp, oldest)) continue;
        if (!f->in_use) return f;
        count++;
        if (!idle || f->last_used < idle->last_used) idle = f;
    }
    if (count >= IDLE_MIN) return idle;
    if (v->chunks < CHUNKS && (v->chunk[v->chunks] = kzalloc(CHUNK * sizeof(file_t)))) return &v->chunk[v->chunks++][0];
    if (!idle) kwarn("ext2", "%s: too many open files", v->path);
    return idle;
}

/* f->in'e göre VFS düğümünü kurar */
static void node_fill(vol_t *v, file_t *f, uint32_t ino, const char *name) {
    vfs_node_t *n = &f->node;
    uint32_t i = 0;
    f->vol        = v;
    f->ino        = ino;
    f->in_use     = 1;
    touch(v, f);
    f->goal       = f->list_index = f->list_at = 0;
    for (; i < VFS_MAX_NAME_LEN - 1 && name[i]; i++) n->name[i] = name[i];
    n->name[i]     = '\0';
    n->inode       = ino;
    n->length      = f->in.size_high || f->in.size > ZX_FILE_MAX ? ZX_FILE_MAX : f->in.size;
    n->device_data = f;
    switch (type_of(f)) {
        case ZX_S_IFREG: n->flags = VFS_FILE | VFS_KEEPS; n->ops = &g_file_ops;  break;
        case ZX_S_IFDIR: n->flags = VFS_DIRECTORY;  n->ops = &g_dir_ops;   n->length = 0; break;
        case ZX_S_IFLNK: n->flags = VFS_SYMLINK;    n->ops = &g_link_ops;  break;
        default:         n->flags = VFS_CHARDEVICE; n->ops = &g_other_ops; break;    /* /dev girdileri: yalnızca görünür */
    }
}

static file_t *file_get(vol_t *v, uint32_t ino, const char *name) {
    FOR_FILES(v, f) if (f->in_use && f->ino == ino) { touch(v, f); return f; }
    if (ino != ROOT_INO && (ino < v->first_inode || ino > v->inodes)) { corrupt(v, "inode number out of range"); return NULL; }
    inode_t *in = inode_at(v, ino);
    file_t *f = in ? file_slot(v) : NULL;
    if (!f) return NULL;
    if (!in->links || !in->mode) { corrupt(v, "name of a deleted file"); return NULL; }
    f->in_use = 0;
    kmemcpy(&f->in, in, sizeof(f->in));
    if (type_of(f) == ZX_S_IFDIR && ((f->in.size & (v->bs - 1)) || f->in.size > ZX_FILE_MAX)) { corrupt(v, "directory size"); return NULL; }
    node_fill(v, f, ino, name);
    return f;
}

/* ── Dosya okuma / yazma ────────────────────────────────────────────────── */

/* n. bloktan başlayarak diskte bitişik olanlar (en çok want); delikte tek blok */
static int map_run(vol_t *v, file_t *f, uint32_t n, uint32_t want, uint32_t *b, uint32_t *have, int *fresh) {
    int r = map_block(v, f, n, b, fresh), more;
    uint32_t next;
    *have = 1;
    while (r == 0 && *b && *have < want && map_block(v, f, n + *have, &next, fresh ? &more : NULL) == 0 && next == *b + *have) ++*have;
    return r;
}

static int32_t read_nl(vol_t *v, file_t *f, uint32_t at, uint32_t size, uint8_t *out) {
    uint32_t done = 0;
    if (at >= f->node.length) return 0;
    if (size > f->node.length - at) size = f->node.length - at;
    while (done < size) {
        uint32_t pos = at + done, in = pos & (v->bs - 1), left = size - done, n = v->bs - in, b, have;
        int whole = !in && left >= v->bs, r = map_run(v, f, pos >> v->shift, whole ? left >> v->shift : 1, &b, &have, NULL);
        if (n > left) n = left;
        const uint8_t *p = NULL;
        if (r == 0 && b && whole) {
            if (have > BLK_MAX / v->per_block) have = BLK_MAX / v->per_block;
            bypass(v, b, have, 0);
            n = have << v->shift;
            r = blk_read(v->dev, v->start + b * v->per_block, have * v->per_block, out + done) != 0 ? -ZX_EIO : 0;
        } else if (r == 0 && b && !(p = get(v, b, K_DATA))) r = -ZX_EIO;
        if (r < 0) return done ? (int32_t)done : r;
        if (!b) kmemset(out + done, 0, n);
        else if (p) kmemcpy(out + done, p + in, n);
        done += n;
    }
    return (int32_t)done;
}

static int32_t write_nl(vol_t *v, file_t *f, uint32_t at, uint32_t size, const uint8_t *src) {
    uint32_t done = 0;
    int r = 0;
    if (f->in.size_high || f->in.size > ZX_FILE_MAX || at > ZX_FILE_MAX || size > ZX_FILE_MAX - at) return -ZX_EFBIG;
    while (done < size) {
        uint32_t pos = at + done, in = pos & (v->bs - 1), left = size - done, n = v->bs - in, b, have;
        int whole = !in && left >= v->bs, fresh;
        uint32_t want = whole ? left >> v->shift : 1, most = BLK_MAX / v->per_block;
        if ((r = map_run(v, f, pos >> v->shift, want < most ? want : most, &b, &have, &fresh)) < 0) break;
        if (n > left) n = left;
        if (whole) {
            bypass(v, b, have, 1);
            n = have << v->shift;
            if (blk_write(v->dev, v->start + b * v->per_block, have * v->per_block, src + done) != 0) { r = -ZX_EIO; break; }
        } else {
            uint8_t *p = fresh ? get_zero(v, b, K_DATA) : get(v, b, K_DATA);
            if (!p) { r = -ZX_EIO; break; }
            kmemcpy(p + in, src + done, n);
            mark(v, p);
        }
        done += n;
        if (at + done > f->in.size) f->in.size = at + done;
    }
    if (type_of(f) == ZX_S_IFREG) f->node.length = f->in.size;
    f->in.mtime = f->in.ctime = now();
    if (inode_write(v, f) < 0) r = -ZX_EIO;                      /* yer bitse de ayrılan bloklar kayda geçmeli */
    return done ? (int32_t)done : r;
}

/* Kısalan dosyanın son bloğunda artık kalmaz: sonradan uzayınca eski veri görünmesin */
static int truncate_nl(vol_t *v, file_t *f, uint32_t size) {
    if (f->in.size_high || size > ZX_FILE_MAX) return -ZX_EFBIG;
    uint32_t old = f->in.size, in = size & (v->bs - 1), b;
    int r = 0;
    f->in.size = f->node.length = size;
    if (size < old) {
        r = free_from(v, f, (size >> v->shift) + (in != 0));
        if (r == 0 && in && (r = map_block(v, f, size >> v->shift, &b, NULL)) == 0 && b) {
            uint8_t *p = get(v, b, K_DATA);
            if (p) { kmemset(p + in, 0, v->bs - in); mark(v, p); } else r = -ZX_EIO;
        }
    }
    f->in.mtime = f->in.ctime = now();
    return inode_write(v, f) < 0 ? -ZX_EIO : r;
}

/* ── Dizinler ───────────────────────────────────────────────────────────── */

typedef struct { uint32_t block, off, prev, ino; } place_t;       /* prev: aynı bloktaki önceki girdi | NONE */

static uint32_t entry_size(uint32_t name_len) { return (8 + name_len + 3) & ~3u; }

/* at'teki girdi: 1 | 0 (dizin bitti) | -EIO. Sonraki girdi at + (*e)->len'dedir */
static int dir_entry(vol_t *v, file_t *dir, uint32_t at, entry_t **e, uint32_t *block) {
    uint32_t off = at & (v->bs - 1), b;
    if (type_of(dir) != ZX_S_IFDIR) return -ZX_ENOTDIR;
    if (at >= dir->in.size) return 0;
    if (at && !(at & 0xFFFF)) breathe();
    int r = map_block(v, dir, at >> v->shift, &b, NULL);
    if (r < 0) return r;
    if (!b) return corrupt(v, "hole in a directory");
    uint8_t *p = get(v, b, K_DIR);
    if (!p) return -ZX_EIO;
    *e = (entry_t *)(p + off);
    *block = b;
    if (v->bs - off < 12 || (*e)->len < entry_size((*e)->name_len) || (*e)->len < 12 || ((*e)->len & 3) || (*e)->len > v->bs - off ||
        ((*e)->ino && !(*e)->name_len) || (*e)->ino > v->inodes) {
        kerr("ext2", "directory %u, offset %u of %u, block %u: inode %u, length %u, name length %u", dir->ino, at, dir->in.size, b, (*e)->ino, (*e)->len, (*e)->name_len);
        return corrupt(v, "directory entry");
    }
    return 1;
}

static int name_is(const entry_t *e, const char *name) { return kstrlen(name) == e->name_len && !kstrncmp(e->name, name, e->name_len); }

static int is_dots(const char *n) { return n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2])); }

/* 1: bulundu, 0: yok, -EIO */
static int dir_find(vol_t *v, file_t *dir, const char *name, place_t *p) {
    entry_t *e;
    int r;
    p->prev = NONE;
    for (uint32_t at = 0; (r = dir_entry(v, dir, at, &e, &p->block)) == 1; at += e->len) {
        p->off = at & (v->bs - 1);
        if (!p->off) p->prev = NONE;
        if (e->ino && name_is(e, name)) { p->ino = e->ino; return 1; }
        p->prev = p->off;
    }
    return r;
}

static int dir_changed(vol_t *v, file_t *dir) {
    dir->in.flags &= ~FL_INDEX;
    dir->in.mtime = dir->in.ctime = now();
    dir->list_index = dir->list_at = 0;
    return inode_write(v, dir);
}

static void entry_set(vol_t *v, entry_t *e, const char *name, const file_t *f) {
    static const uint8_t TYPE[16] = { [1] = 5, [2] = 3, [4] = 2, [6] = 4, [8] = 1, [10] = 7, [12] = 6 };    /* mode >> 12 → girdi türü */
    e->ino      = f->ino;
    e->name_len = (uint8_t)kstrlen(name);
    e->type     = v->typed ? TYPE[f->in.mode >> 12] : 0;
    kmemcpy(e->name, name, e->name_len);
}

static int dir_add(vol_t *v, file_t *dir, const char *name, const file_t *f) {
    uint32_t need = entry_size((uint32_t)kstrlen(name)), at = 0, b;
    entry_t *e;
    int r, fresh;
    for (; (r = dir_entry(v, dir, at, &e, &b)) == 1; at += e->len) {
        uint32_t used = e->ino ? entry_size(e->name_len) : 0;
        if (e->len - used < need) continue;
        if (used) {                      /* girdinin sonundaki boşluk ikiye bölünür */
            entry_t *next = (entry_t *)((uint8_t *)e + used);
            next->len = (uint16_t)(e->len - used);
            e->len = (uint16_t)used;
            e = next;
        }
        entry_set(v, e, name, f);
        mark(v, e);
        return dir_changed(v, dir);
    }
    if (r < 0) return r;
    if (dir->in.size > ZX_FILE_MAX - v->bs) return -ZX_ENOSPC;
    if ((r = map_block(v, dir, dir->in.size >> v->shift, &b, &fresh)) < 0) return r;
    e = get_zero(v, b, K_DIR);
    e->len = (uint16_t)v->bs;
    entry_set(v, e, name, f);
    dir->in.size += v->bs;
    return dir_changed(v, dir);
}

static entry_t *place_entry(vol_t *v, const place_t *p, uint32_t off) {
    uint8_t *d = get(v, p->block, K_DIR);
    return d ? (entry_t *)(d + off) : NULL;
}

static int dir_del(vol_t *v, file_t *dir, const place_t *p) {
    entry_t *e = place_entry(v, p, p->off);
    if (!e) return -ZX_EIO;
    if (p->prev == NONE) e->ino = 0;
    else {
        entry_t *prev = place_entry(v, p, p->prev);
        prev->len = (uint16_t)(prev->len + e->len);
    }
    mark(v, e);
    return dir_changed(v, dir);
}

/* Girdi, yerinde, başka bir dosyayı gösterir */
static int dir_point(vol_t *v, file_t *dir, const char *name, const place_t *p, const file_t *f) {
    entry_t *e = place_entry(v, p, p->off);
    if (!e) return -ZX_EIO;
    entry_set(v, e, name, f);
    mark(v, e);
    return dir_changed(v, dir);
}

/* 1: boş, 0: dolu, -EIO */
static int dir_is_empty(vol_t *v, file_t *dir) {
    entry_t *e;
    uint32_t b;
    int r;
    for (uint32_t at = 0; (r = dir_entry(v, dir, at, &e, &b)) == 1; at += e->len)
        if (e->ino && !name_is(e, ".") && !name_is(e, "..")) return 0;
    return r < 0 ? r : 1;
}

/* ── Oluşturma, silme, taşıma ───────────────────────────────────────────── */

static int check_name(const char *name) {
    uint32_t n = 0;
    for (; name[n]; n++) if (name[n] == '/') return -ZX_EINVAL;
    return !n || is_dots(name) ? -ZX_EINVAL : n >= VFS_MAX_NAME_LEN ? -ZX_ENAMETOOLONG : 0;
}

/* Yazan her işlem bununla başlar */
static int begin(vol_t *v) {
    if (v->read_only) return -ZX_EROFS;
    if (v->clean && set_clean(v, 0) < 0) return -ZX_EIO;
    reap(v, 0);
    return 0;
}

/* Bir adı eksildi; sonuncusuysa dosya silinir ya da son kapanışı bekler */
static int unlinked(vol_t *v, file_t *f) {
    f->in.links = type_of(f) == ZX_S_IFDIR ? 0 : f->in.links - 1;
    f->in.ctime = now();
    if (f->in.links || f->open_count) {
        if (!f->in.links && !f->orphan) { f->orphan = 1; v->orphans++; }
        return inode_write(v, f);
    }
    return destroy(v, f);
}

static int make_nl(vol_t *v, file_t *dir, const char *name, uint32_t mode, const char *target) {
    place_t p;
    uint32_t ino, len = target ? (uint32_t)kstrlen(target) : 0;
    int is_dir = (mode & ZX_S_IFMT) == ZX_S_IFDIR, r = check_name(name);
    if (r < 0) return r;
    if (!dir->in.links) return -ZX_ENOENT;                       /* klasörün kendisi silinmiş */
    if (target && (!len || len > v->bs)) return len ? -ZX_ENAMETOOLONG : -ZX_ENOENT;
    if (is_dir && dir->in.links >= MAX_LINKS) return -ZX_EMLINK;
    if ((r = dir_find(v, dir, name, &p)) != 0) return r < 0 ? r : -ZX_EEXIST;
    file_t *f = file_slot(v);
    if (!f) return -ZX_ENFILE;
    if ((r = inode_alloc(v, dir->ino, is_dir, &ino)) < 0) return r;
    inode_t *raw = inode_at(v, ino);
    if (!raw) return -ZX_EIO;
    kmemset(raw, 0, v->inode_size);
    kmemset(&f->in, 0, sizeof(f->in));
    f->in.mode  = (uint16_t)mode;
    f->in.links = is_dir ? 2 : 1;
    f->in.atime = f->in.ctime = f->in.mtime = now();
    f->in.generation = f->in.ctime ^ ino * 2654435761u;
    node_fill(v, f, ino, name);

    if (is_dir) {
        uint32_t b;
        int fresh;
        if ((r = map_block(v, f, 0, &b, &fresh)) == 0) {
            entry_t *e = get_zero(v, b, K_DIR);
            entry_set(v, e, ".", f);
            e->len = 12;
            e = (entry_t *)((uint8_t *)e + 12);
            entry_set(v, e, "..", dir);
            e->len = (uint16_t)(v->bs - 12);
            f->in.size = v->bs;
        }
    } else if (len && len < FAST_LINK) {
        kmemcpy(f->in.block, target, len);
        f->in.size = f->node.length = len;
    } else if (len) {
        int32_t n = write_nl(v, f, 0, len, (const uint8_t *)target);
        f->node.length = f->in.size;
        r = n == (int32_t)len ? 0 : n < 0 ? n : -ZX_ENOSPC;
    }
    if (r == 0) r = inode_write(v, f);
    if (r == 0) r = dir_add(v, dir, name, f);
    if (r < 0) { f->in.links = 0; destroy(v, f); return r; }
    if (!is_dir) return 0;
    dir->in.links++;
    return inode_write(v, dir);
}

static int remove_nl(vol_t *v, file_t *dir, const char *name, int want_dir) {
    place_t p;
    if (is_dots(name)) return -ZX_EINVAL;
    int r = dir_find(v, dir, name, &p);
    if (r <= 0) return r < 0 ? r : -ZX_ENOENT;
    file_t *f = file_get(v, p.ino, name);
    if (!f) return -ZX_EIO;
    int is_dir = type_of(f) == ZX_S_IFDIR;
    if (is_dir != want_dir) return is_dir ? -ZX_EISDIR : -ZX_ENOTDIR;
    if (is_dir && (f == dir || f->ino == ROOT_INO)) return corrupt(v, "directory loop");
    if (is_dir && (r = dir_is_empty(v, f)) <= 0) return r < 0 ? r : -ZX_ENOTEMPTY;
    if (is_dir && dir->in.links > 2) dir->in.links--;
    if ((r = dir_del(v, dir, &p)) < 0) return r;
    return unlinked(v, f);
}

/* Var olan hedefin girdisi yerinde değişir: ad hiçbir an boşta kalmaz */
static int rename_nl(vol_t *v, file_t *od, const char *on, file_t *nd, const char *nn) {
    place_t from, to, up;
    int r = check_name(nn);
    if (r < 0 || is_dots(on)) return r < 0 ? r : -ZX_EINVAL;
    if (!nd->in.links) return -ZX_ENOENT;
    if ((r = dir_find(v, od, on, &from)) <= 0) return r < 0 ? r : -ZX_ENOENT;
    file_t *f = file_get(v, from.ino, on), *old = NULL;
    if (!f) return -ZX_EIO;
    int is_dir = type_of(f) == ZX_S_IFDIR, moved = is_dir && od != nd;
    if ((r = dir_find(v, nd, nn, &to)) < 0) return r;
    if (r) {
        if (to.ino == from.ino) return 0;                        /* aynı dosyanın iki adı */
        if (!(old = file_get(v, to.ino, nn))) return -ZX_EIO;
        int old_dir = type_of(old) == ZX_S_IFDIR;
        if (is_dir != old_dir) return is_dir ? -ZX_ENOTDIR : -ZX_EISDIR;
        if (old_dir && (r = dir_is_empty(v, old)) <= 0) return r < 0 ? r : -ZX_ENOTEMPTY;
    }
    for (uint32_t c = nd->ino, n = 0; moved && c != ROOT_INO; n++) {     /* dizin kendi altına taşınamaz */
        if (c == f->ino) return -ZX_EINVAL;
        file_t *d = n < 256 ? file_get(v, c, "") : NULL;
        if (!d && n < 256) return -ZX_EIO;
        if (!d || (r = dir_find(v, d, "..", &up)) == 0) return corrupt(v, "directory loop");
        if (r < 0) return r;
        c = up.ino;
    }
    if (moved && !old && nd->in.links >= MAX_LINKS) return -ZX_EMLINK;

    if ((r = old ? dir_point(v, nd, nn, &to, f) : dir_add(v, nd, nn, f)) < 0) return r;
    if (moved) {
        if (dir_find(v, f, "..", &up) != 1) return corrupt(v, "directory without '..'");
        if ((r = dir_point(v, f, "..", &up, nd)) < 0) return r;
        nd->in.links++;
        if (od->in.links > 2) od->in.links--;
    }
    if (old && is_dir && nd->in.links > 2) nd->in.links--;
    if (inode_write(v, nd) < 0 || dir_find(v, od, on, &from) != 1) return -ZX_EIO;       /* ekleme girdinin yerini değiştirmiş olabilir */
    if ((r = dir_del(v, od, &from)) < 0) return r;
    f->in.ctime = now();
    if ((r = inode_write(v, f)) < 0) return r;
    return old ? unlinked(v, old) : 0;
}

static int link_nl(vol_t *v, file_t *dir, const char *name, file_t *f) {
    place_t p;
    int r = check_name(name);
    if (r < 0) return r;
    if (type_of(f) == ZX_S_IFDIR) return -ZX_EPERM;
    if (!dir->in.links || !f->in.links) return -ZX_ENOENT;
    if (f->in.links >= MAX_LINKS) return -ZX_EMLINK;
    if ((r = dir_find(v, dir, name, &p)) != 0) return r < 0 ? r : -ZX_EEXIST;
    f->in.links++;
    f->in.ctime = now();
    if ((r = inode_write(v, f)) == 0 && (r = dir_add(v, dir, name, f)) == 0) return 0;
    f->in.links--;
    inode_write(v, f);
    return r;
}

/* ── VFS giriş noktaları (hepsi kilitli) ────────────────────────────────── */

/* Düğümün birimini kilitler. NULL: disk çıkarılmış ya da yeniden bağlanmış */
static vol_t *enter(vfs_node_t *node) {
    file_t *f = node->device_data;
    vol_t *v = f->vol;
    lock(v);
    if (v->mounted && !v->dev->gone && f->in_use) { touch(v, f); return v; }
    unlock(v);
    return NULL;
}

/* Ertelenmiş bir yazma bu arada başarısız olduysa işlem de hatalı sayılır */
static int leave(vol_t *v, int r) {
    if (v->failed) { v->failed = 0; r = -ZX_EIO; }
    unlock(v);
    return r;
}

#define FILE_OF(node) ((file_t *)(node)->device_data)

/* Değiştiren işlem: kilit, begin, işlem, kilidi bırak */
#define CHANGE(node, call) \
    vol_t *v = enter(node); \
    if (!v) return -ZX_EIO; \
    int r = begin(v); \
    if (r == 0) r = (call); \
    return leave(v, r)

static vfs_node_t *op_finddir(vfs_node_t *node, const char *name) {
    place_t p;
    vol_t *v = enter(node);
    if (!v) { vfs_set_lookup_error(-ZX_EIO); return NULL; }
    int r = dir_find(v, FILE_OF(node), name, &p);
    file_t *f = r == 1 ? file_get(v, p.ino, name) : NULL;
    if (r < 0 || (r == 1 && !f)) vfs_set_lookup_error(r < 0 ? r : -ZX_EIO);
    unlock(v);
    return f ? &f->node : NULL;
}

/* VFS'e sığmayan (127 bayttan uzun) adlar listelenmez */
static struct dirent *op_readdir(vfs_node_t *node, uint32_t index) {
    static struct dirent de;
    vol_t *v = enter(node);
    if (!v) return NULL;
    file_t *dir = FILE_OF(node);
    entry_t *e;
    struct dirent *out = NULL;
    uint32_t i = 0, at = 0, b;
    if (index >= dir->list_index) { i = dir->list_index; at = dir->list_at; }
    for (; !out && dir_entry(v, dir, at, &e, &b) == 1; at += e->len) {
        if (!e->ino || e->name_len >= VFS_MAX_NAME_LEN || i++ != index) continue;
        for (uint32_t k = 0; k < e->name_len; k++) de.name[k] = e->name[k] == '/' || !e->name[k] ? '?' : e->name[k];
        de.name[e->name_len] = '\0';
        de.ino = e->ino;
        out = &de;
    }
    if (out) { dir->list_index = i; dir->list_at = at; }
    unlock(v);
    return out;
}

static int32_t op_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    vol_t *v = enter(node);
    if (!v) return -ZX_EIO;
    int32_t r = read_nl(v, FILE_OF(node), offset, size, buffer);
    unlock(v);
    return r;
}

static int32_t op_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    if (!size) return 0;
    CHANGE(node, write_nl(v, FILE_OF(node), offset, size, buffer));
}

static int op_sync(vfs_node_t *node) {
    vol_t *v = enter(node);
    if (!v) return -ZX_EIO;
    int r = vol_sync(v);
    if (v->lost) r = -ZX_EIO;
    unlock(v);
    return r;
}

static int op_truncate(vfs_node_t *node, uint32_t size) { CHANGE(node, truncate_nl(v, FILE_OF(node), size)); }
static int op_create(vfs_node_t *dir, const char *name) { CHANGE(dir, make_nl(v, FILE_OF(dir), name, ZX_S_IFREG | 0644, NULL)); }
static int op_mkdir(vfs_node_t *dir, const char *name)  { CHANGE(dir, make_nl(v, FILE_OF(dir), name, ZX_S_IFDIR | 0755, NULL)); }
static int op_unlink(vfs_node_t *dir, const char *name) { CHANGE(dir, remove_nl(v, FILE_OF(dir), name, 0)); }
static int op_rmdir(vfs_node_t *dir, const char *name)  { CHANGE(dir, remove_nl(v, FILE_OF(dir), name, 1)); }

static int op_symlink(vfs_node_t *dir, const char *name, const char *target) {
    CHANGE(dir, make_nl(v, FILE_OF(dir), name, ZX_S_IFLNK | 0777, target));
}

/* İki düğüm aynı, hâlâ bağlı birimde mi? */
static int same_volume(const vol_t *v, const vfs_node_t *n) { return FILE_OF(n)->vol != v ? -ZX_EXDEV : FILE_OF(n)->in_use ? 0 : -ZX_EIO; }

static int op_rename(vfs_node_t *od, const char *on, vfs_node_t *nd, const char *nn) {
    CHANGE(od, (r = same_volume(v, nd)) < 0 ? r : rename_nl(v, FILE_OF(od), on, FILE_OF(nd), nn));
}

static int op_link(vfs_node_t *dir, const char *name, vfs_node_t *target) {
    CHANGE(dir, (r = same_volume(v, target)) < 0 ? r : link_nl(v, FILE_OF(dir), name, FILE_OF(target)));
}

static int32_t op_readlink(vfs_node_t *node, char *out, uint32_t size) {
    vol_t *v = enter(node);
    if (!v) return -ZX_EIO;
    file_t *f = FILE_OF(node);
    int32_t r;
    if (!is_fast_link(v, f)) r = f->in.size > v->bs ? corrupt(v, "symbolic link") : read_nl(v, f, 0, size, (uint8_t *)out);
    else if (f->in.size >= FAST_LINK) r = corrupt(v, "symbolic link");
    else {
        r = (int32_t)(f->in.size < size ? f->in.size : size);
        kmemcpy(out, f->in.block, (uint32_t)r);
    }
    unlock(v);
    return r;
}

static int op_getattr(vfs_node_t *node, vfs_attr_t *a) {
    vol_t *v = enter(node);
    if (!v) return -ZX_EIO;
    const inode_t *in = &FILE_OF(node)->in;
    *a = (vfs_attr_t){ .mode = in->mode, .uid = in->uid | (uint32_t)in->uid_high << 16, .gid = in->gid | (uint32_t)in->gid_high << 16,
                       .links = in->links, .sectors = in->sectors, .atime = in->atime, .mtime = in->mtime, .ctime = in->ctime };
    unlock(v);
    return 0;
}

static int setattr_nl(vol_t *v, file_t *f, const vfs_attr_t *a, uint32_t what) {
    if (what & VFS_SET_MODE)  f->in.mode = (uint16_t)((f->in.mode & ZX_S_IFMT) | (a->mode & 07777));
    if (what & VFS_SET_UID)   { f->in.uid = (uint16_t)a->uid; f->in.uid_high = (uint16_t)(a->uid >> 16); }
    if (what & VFS_SET_GID)   { f->in.gid = (uint16_t)a->gid; f->in.gid_high = (uint16_t)(a->gid >> 16); }
    if (what & VFS_SET_ATIME) f->in.atime = a->atime;
    if (what & VFS_SET_MTIME) f->in.mtime = a->mtime;
    f->in.ctime = now();
    return inode_write(v, f);
}

static int op_setattr(vfs_node_t *node, const vfs_attr_t *a, uint32_t what) { CHANGE(node, setattr_nl(v, FILE_OF(node), a, what)); }

static void op_open(vfs_node_t *node)  { FILE_OF(node)->open_count++; }

static void op_close(vfs_node_t *node) {
    file_t *f = FILE_OF(node);
    if (f->open_count) f->open_count--;
    if (f->orphan && !f->open_count) f->vol->lazy = 1;           /* flushd siler */
}

#define COMMON .open = op_open, .close = op_close, .sync = op_sync, .getattr = op_getattr, .setattr = op_setattr
static vfs_node_ops_t g_file_ops  = { COMMON, .read = op_read, .write = op_write, .truncate = op_truncate };
static vfs_node_ops_t g_link_ops  = { COMMON, .readlink = op_readlink };
static vfs_node_ops_t g_other_ops = { COMMON };
static vfs_node_ops_t g_dir_ops   = {
    COMMON, .finddir = op_finddir, .readdir = op_readdir, .create = op_create, .mkdir = op_mkdir, .unlink = op_unlink,
    .rmdir = op_rmdir, .rename = op_rename, .symlink = op_symlink, .link = op_link,
};

/* ── Bağlama ────────────────────────────────────────────────────────────── */

static int read_super(vol_t *v) {
    uint8_t raw[1024] __attribute__((aligned(4)));
    const super_t *s = (const super_t *)raw;
    if (v->sectors < 8 || blk_read(v->dev, v->start + 2, 2, raw) != 0) return v->sectors < 8 ? -ZX_EINVAL : -ZX_EIO;
    if (s->magic != 0xEF53 || s->revision != 1 || s->log_block > 2) return -ZX_EINVAL;
    if (s->incompat & ~INCOMPAT_KNOWN) {
        kwarn("ext2", "%s not mounted: unsupported features 0x%x (ext4, or a journal to replay)", v->path, s->incompat & ~INCOMPAT_KNOWN);
        return -ZX_EINVAL;
    }
    v->shift        = 10 + s->log_block;
    v->bs           = 1u << v->shift;
    v->per_block    = v->bs / BLK_SECTOR;
    v->blocks       = s->blocks;
    v->inodes       = s->inodes;
    v->first_block  = s->first_block;
    v->first_inode  = s->first_inode;
    v->inode_size   = s->inode_size;
    v->group_blocks = s->group_blocks;
    v->group_inodes = s->group_inodes;
    v->free_blocks  = s->free_blocks;
    v->free_inodes  = s->free_inodes;
    v->typed        = (s->incompat & INCOMPAT_KNOWN) != 0;
    v->read_only    = (s->ro_compat & ~ROCOMPAT_KNOWN) != 0;
    v->was_clean    = v->clean = s->state == STATE_VALID;
    if (v->first_block != (v->bs == 1024) || v->blocks > v->sectors / v->per_block || v->blocks <= v->first_block + 1 ||
        v->group_blocks < 256 || v->group_blocks > v->bs * 8 || !v->group_inodes || v->group_inodes > v->bs * 8 ||
        v->inode_size < sizeof(inode_t) || v->inode_size > v->bs || (v->inode_size & (v->inode_size - 1)) || v->first_inode < 11) return -ZX_EINVAL;
    v->groups       = (v->blocks - v->first_block + v->group_blocks - 1) / v->group_blocks;
    v->table_blocks = (v->group_inodes * v->inode_size + v->bs - 1) >> v->shift;
    v->first_data   = v->first_block + 1 + (v->groups * sizeof(group_t) + v->bs - 1) / v->bs;
    if (v->inodes / v->groups != v->group_inodes || v->inodes % v->groups || v->first_inode > v->inodes || v->first_data >= v->blocks) return -ZX_EINVAL;
    return 0;
}

int ext2_mount(const char *path, blk_dev_t *dev, uint32_t start, uint32_t sectors) {
    vol_t *v = NULL;
    for (int i = 0; i < MAX_VOLUMES && !v; i++) if (!g_vol[i].mounted && !g_vol[i].owner) v = &g_vol[i];
    if (!v) return -ZX_ENFILE;
    lock(v);
    uint32_t k = 0;
    for (; path[k] && k < sizeof(v->path) - 1; k++) v->path[k] = path[k];
    v->path[k] = '\0';
    v->dev     = dev;
    v->start   = start;
    v->sectors = sectors;
    v->counts_dirty = v->failed = v->lost = v->lazy = 0;
    v->orphans = 0;
    for (uint32_t i = 0; i < BUFS; i++) v->buf[i] = (buf_t){ .block = NONE };
    int r = read_super(v);
    if (r == 0 && !(v->mem = kmalloc(BUFS << v->shift))) r = -ZX_ENOMEM;
    for (uint32_t g = 0; r == 0 && g < v->groups; g++) if (!group(v, g)) r = -ZX_EIO;
    file_t *root = r == 0 ? file_get(v, ROOT_INO, path) : NULL;
    if (r == 0 && (!root || type_of(root) != ZX_S_IFDIR)) r = -ZX_EIO;
    if (r == 0) {
        root->open_count++;              /* bağlı kaldıkça önbellekten atılmaz */
        v->root = &root->node;
        v->mounted = 1;
        if (vfs_register_mount(v->path, v->root) < 0) { root->open_count--; v->mounted = 0; r = -ZX_ENFILE; }
    }
    if (r < 0) {
        FOR_FILES(v, f) f->in_use = 0;
        if (v->mem) kfree(v->mem);
        v->mem = NULL;
        v->dev = NULL;
    }
    unlock(v);
    if (r < 0) return r;
    kinfo("ext2", "%s mounted%s: %u MB, %u B blocks, %u free", v->path, v->read_only ? " read-only" : "", sectors / 2048, v->bs, v->free_blocks);
    if (!v->was_clean) kwarn("ext2", "%s was not closed cleanly: check it with e2fsck", v->path);
    return 0;
}

static vol_t *volume_at(const char *path) {
    for (int i = 0; i < MAX_VOLUMES; i++) if (g_vol[i].mounted && !kstrcmp(g_vol[i].path, path)) return &g_vol[i];
    return NULL;
}

/* Her şeyi indirir; yarım kalan iş yoksa birimi temiz işaretler */
static int settle(vol_t *v, int all) {
    if (v->dev->gone) return -ZX_EIO;
    reap(v, all);
    int r = vol_sync(v);
    if (r == 0 && v->was_clean && !v->clean && !v->orphans && !v->read_only) r = set_clean(v, 1);
    return r;
}

int ext2_unmount(const char *path, int force) {
    vol_t *v = volume_at(path);
    if (!v) return -ZX_EINVAL;
    filemap_forget_idle();
    lock(v);
    int busy = FILE_OF(v->root)->open_count > 1, r = 0;
    FOR_FILES(v, f) busy |= f->open_count && &f->node != v->root;
    if (!v->mounted || (busy && !force)) { unlock(v); return v->mounted ? -ZX_EBUSY : -ZX_EINVAL; }
    if (!force) r = settle(v, 0);
    vfs_unregister_mount(v->root);
    op_close(v->root);
    v->mounted = v->lazy = 0;
    v->orphans = 0;
    FOR_FILES(v, f) f->in_use = f->orphan = 0;
    kfree(v->mem);
    v->mem = NULL;
    v->dev = NULL;
    unlock(v);
    kinfo("ext2", "%s unmounted%s", path, force ? " (device removed)" : "");
    return r;
}

/* Boş geçen ilk saniyede "temiz" işareti de geri konur: o andan sonra kesilen elektrik iz bırakmaz */
void ext2_sync_all(int closing) {
    for (int i = 0; i < MAX_VOLUMES; i++) {
        vol_t *v = &g_vol[i];
        if (!v->mounted || (!closing && !v->lazy && (v->clean || !v->was_clean || v->orphans || v->read_only))) continue;
        int idle = closing || !v->lazy;
        lock(v);
        if (v->mounted && !v->dev->gone) {
            if (!idle) reap(v, 0);
            if ((idle ? settle(v, closing) : vol_sync(v)) < 0) kerr("ext2", "%s: delayed write failed", v->path);
        }
        unlock(v);
    }
}

int ext2_usage(const char *path, ext2_usage_t *out) {
    const vol_t *v = volume_at(path);
    if (!v) return -ZX_EINVAL;
    *out = (ext2_usage_t){ v->bs, v->blocks, v->free_blocks, v->inodes, v->free_inodes, v->read_only };
    return 0;
}

uint32_t ext2_size_mb(const char *path, int *read_only) {
    const vol_t *v = volume_at(path);
    if (v && read_only) *read_only = v->read_only;
    return v ? v->sectors / 2048 : 0;
}
