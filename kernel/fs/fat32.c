/* =============================================================================
 * ZeruX OS — FAT32 dosya sistemi (okuma + yazma)
 * File: kernel/fs/fat32.c
 * =============================================================================
 * Adlar: en çok 127 bayt UTF-8. 8.3'e sığan ve her parçası tek tip harfli adlar
 * ("logo.png", "notes.txt") tek girdide durur; küçük harf bilgisi Windows/Linux'un
 * da okuduğu iki bittedir. Ötekiler ("index.html") uzun ad (LFN) girdileriyle yazılır
 * ve yanlarında bir takma ad taşır (INDEX~1.HTM). Arama harf büyüklüğüne bakmaz (ASCII).
 *
 * Diskten okunamayan ya da bozuk bir FAT girdisi "zincir bitti" sayılmaz: öyle olsaydı
 * yazma yolu zincirin gerisini koparırdı. Bütün işlevler 0 ya da -ZX_Exxx döndürür.
 *
 * Birden çok birim bağlanabilir (/disk/fat0, /disk/usb0...); her birinin kilidi, FAT
 * önbelleği ve düğüm havuzu ayrıdır: yavaş bir USB bellek sistem diskini bekletmez.
 *
 * Ertelenmiş yazma: dosyaya eklenen her parçada FAT ve dizin yeniden yazılmaz (USB bellekte
 * bu, yazmayı yüzlerce kat yavaşlatırdı). Değişiklikler bellekte birikir ve vol_sync ile iner:
 * dosya kapanınca, en geç 1 saniye sonra (klogd), ad/dizin işlemlerinde ve çıkarırken.
 * İniş sırası hep veri, FAT, dizin girdisidir. Arada elektrik kesilirse ya da bellek çekilirse
 * son saniyenin verisi kaybolur, birkaç küme boşa ayrılmış kalabilir; eski dosyalar bozulmaz.
 */

#include "fat32.h"
#include "ext2.h"
#include "vfs.h"
#include "blk.h"
#include "usb.h"
#include "kheap.h"
#include "task.h"
#include "scheduler.h"
#include "klog.h"
#include "events.h"
#include "cpu.h"
#include "wait.h"
#include "rtc.h"
#include "libc.h"
#include "zerux/abi.h"

#define FAT32_MAX_NODES        256
#define FAT32_FREE             0x00000000u
#define FAT32_EOF              0x0FFFFFFFu
#define FAT32_BAD              0xFFFFFFFFu   /* okunamadı ya da geçersiz */
#define IS_CLUSTER(v, c)       ((c) >= 2 && (c) < (v)->clusters + 2)

#define DIR_SLOTS_MAX  65536u                /* FAT32 sınırı: dizin en çok 2 MB */
#define HINTS          8                     /* yoldaki her klasör bir yer kullanır */
#define LFN_UNITS      13                    /* bir uzun ad girdisindeki UTF-16 birimi */
#define LFN_MAX        10                    /* 127 bayt UTF-8 en çok 127 birimdir */
#define NT_LOWER_BASE  0x08
#define NT_LOWER_EXT   0x10

struct vol;

typedef struct {
    struct vol *vol;
    char     name[VFS_MAX_NAME_LEN];
    uint32_t first_cluster;
    uint32_t size;
    uint32_t entry_dir_cluster;
    uint8_t  changed;            /* boyu ya da ilk cluster'ı dizinde henüz güncel değil */
    uint8_t  in_use;      /* Slot geçerli bir dizin girişine bağlı mı */
    uint32_t open_count;  /* Açık FD sayısı — slot ancak 0 iken yeniden kullanılır */
    uint32_t pos_index;   /* Son okunan cluster'ın dosyadaki sırası... */
    uint32_t pos_cluster; /* ...ve numarası (0 = bilinmiyor): sıralı okuma zinciri baştan yürümez */
    uint32_t stamp;       /* vfs_node_stamp(): onu bulan çağrı sürerken slot başkasına verilmez */
    uint32_t last_used;   /* Son erişim sırası: havuz dolunca en eski kapalı slot geri alınır */
} fat32_real_file_t;

typedef struct {
    uint32_t cluster, slot;              /* slot: sıradaki 32 baytlık girdinin dizindeki sırası */
    uint8_t  buf[512];
} dir_cur_t;

/* Bulunan dosya: uzun ad girdileri + kısa ad girdisi */
typedef struct {
    fat32_dir_entry_t e;
    char     name[VFS_MAX_NAME_LEN];
    uint32_t slot, count;                /* ilk girdinin sırası, girdi sayısı */
} dir_item_t;

/* Son aramanın kaldığı yer. Klasör listelemek her dosya için bir readdir ve bir stat demektir;
 * hepsi baştan başlasaydı süre dosya sayısının karesiyle büyürdü. */
typedef struct {
    uint8_t   valid, by_name;            /* adla arama ile sırayla okuma ayrı yer tutar */
    uint32_t  used;
    uint32_t  dir, index;                /* index: imleçteki girdinin sırası (yalnızca sırayla okurken) */
    dir_cur_t cur;
    dir_item_t last;                     /* son bulunan: aynı ad yeniden sorulunca diske gidilmez */
} dir_hint_t;

typedef struct vol {
    uint8_t      mounted;
    blk_dev_t   *dev;
    char         path[16];               /* bağlandığı yer */
    fat32_bpb_t  bpb;
    uint32_t     fat_lba, data_lba, clusters;
    uint32_t     alloc_from;             /* boş küme aramasının başladığı yer */

    uint8_t      fat[512] __attribute__((aligned(4)));   /* son kullanılan FAT sektörü (128 küme) */
    uint32_t     fat_at;                 /* onun LBA'sı, 0 = boş */
    uint8_t      fat_dirty;              /* diske yazılmayı bekliyor */
    uint8_t      sec[512];               /* yarısı yazılmış son dosya sektörü */
    uint32_t     sec_at;                 /* onun LBA'sı, 0 = boş */
    uint8_t      sec_dirty;
    volatile uint8_t lazy;               /* vol_sync bekleyen bir şey var */
    uint32_t     fsinfo;                 /* FSInfo sektörü; ilk değişiklikte sıfırlanır, sonra 0 */
    dir_hint_t   hint[HINTS];            /* dizine yazılınca hepsi geçersiz */
    uint8_t      fat_failed;             /* yazılamadı: işlem hata döndürmeli */

    /* Yeniden girilebilir kilit: bütün VFS giriş noktaları alır; başka görevler uyuyarak bekler */
    task_t * volatile owner;
    volatile uint32_t depth;
    wait_queue_head_t waiters;

    vfs_node_t        root;
    fat32_real_file_t root_file;
    fat32_real_file_t files[FAT32_MAX_NODES];
    vfs_node_t        nodes[FAT32_MAX_NODES];
    uint32_t          node_count, use_clock;
} vol_t;

#define MAX_VOLUMES 4
static vol_t g_vol[MAX_VOLUMES];         /* 0: sistem diski. Bellek geri verilmez: açık fd'ler düğümleri gösterir */

static uint32_t cluster_bytes(const vol_t *v) { return v->bpb.sectors_per_cluster * 512u; }

/* ── Kilit ──────────────────────────────────────────────────────────────── */

static int vol_sync(vol_t *v);

static void fat_lock(vol_t *v) {
    task_t *me = task_get_current();
    for (;;) {
        uint32_t fl = irq_save();
        if (v->owner == 0 || v->owner == me) {
            v->owner = me;
            v->depth++;
            irq_restore(fl);
            return;
        }
        wait_event_timeout(&v->waiters, 1000);     /* süre yalnızca güvencedir */
        irq_restore(fl);
    }
}

static void fat_unlock(vol_t *v) {
    uint32_t fl = irq_save();
    int waited = 0;
    if (v->depth > 0 && --v->depth == 0) {
        waited = v->waiters.head != NULL;
        v->owner = 0;
        wake_up(&v->waiters);
    }
    irq_restore(fl);
    if (waited) schedule();      /* art arda işlem yapan görev kilidi hemen geri alırsa bekleyene hiç sıra gelmez */
}

/* Düğümün birimini kilitler. NULL: bellek çıkarılmış ya da dosya silinmiş */
static vol_t *enter(vfs_node_t *node) {
    fat32_real_file_t *f = node ? (fat32_real_file_t *)node->device_data : NULL;
    if (!f) return NULL;
    vol_t *v = f->vol;
    fat_lock(v);
    if (v->mounted && !v->dev->gone && f->in_use) return v;
    fat_unlock(v);
    return NULL;
}

/* Ad ve dizin işlemi bitti: her şey diske iner */
static int leave(vol_t *v, int r) {
    int s = v->depth == 1 ? vol_sync(v) : 0;
    fat_unlock(v);
    return s < 0 && r >= 0 ? s : r;
}

int fat32_lock_held_by(const task_t *t) {
    for (int i = 0; t && i < MAX_VOLUMES; i++) if (g_vol[i].owner == t) return 1;
    return ext2_lock_held_by(t);
}

/* Çöken (oops) ya da öldürülen görev kilit tutuyorsa serbest bırak */
void fat32_release_locks_of(task_t *t) {
    uint32_t fl = irq_save();
    for (int i = 0; t && i < MAX_VOLUMES; i++) {
        vol_t *v = &g_vol[i];
        if (v->owner != t) continue;
        v->owner = 0;
        v->depth = 0;
        wake_up_all(&v->waiters);
    }
    ext2_release_locks_of(t);
    blk_release_locks_of(t);
    usb_release_locks_of(t);                             /* aynı görev altta USB aktarımında olabilir */
    irq_restore(fl);
}

/* ── Metin ──────────────────────────────────────────────────────────────── */

static char to_upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static int name_eq(const char *a, const char *b) {
    while (*a && to_upper(*a) == to_upper(*b)) { a++; b++; }
    return *a == *b;                         /* ikisi de '\0' */
}

static void name_copy(char *dst, const char *src) {
    uint32_t i = 0;
    for (; i < VFS_MAX_NAME_LEN - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static int is_dots(const char *n) { return n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2])); }

/* UTF-8 -> UTF-16. Birim sayısı; geçersiz bayt dizisi ya da sığmayan ad için -1 */
static int utf8_to_units(const char *s, uint16_t *u, int cap) {
    int n = 0;
    while (*s) {
        uint8_t b = (uint8_t)*s++;
        uint32_t cp = b;
        int more = b < 0x80 ? 0 : b >= 0xC2 && b < 0xE0 ? 1 : (b & 0xF0) == 0xE0 ? 2 : b >= 0xF0 && b < 0xF5 ? 3 : -1;
        if (more < 0) return -1;
        if (more) cp = b & (0x3Fu >> more);
        for (int i = 0; i < more; i++) {
            if (((uint8_t)*s & 0xC0) != 0x80) return -1;
            cp = (cp << 6) | ((uint8_t)*s++ & 0x3F);
        }
        if ((more == 2 && cp < 0x800) || (more == 3 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) return -1;
        if (n + (cp > 0xFFFF ? 2 : 1) > cap) return -1;
        if (cp > 0xFFFF) {
            u[n++] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10));
            cp = 0xDC00 + ((cp - 0x10000) & 0x3FF);
        }
        u[n++] = (uint16_t)cp;
    }
    return n;
}

/* UTF-16 -> UTF-8 (VFS_MAX_NAME_LEN). 0 | -1: boş, sığmıyor ya da yolda kullanılamaz */
static int units_to_utf8(const uint16_t *u, int cap, char *out) {
    uint32_t o = 0;
    for (int i = 0; i < cap && u[i]; i++) {
        uint32_t cp = u[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < cap && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[++i] - 0xDC00u);
        else if (cp >= 0xD800 && cp < 0xE000) return -1;
        if (cp < 0x20 || cp == '/' || o + 4 >= VFS_MAX_NAME_LEN) return -1;
        if (cp < 0x80) { out[o++] = (char)cp; continue; }
        if (cp < 0x800) out[o++] = (char)(0xC0 | (cp >> 6));
        else {
            if (cp < 0x10000) out[o++] = (char)(0xE0 | (cp >> 12));
            else { out[o++] = (char)(0xF0 | (cp >> 18)); out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F)); }
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        }
        out[o++] = (char)(0x80 | (cp & 0x3F));
    }
    out[o] = '\0';
    return o ? 0 : -1;
}

/* ── Kısa ad (8.3) ──────────────────────────────────────────────────────── */

static void short_to_name(const fat32_dir_entry_t *e, char *out) {
    int o = 0;
    for (int i = 0; i < 11; i++) {
        uint8_t c = (uint8_t)e->name[i];
        if (i == 8 && e->name[8] != ' ') out[o++] = '.';
        if (c == ' ') continue;
        if (c >= 0x7F || c < ' ') c = '_';    /* eski kod sayfası: UTF-8 değil */
        if (c >= 'A' && c <= 'Z' && (e->nt_reserved & (i < 8 ? NT_LOWER_BASE : NT_LOWER_EXT))) c |= 0x20;
        out[o++] = (char)c;
    }
    out[o] = '\0';
}

static int short_char(char c) {
    if (c <= ' ' || c >= 0x7F) return 0;      /* 0x80 ve üstü burada negatiftir */
    for (const char *bad = "\"*+,./:;<=>?[\\]|"; *bad; bad++) if (c == *bad) return 0;
    return 1;
}

/* Ad 8.3'e sığıyor ve her parçası tek tip harfliyse e'nin ad alanlarını doldurur: 1 | 0 */
static int short_from_name(const char *name, fat32_dir_entry_t *e) {
    int part = 0, n = 0, upper = 0, lower = 0;
    uint8_t nt = 0;
    for (int i = 0; i < 11; i++) e->name[i] = ' ';
    for (;; name++) {
        if (*name == '.' || !*name) {
            if (!n || (upper && lower)) return 0;
            if (lower) nt |= part ? NT_LOWER_EXT : NT_LOWER_BASE;
            if (!*name) break;
            if (part++) return 0;
            n = upper = lower = 0;
            continue;
        }
        if (!short_char(*name) || n == (part ? 3 : 8)) return 0;
        upper |= *name >= 'A' && *name <= 'Z';
        lower |= *name >= 'a' && *name <= 'z';
        e->name[(part ? 8 : 0) + n++] = to_upper(*name);
    }
    e->nt_reserved = nt;
    return 1;
}

static uint8_t short_sum(const char *name) {
    uint8_t s = 0;
    for (int i = 0; i < 11; i++) s = (uint8_t)((s >> 1) + (s << 7) + (uint8_t)name[i]);
    return s;
}

/* Bu adla bir girdi oluşturulabilir mi? */
static int check_name(const char *name) {
    uint16_t u[LFN_MAX * LFN_UNITS];
    uint32_t n = 0;
    if (!name || !name[0] || is_dots(name) || name[0] == ' ') return -ZX_EINVAL;
    for (; name[n]; n++) {
        if (n >= VFS_MAX_NAME_LEN - 1) return -ZX_ENAMETOOLONG;
        if ((uint8_t)name[n] < ' ' || name[n] == 0x7F) return -ZX_EINVAL;
        for (const char *bad = "\"*/:<>?\\|"; *bad; bad++) if (name[n] == *bad) return -ZX_EINVAL;
    }
    if (name[n - 1] == '.' || name[n - 1] == ' ') return -ZX_EINVAL;     /* Windows bunları siler */
    return utf8_to_units(name, u, LFN_MAX * LFN_UNITS) < 0 ? -ZX_EINVAL : 0;
}

/* ── FAT tablosu ────────────────────────────────────────────────────────── */

/* FSInfo'daki boş alan sayacını tutmuyoruz: "bilinmiyor" yazılır, Linux ve Windows
 * diski açınca kendisi sayar. Eski değer bırakılsaydı yanlış boş alan gösterirlerdi.
 * İlk değişiklikte yapılır: yalnızca okunan belleğe hiç yazılmaz. */
static void reset_fsinfo(vol_t *v, uint32_t lba) {
    uint8_t s[512] __attribute__((aligned(4)));
    uint32_t *w = (uint32_t *)s;
    if (blk_read(v->dev, lba, 1, s) != 0) return;
    if (w[0] != 0x41615252 || w[121] != 0x61417272 || w[122] == 0xFFFFFFFF) return;
    w[122] = w[123] = 0xFFFFFFFF;
    if (blk_write(v->dev, lba, 1, s) != 0) kwarn("fat32", "%s: cannot update FSInfo sector", v->path);
}

/* Önbellekteki FAT sektörünü tablonun bütün kopyalarına yazar. Görev yazarken öldürülürse
 * fat_dirty kurulu kalır ve bir sonraki işlem yazmayı baştan yapar. */
static int fat_sync(vol_t *v) {
    if (!v->fat_dirty) return 0;
    if (v->fsinfo) reset_fsinfo(v, v->fsinfo);
    v->fsinfo = 0;
    for (uint32_t i = 0; i < v->bpb.num_fats; i++) {
        if (blk_write(v->dev, v->fat_at + i * v->bpb.fat_size_32, 1, v->fat) != 0) {
            if (!v->dev->gone) kerr("fat32", "%s: cannot write FAT copy %u", v->path, i);
            v->fat_at = v->fat_dirty = 0;
            v->fat_failed = 1;
            return -ZX_EIO;
        }
    }
    v->fat_dirty = 0;
    return 0;
}

/* ── Yarım dosya sektörü ────────────────────────────────────────────────── */

static int sec_sync(vol_t *v) {
    if (!v->sec_dirty) return 0;
    int r = blk_write(v->dev, v->sec_at, 1, v->sec);
    v->sec_dirty = 0;
    if (r == 0) return 0;
    v->sec_at = 0;
    v->fat_failed = 1;
    return -ZX_EIO;
}

/* v->sec bu sektörü tutsun. fresh: diskteki içeriği eski bir dosyadan kalma, okunmaz */
static int sec_load(vol_t *v, uint32_t lba, int fresh) {
    if (v->sec_at != lba) {
        if (sec_sync(v) < 0) return -ZX_EIO;
        v->sec_at = 0;
        if (!fresh && blk_read(v->dev, lba, 1, v->sec) != 0) return -ZX_EIO;
    }
    for (uint32_t i = 0; fresh && i < 512; i++) v->sec[i] = 0;
    v->sec_at = lba;
    return 0;
}

/* Bu sektörler doğrudan yazılıyor: önbellekteki kopya eskidi */
static void sec_drop(vol_t *v, uint32_t lba, uint32_t n) { if (v->sec_at >= lba && v->sec_at - lba < n) v->sec_at = v->sec_dirty = 0; }

static int load_fat_sector(vol_t *v, uint32_t lba) {
    if (v->fat_at == lba) return 0;
    if (fat_sync(v) < 0) return -ZX_EIO;
    v->fat_at = 0;                        /* okuma yarıda kalırsa geçersiz */
    if (blk_read(v->dev, lba, 1, v->fat) != 0) return -ZX_EIO;
    v->fat_at = lba;
    return 0;
}

static uint32_t read_fat(vol_t *v, uint32_t cluster) {
    if (!IS_CLUSTER(v, cluster) || load_fat_sector(v, v->fat_lba + cluster / 128) != 0) return FAT32_BAD;
    return ((uint32_t *)v->fat)[cluster % 128] & 0x0FFFFFFF;
}

static int write_fat(vol_t *v, uint32_t cluster, uint32_t value) {
    if (!IS_CLUSTER(v, cluster) || load_fat_sector(v, v->fat_lba + cluster / 128) != 0) return -ZX_EIO;
    uint32_t *entry = &((uint32_t *)v->fat)[cluster % 128];
    *entry = (*entry & 0xF0000000) | (value & 0x0FFFFFFF);
    v->fat_dirty = 1;
    return 0;
}

/* Zincirdeki sonraki cluster; son ise FAT32_EOF, okunamıyor ya da bozuksa FAT32_BAD */
static uint32_t chain_next(vol_t *v, uint32_t cluster) {
    uint32_t n = read_fat(v, cluster);
    if (IS_CLUSTER(v, n)) return n;
    return n >= 0x0FFFFFF8 && n <= FAT32_EOF ? FAT32_EOF : FAT32_BAD;
}

static uint32_t cluster_lba(const vol_t *v, uint32_t cluster) {
    return v->data_lba + (cluster - 2) * v->bpb.sectors_per_cluster;
}

static uint8_t g_zero[8 * 512];           /* hep sıfır */

static int zero_cluster(vol_t *v, uint32_t cluster) {
    uint32_t spc = v->bpb.sectors_per_cluster;
    sec_drop(v, cluster_lba(v, cluster), spc);
    for (uint32_t s = 0; s < spc; s += 8)
        if (blk_write(v->dev, cluster_lba(v, cluster) + s, spc - s < 8 ? spc - s : 8, g_zero) != 0) return -ZX_EIO;
    return 0;
}

/* Zincir sonu olarak işaretli yeni cluster. zero: içi sıfırlanır (dizinler için şart; dosyada
 * uzunluğun ötesi hiç okunmaz, araya boşluk bırakan yazma onu file_write_nl'de sıfırlar) */
static int alloc_cluster(vol_t *v, uint32_t *out, int zero) {
    for (uint32_t n = 0; n < v->clusters; n++, v->alloc_from++) {
        if (!IS_CLUSTER(v, v->alloc_from)) v->alloc_from = 2;
        uint32_t c = v->alloc_from, x = read_fat(v, c);
        if (x == FAT32_BAD) return -ZX_EIO;
        if (x != FAT32_FREE) continue;
        if (zero && zero_cluster(v, c) != 0) return -ZX_EIO;
        if (write_fat(v, c, FAT32_EOF) != 0) return -ZX_EIO;
        v->alloc_from++;
        *out = c;
        return 0;
    }
    kerr("fat32", "%s full: no free clusters", v->path);
    return -ZX_ENOSPC;
}

static void free_chain(vol_t *v, uint32_t cluster) {
    for (uint32_t n = 0; IS_CLUSTER(v, cluster) && n < v->clusters; n++) {
        uint32_t next = chain_next(v, cluster);
        if (write_fat(v, cluster, FAT32_FREE) != 0) return;     /* kalanı ayrılmış kalır: veri bozulmaz */
        cluster = next;
    }
}

/* Zincirde ilerler; sonundaysa yeni cluster ekler */
static int next_or_extend(vol_t *v, uint32_t *cluster, int zero) {
    uint32_t n = chain_next(v, *cluster);
    if (n == FAT32_BAD) return -ZX_EIO;
    if (n == FAT32_EOF) {
        int r = alloc_cluster(v, &n, zero);
        if (r < 0) return r;
        if (write_fat(v, *cluster, n) != 0) { write_fat(v, n, FAT32_FREE); return -ZX_EIO; }
    }
    *cluster = n;
    return 0;
}

/* ── Dizinler ───────────────────────────────────────────────────────────── */

typedef struct {
    uint16_t u[LFN_MAX * LFN_UNITS];
    uint32_t total, left;                /* total != 0 ve left == 0: ad tamam */
    uint8_t  sum;
} lfn_t;

static uint32_t entry_cluster(const fat32_dir_entry_t *e) {
    return ((uint32_t)e->first_cluster_high << 16) | e->first_cluster_low;
}

static void set_cluster(fat32_dir_entry_t *e, uint32_t c) {
    e->first_cluster_high = (uint16_t)(c >> 16);
    e->first_cluster_low  = (uint16_t)c;
}

/* ".." girdisinde kök 0 olarak yazılır */
static uint32_t dir_start(const vol_t *v, uint32_t dir) { return dir ? dir : v->bpb.root_cluster; }

static uint32_t slots_per_cluster(const vol_t *v) { return v->bpb.sectors_per_cluster * 16u; }

/* 1: *e sıradaki girdi, 0: dizin bitti, -ZX_EIO */
static int dir_next(vol_t *v, dir_cur_t *c, fat32_dir_entry_t **e) {
    uint32_t n = c->slot, in = n % slots_per_cluster(v);
    if (n >= DIR_SLOTS_MAX) return 0;
    if (n && !in) {
        uint32_t next = chain_next(v, c->cluster);
        if (next == FAT32_BAD) return -ZX_EIO;
        if (next == FAT32_EOF) return 0;
        c->cluster = next;
    }
    if (n && n % 1024 == 0) {            /* uzun dizin: fare ve diğer görevler beklemesin */
        uint32_t fl = irq_save();
        cpu_sti();
        schedule();
        irq_restore(fl);
    }
    if (n % 16 == 0 && (!IS_CLUSTER(v, c->cluster) || blk_read(v->dev, cluster_lba(v, c->cluster) + in / 16, 1, c->buf) != 0)) return -ZX_EIO;
    *e = (fat32_dir_entry_t *)(c->buf + n % 16 * 32);
    c->slot++;
    return 1;
}

/* Uzun ad girdisindeki 13 birimin bayt konumları */
static const uint8_t LFN_POS[LFN_UNITS] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static void lfn_take(lfn_t *l, const uint8_t *raw) {
    uint32_t n = raw[0] & 0x1F;
    if (raw[0] & 0x40) { l->total = l->left = n; l->sum = raw[13]; }
    if (!n || n != l->left || raw[13] != l->sum) { l->total = l->left = 0; return; }
    l->left = n - 1;
    if (n > LFN_MAX) return;
    for (int i = 0; i < LFN_UNITS; i++) l->u[(n - 1) * LFN_UNITS + i] = (uint16_t)(raw[LFN_POS[i]] | raw[LFN_POS[i] + 1] << 8);
}

static void hints_drop(vol_t *v) { for (int i = 0; i < HINTS; i++) v->hint[i].valid = 0; }

/* Bu aramanın yeri; yoksa en eskisi (valid = 0) */
static dir_hint_t *hint_of(vol_t *v, uint32_t dir, int by_name) {
    dir_hint_t *old = &v->hint[0];
    for (int i = 0; i < HINTS; i++) {
        dir_hint_t *h = &v->hint[i];
        if (h->valid && h->dir == dir && h->by_name == by_name) return h;
        if (!h->valid || (old->valid && h->used < old->used)) old = h;
    }
    old->valid = 0;
    return old;
}

/* name verilirse o adlı (uzun ad ya da takma ad), NULL ise index'inci girdi.
 * 1: bulundu, 0: yok, -ZX_EIO */
static int dir_find(vol_t *v, uint32_t dir, const char *name, uint32_t index, dir_item_t *it) {
    dir_hint_t *h = hint_of(v, dir_start(v, dir), name != NULL);
    if (name && h->valid && name_eq(h->last.name, name)) { *it = h->last; return 1; }
    int from_hint = h->valid && (name || index >= h->index);
    uint32_t at = from_hint && !name ? h->index : 0;
    dir_cur_t c = { .cluster = dir_start(v, dir) };
    if (from_hint) c = h->cur;
    fat32_dir_entry_t *e;
    lfn_t l;
    int r;
again:
    l.total = l.left = 0;
    while ((r = dir_next(v, &c, &e)) == 1) {
        if (!e->name[0]) { r = 0; break; }
        if ((uint8_t)e->name[0] == 0xE5) { l.total = 0; continue; }
        if ((e->attr & 0x3F) == FAT_ATTR_LFN) { lfn_take(&l, (const uint8_t *)e); continue; }
        if (e->attr & FAT_ATTR_VOLUME_ID) { l.total = 0; continue; }

        char alias[13];
        uint32_t extra = l.total && !l.left && l.sum == short_sum(e->name) ? l.total : 0;
        l.total = 0;
        short_to_name(e, alias);
        if (!extra || extra > LFN_MAX || units_to_utf8(l.u, (int)extra * LFN_UNITS, it->name) < 0) name_copy(it->name, alias);
        if (name ? !name_eq(it->name, name) && !name_eq(alias, name) : at++ != index) continue;
        it->e     = *e;
        it->slot  = c.slot - 1 - extra;
        it->count = extra + 1;
        h->dir     = dir_start(v, dir);
        h->by_name = name != NULL;
        h->index   = at;
        h->cur     = c;
        h->last    = *it;
        h->used    = ++v->use_clock;
        h->valid   = 1;
        return 1;
    }
    if (r == 0 && name && from_hint) {   /* kalan kısımda yok: baştan ara */
        from_hint = 0;
        c.cluster = dir_start(v, dir);
        c.slot    = 0;
        goto again;
    }
    return r;
}

/* slot'tan başlayarak n girdi yazar; src NULL ise siler. Dizin o kadar uzun olmalı. */
static int dir_put(vol_t *v, uint32_t dir, uint32_t slot, uint32_t n, const fat32_dir_entry_t *src) {
    uint32_t c = dir_start(v, dir), per = slots_per_cluster(v), pos = slot % per;
    uint8_t buf[512];
    hints_drop(v);
    /* Dizin girdisinin gösterdiği kümeler kendisinden önce diskte olmalı */
    if (sec_sync(v) < 0 || fat_sync(v) < 0 || blk_flush(v->dev) != 0) return -ZX_EIO;
    for (uint32_t i = slot / per; i && IS_CLUSTER(v, c); i--) c = chain_next(v, c);
    while (n) {
        if (pos == per) { c = chain_next(v, c); pos = 0; }
        if (!IS_CLUSTER(v, c)) return -ZX_EIO;
        uint32_t lba = cluster_lba(v, c) + pos / 16;
        if (blk_read(v->dev, lba, 1, buf) != 0) return -ZX_EIO;
        do {
            fat32_dir_entry_t *d = (fat32_dir_entry_t *)(buf + pos % 16 * 32);
            if (src) *d = *src++;
            else d->name[0] = (char)0xE5;
            pos++;
            n--;
        } while (n && pos % 16);
        if (blk_write(v->dev, lba, 1, buf) != 0) return -ZX_EIO;
    }
    return 0;
}

/* Art arda n boş girdi; gerekirse dizini uzatır */
static int dir_reserve(vol_t *v, uint32_t dir, uint32_t n, uint32_t *slot) {
    dir_cur_t c = { .cluster = dir_start(v, dir) };
    fat32_dir_entry_t *e;
    uint32_t run = 0;
    int r, ended = 0;
    while ((r = dir_next(v, &c, &e)) == 1) {
        if (!e->name[0]) ended = 1;               /* buradan sonrası hiç kullanılmadı */
        run = ended || (uint8_t)e->name[0] == 0xE5 ? run + 1 : 0;
        if (run == n) { *slot = c.slot - n; return 0; }
    }
    if (r < 0) return r;
    if (c.slot >= DIR_SLOTS_MAX) return -ZX_ENOSPC;
    *slot = c.slot - run;
    for (; run < n; run += slots_per_cluster(v)) if ((r = next_or_extend(v, &c.cluster, 1)) < 0) return r;
    return 0;
}

/* Uzun ad için dizinde kullanılmayan takma ad: RAPOR2~1.TXT; dördü doluysa RA1F3C~1.TXT */
static int make_alias(vol_t *v, uint32_t dir, const char *name, fat32_dir_entry_t *e) {
    static const char HEX[] = "0123456789ABCDEF";
    char base[6], ext[3], alias[13];
    int nb = 0, ne = 0;
    uint32_t hash = 0;
    const char *dot = 0;
    for (const char *p = name; *p; p++) {
        hash = hash * 31u + (uint8_t)*p;
        if (*p == '.' && p != name) dot = p;
    }
    for (const char *p = name; *p; p++) {
        if (*p == ' ' || *p == '.' || ((uint8_t)*p & 0xC0) == 0x80) continue;    /* UTF-8'in devam baytları */
        char c = short_char(*p) ? to_upper(*p) : '_';
        if (dot && p > dot) { if (ne < 3) ext[ne++] = c; }
        else if (nb < 6) base[nb++] = c;
    }
    e->nt_reserved = 0;
    for (int i = 1; i <= 13; i++) {
        int o = 0, keep = i <= 4 || nb < 2 ? nb : 2;
        for (int k = 0; k < 11; k++) e->name[k] = ' ';
        for (; o < keep && !(i > 4 && o == 2); o++) e->name[o] = base[o];
        if (i > 4) for (int k = 12; k >= 0; k -= 4) e->name[o++] = HEX[(hash >> k) & 15];
        e->name[o++] = '~';
        e->name[o]   = (char)('0' + (i <= 4 ? i : i - 4));
        for (int k = 0; k < ne; k++) e->name[8 + k] = ext[k];
        dir_item_t it;
        short_to_name(e, alias);
        int r = dir_find(v, dir, alias, 0, &it);
        if (r <= 0) return r;
    }
    return -ZX_EEXIST;
}

/* e'yi (ad alanları dışında dolu) verilen adla dizine ekler */
static int dir_add(vol_t *v, uint32_t dir, const char *name, fat32_dir_entry_t e) {
    fat32_dir_entry_t set[LFN_MAX + 1];
    uint32_t n = 0, slot;
    int r;
    if (!short_from_name(name, &e)) {
        uint16_t u[LFN_MAX * LFN_UNITS];
        int len = utf8_to_units(name, u, LFN_MAX * LFN_UNITS);
        if (len <= 0) return -ZX_EINVAL;
        if ((r = make_alias(v, dir, name, &e)) < 0) return r;
        n = ((uint32_t)len + LFN_UNITS - 1) / LFN_UNITS;
        for (uint32_t i = 0; i < n; i++) {        /* diskte sondan başa dizilirler */
            uint8_t *raw = (uint8_t *)&set[i];
            uint32_t ord = n - i;
            for (int k = 0; k < 32; k++) raw[k] = 0;
            raw[0]  = (uint8_t)(ord | (i ? 0 : 0x40));
            raw[11] = FAT_ATTR_LFN;
            raw[13] = short_sum(e.name);
            for (int k = 0; k < LFN_UNITS; k++) {
                int at = (int)(ord - 1) * LFN_UNITS + k;
                uint16_t v = at < len ? u[at] : at == len ? 0 : 0xFFFF;
                raw[LFN_POS[k]]     = (uint8_t)v;
                raw[LFN_POS[k] + 1] = (uint8_t)(v >> 8);
            }
        }
    }
    set[n] = e;
    if ((r = dir_reserve(v, dir, n + 1, &slot)) < 0) return r;
    return dir_put(v, dir, slot, n + 1, set);
}

/* FAT biçiminde tarih << 16 | saat. Saat ayarsızsa FAT'in en eski günü (1980-01-01) */
uint32_t fat32_stamp(const rtc_time_t *t) {
    if (t->year < 1980 || t->year > 2107 || t->month < 1 || t->month > 12 || t->day < 1 || t->day > 31 || t->hour > 23 ||
        t->minute > 59 || t->second > 59) return ((1u << 5) | 1u) << 16;
    return ((t->year - 1980u) << 9 | (uint32_t)t->month << 5 | t->day) << 16 | (uint32_t)t->hour << 11 | (uint32_t)t->minute << 5 | t->second / 2u;
}

static void stamp_now(fat32_dir_entry_t *e) {
    rtc_time_t now;
    rtc_read_time(&now);
    uint32_t s = fat32_stamp(&now);
    e->write_date = (uint16_t)(s >> 16);
    e->write_time = (uint16_t)s;
}

static int update_entry(vol_t *v, fat32_real_file_t *f) {
    dir_item_t it;
    f->changed = 0;
    int r = dir_find(v, f->entry_dir_cluster, f->name, 0, &it);
    if (r <= 0) return -ZX_EIO;
    it.e.file_size = f->size;
    stamp_now(&it.e);
    set_cluster(&it.e, f->first_cluster);
    return dir_put(v, f->entry_dir_cluster, it.slot + it.count - 1, 1, &it.e);
}

/* Biriken her şeyi diske indirir. Önceki ertelenmiş yazmaların hatası da burada bildirilir. */
static int vol_sync(vol_t *v) {
    int r = 0;
    if (v->lazy) {
        v->lazy = 0;
        for (uint32_t i = 0; i < v->node_count; i++)
            if (v->files[i].changed && v->files[i].in_use && update_entry(v, &v->files[i]) < 0) r = -ZX_EIO;
    }
    if (sec_sync(v) < 0 || fat_sync(v) < 0 || blk_flush(v->dev) != 0 || v->fat_failed) r = -ZX_EIO;
    v->fat_failed = 0;
    return r;
}

/* ── Dosya okuma / yazma ────────────────────────────────────────────────── */

static int32_t file_read_nl(vol_t *v, vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    fat32_real_file_t *file = (fat32_real_file_t *)node->device_data;
    if (!buffer) return -ZX_EINVAL;
    if (offset >= file->size) return 0;
    if (size > file->size - offset) size = file->size - offset;
    if (!size) return 0;

    uint32_t csize = cluster_bytes(v), index = offset / csize, at = 0;
    uint32_t c = file->first_cluster, done = 0;
    if (file->pos_cluster && file->pos_index <= index) { c = file->pos_cluster; at = file->pos_index; }
    for (; at < index && IS_CLUSTER(v, c); at++) c = chain_next(v, c);
    while (IS_CLUSTER(v, c)) {                           /* boyut zincirden uzunsa kayıt bozuktur */
        uint32_t in = (offset + done) % csize, n = 512 - in % 512;
        if (n > size - done) n = size - done;
        if (n == 512) {
            /* Tam sektörler ara tampona uğramaz; diskte bitişik cluster'lar tek komutla okunur */
            uint32_t lba = cluster_lba(v, c) + in / 512, have = v->bpb.sectors_per_cluster - in / 512;
            uint32_t want = (size - done) / 512;
            if (want > BLK_MAX) want = BLK_MAX;
            for (; have < want && chain_next(v, c) == c + 1; have += v->bpb.sectors_per_cluster) { c++; index++; }
            if (have > want) have = want;
            if (v->sec_dirty && v->sec_at >= lba && v->sec_at - lba < have) sec_sync(v);
            if (blk_read(v->dev, lba, have, buffer + done) != 0) return done ? (int32_t)done : -ZX_EIO;
            n = have * 512;
        } else {
            if (sec_load(v, cluster_lba(v, c) + in / 512, 0) != 0) return done ? (int32_t)done : -ZX_EIO;
            for (uint32_t i = 0; i < n; i++) buffer[done + i] = v->sec[in % 512 + i];
        }
        file->pos_index   = index;
        file->pos_cluster = c;
        done += n;
        if (done == size) return (int32_t)done;
        if ((offset + done) % csize == 0) { c = chain_next(v, c); index++; }
    }
    return done ? (int32_t)done : -ZX_EIO;
}

/* Zinciri gerektikçe uzatarak yazar; src NULL ise sıfır yazar. Yazılan bayt | -errno */
static int32_t write_run(vol_t *v, fat32_real_file_t *file, uint32_t offset, uint32_t size, const uint8_t *src) {
    uint32_t csize = cluster_bytes(v), spc = v->bpb.sectors_per_cluster, done = 0;
    uint32_t index = offset / csize, at = 0, c = file->first_cluster;
    int r = 0;
    if (file->pos_cluster && file->pos_index <= index) { c = file->pos_cluster; at = file->pos_index; }
    for (; at < index && r == 0; at++) r = next_or_extend(v, &c, 0);
    while (r == 0) {
        if (!IS_CLUSTER(v, c)) { r = -ZX_EIO; break; }
        uint32_t in = (offset + done) % csize, lba = cluster_lba(v, c) + in / 512, left = size - done, n;
        if (in % 512 == 0 && left >= 512) {
            /* Tam sektörler okunmadan, diskte bitişik kümeler tek komutla yazılır */
            uint32_t have = spc - in / 512, want = left / 512, most = src ? BLK_MAX : sizeof(g_zero) / 512;
            if (want > most) want = most;
            while (have < want) {
                uint32_t next = c;
                if ((r = next_or_extend(v, &next, 0)) < 0 || next != c + 1) break;
                c = next;
                index++;
                have += spc;
            }
            if (have > want) have = want;
            sec_drop(v, lba, have);
            if (blk_write(v->dev, lba, have, src ? src + done : g_zero) != 0) { r = -ZX_EIO; break; }
            n = have * 512;
        } else {
            n = 512 - in % 512;
            if (n > left) n = left;
            if (sec_load(v, lba, offset + done - in % 512 >= file->size) != 0) { r = -ZX_EIO; break; }
            for (uint32_t i = 0; i < n; i++) v->sec[in % 512 + i] = src ? src[done + i] : 0;
            v->sec_dirty = 1;
        }
        done += n;
        file->pos_index   = index;
        file->pos_cluster = c;
        if (done == size) break;
        if ((offset + done) % csize == 0 && r == 0) { r = next_or_extend(v, &c, 0); index++; }
    }
    return done ? (int32_t)done : r;
}

/* Dosyayı sıfırla büyütür: aradaki boşlukta eski dosyaların verisi görünmesin */
static int32_t fill_to(vol_t *v, vfs_node_t *node, uint32_t size) {
    fat32_real_file_t *file = (fat32_real_file_t *)node->device_data;
    int32_t r = 0;
    if (!file->first_cluster) {
        if ((r = alloc_cluster(v, &file->first_cluster, 0)) < 0) return r;
        node->inode = file->first_cluster;
    }
    file->changed = v->lazy = 1;      /* hiç yazılamasa da ilk cluster kayda geçmeli, yoksa sahipsiz kalır */
    while (file->size < size && r >= 0)
        if ((r = write_run(v, file, file->size, size - file->size, NULL)) > 0) node->length = file->size += (uint32_t)r;
    return r;
}

static int32_t file_write_nl(vol_t *v, vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    fat32_real_file_t *file = (fat32_real_file_t *)node->device_data;
    if (!buffer) return -ZX_EINVAL;
    if (size == 0) return 0;
    /* Diske hiç sığmayacak bir ofset, boş alanın tamamını boşuna ayırtırdı */
    uint64_t end = (uint64_t)offset + size;
    if (end > (uint64_t)v->clusters * cluster_bytes(v) || end > 0xFFFFFFFFu) return -ZX_ENOSPC;

    int32_t r = fill_to(v, node, offset);
    if (r >= 0) r = write_run(v, file, offset, size, buffer);
    if (r > 0 && offset + (uint32_t)r > file->size) node->length = file->size = offset + (uint32_t)r;
    return r;
}

/* Kısaltınca en az ilk cluster kalır (kayıt hep geçerli bir zincire işaret eder), gerisi boşaltılır.
 * Önce dizin kaydı güncellenir. Büyütmeye yer yetmezse dosya eski boyuna döner. */
static int truncate_nl(vol_t *v, vfs_node_t *node, uint32_t size) {
    fat32_real_file_t *file = (fat32_real_file_t *)node->device_data;
    uint32_t csize = cluster_bytes(v), old = file->size;
    if (size == old) return 0;
    if (size > old) {
        if (size > (uint64_t)v->clusters * csize) return -ZX_ENOSPC;
        int r = fill_to(v, node, size);
        if (r < 0) truncate_nl(v, node, old);
        return r < 0 ? r : 0;
    }
    file->size = node->length = size;
    file->pos_cluster = 0;
    int r = update_entry(v, file);
    if (r < 0 || !IS_CLUSTER(v, file->first_cluster)) return r;
    uint32_t last = file->first_cluster;
    for (uint32_t left = size ? (size - 1) / csize : 0; left; left--) {
        last = chain_next(v, last);
        if (!IS_CLUSTER(v, last)) return -ZX_EIO;
    }
    uint32_t rest = chain_next(v, last);
    if (rest == FAT32_EOF) return 0;
    if (write_fat(v, last, FAT32_EOF) != 0) return -ZX_EIO;
    free_chain(v, rest);
    return 0;
}

/* ── Düğüm önbelleği ────────────────────────────────────────────────────── */

static vfs_node_ops_t g_fat32_file_ops, g_fat32_dir_ops;

/* Önbellekte (üst dizin, isim) anahtarıyla canlı bir slot arar */
static int find_slot(const vol_t *v, uint32_t dir, const char *name) {
    for (uint32_t i = 0; i < v->node_count; i++)
        if (v->files[i].in_use && v->files[i].entry_dir_cluster == dir && name_eq(v->files[i].name, name)) return (int)i;
    return -1;
}

static vfs_node_t *get_vnode(vol_t *v, const dir_item_t *it, uint32_t dir) {
    /* Anahtar: cluster değil (boş dosyaların hepsinde 0'dır) üst dizin + isim */
    int s = find_slot(v, dir, it->name);
    if (s >= 0) {
        v->files[s].last_used = ++v->use_clock;
        v->files[s].stamp = vfs_node_stamp();
        return &v->nodes[s];
    }
    /* Önce silinmiş ve açık FD'si kalmamış bir slotu geri kazan */
    uint32_t oldest = task_oldest_lookup();
    for (uint32_t i = 0; i < v->node_count && s < 0; i++)
        if (!v->files[i].in_use && v->files[i].open_count == 0 && !vfs_node_held(v->files[i].stamp, oldest)) s = (int)i;
    if (s < 0 && v->node_count < FAT32_MAX_NODES) s = (int)v->node_count++;
    /* Havuz dolu: açık olmayan en eski kaydı at (yalnızca önbellektir; diskte duruyor) */
    for (uint32_t i = 0, full = s < 0; full && i < v->node_count; i++)
        if (v->files[i].open_count == 0 && !vfs_node_held(v->files[i].stamp, oldest) && (s < 0 || v->files[i].last_used < v->files[s].last_used)) s = (int)i;
    if (s < 0) {
        kwarn("fat32", "vnode pool exhausted: %u files open", (uint32_t)FAT32_MAX_NODES);
        return NULL;
    }
    fat32_real_file_t *f = &v->files[s];
    vfs_node_t *n = &v->nodes[s];
    if (f->in_use && f->changed) vol_sync(v);    /* atılacak kaydın boyu diske inmiş olmalı */
    int is_dir = (it->e.attr & FAT_ATTR_DIRECTORY) != 0;
    name_copy(f->name, it->name);
    f->vol               = v;
    f->first_cluster     = entry_cluster(&it->e);
    f->size              = it->e.file_size;
    f->entry_dir_cluster = dir;
    f->in_use            = 1;
    f->changed           = 0;
    f->open_count        = 0;
    f->pos_cluster       = 0;
    f->last_used         = ++v->use_clock;
    f->stamp             = vfs_node_stamp();
    name_copy(n->name, it->name);
    n->flags       = is_dir ? VFS_DIRECTORY : VFS_FILE;
    n->inode       = f->first_cluster;
    n->length      = f->size;
    n->ops         = is_dir ? &g_fat32_dir_ops : &g_fat32_file_ops;
    n->device_data = f;
    return n;
}

static void node_open(vfs_node_t *node) {
    fat32_real_file_t *file = node ? (fat32_real_file_t *)node->device_data : NULL;
    if (file) file->open_count++;
}

static void node_close(vfs_node_t *node) {
    fat32_real_file_t *file = node ? (fat32_real_file_t *)node->device_data : NULL;
    if (file && file->open_count > 0) file->open_count--;
}

/* ── Oluşturma, silme, taşıma ───────────────────────────────────────────── */

static int make_nl(vol_t *v, uint32_t dir, const char *name, int is_dir) {
    dir_item_t it;
    uint32_t c;
    int r = check_name(name);
    if (r < 0) return r;
    if ((r = dir_find(v, dir, name, 0, &it)) != 0) return r < 0 ? r : -ZX_EEXIST;
    if ((r = alloc_cluster(v, &c, is_dir)) < 0) return r;

    fat32_dir_entry_t e;
    for (int i = 0; i < 32; i++) ((uint8_t *)&e)[i] = 0;
    e.attr = is_dir ? FAT_ATTR_DIRECTORY : FAT_ATTR_ARCHIVE;
    stamp_now(&e);
    e.creation_date = e.write_date;
    e.creation_time = e.write_time;
    set_cluster(&e, c);
    if (is_dir) {
        fat32_dir_entry_t dots[2] = { e, e };
        for (int i = 0; i < 11; i++) { dots[0].name[i] = i < 1 ? '.' : ' '; dots[1].name[i] = i < 2 ? '.' : ' '; }
        set_cluster(&dots[1], dir == v->bpb.root_cluster ? 0 : dir);
        r = dir_put(v, c, 0, 2, dots);
    }
    if (r == 0) r = dir_add(v, dir, name, e);
    if (r < 0) { free_chain(v, c); return r; }
    kdbg("fat32", "created %s '%s' (cluster %u)", is_dir ? "dir" : "file", name, c);
    return 0;
}

/* 1: boş, 0: dolu, -ZX_EIO */
static int dir_is_empty(vol_t *v, uint32_t dir) {
    dir_item_t it;
    int r = 0;
    for (uint32_t i = 0; (r = dir_find(v, dir, NULL, i, &it)) == 1; i++) if (!is_dots(it.name)) return 0;
    return r < 0 ? r : 1;
}

static int remove_nl(vol_t *v, uint32_t dir, const char *name, int want_dir) {
    dir_item_t it;
    if (is_dots(name)) return -ZX_EINVAL;       /* dizin yapısının parçası */
    int r = dir_find(v, dir, name, 0, &it);
    if (r <= 0) return r < 0 ? r : -ZX_ENOENT;
    int is_dir = (it.e.attr & FAT_ATTR_DIRECTORY) != 0;
    uint32_t c = entry_cluster(&it.e);
    if (is_dir != want_dir) return is_dir ? -ZX_EISDIR : -ZX_ENOTDIR;
    if (is_dir && (r = dir_is_empty(v, c)) <= 0) return r < 0 ? r : -ZX_ENOTEMPTY;
    if ((r = dir_put(v, dir, it.slot, it.count, NULL)) < 0) return r;
    free_chain(v, c);

    /* Önbellekteki slotu geçersiz kıl; açık FD kalmadığında yeniden kullanılabilir */
    int s = find_slot(v, dir, it.name);
    if (s >= 0) {
        v->nodes[s].inode = v->nodes[s].length = 0;
        v->files[s].first_cluster = v->files[s].size = v->files[s].pos_cluster = 0;
        v->files[s].in_use = 0;
    }
    kdbg("fat32", "deleted '%s'", name);
    return 0;
}

/* Önce yeni girdi, sonra ".." yazılır, eski girdi en son silinir: arada elektrik
 * kesilirse dosya kaybolmaz, iki yerde görünür. */
static int rename_nl(vol_t *v, uint32_t from, const char *on, uint32_t to, const char *nn) {
    dir_item_t it, other;
    int r = check_name(nn);
    if (is_dots(on)) return -ZX_EINVAL;
    if (r < 0) return r;
    if ((r = dir_find(v, from, on, 0, &it)) <= 0) return r < 0 ? r : -ZX_ENOENT;
    if ((r = dir_find(v, to, nn, 0, &other)) < 0) return r;
    if (r == 1 && (from != to || other.slot != it.slot)) return -ZX_EEXIST;      /* kendisiyse yalnızca harfleri değişir */

    uint32_t self = entry_cluster(&it.e);
    int is_dir = (it.e.attr & FAT_ATTR_DIRECTORY) != 0;
    if (is_dir) {                                       /* dizin kendi altına taşınamaz */
        uint32_t c = to;
        for (int depth = 0; c != v->bpb.root_cluster && c != 0; depth++) {
            if (c == self || depth > 128) return -ZX_EINVAL;
            if (dir_find(v, c, "..", 0, &other) != 1) return -ZX_EIO;
            c = entry_cluster(&other.e);
        }
    }

    fat32_dir_entry_t moved = it.e;
    if (from == to && it.count == 1 && short_from_name(nn, &moved)) {
        if ((r = dir_put(v, from, it.slot, 1, &moved)) < 0) return r;               /* tek sektör: bölünmez */
    } else {
        if ((r = dir_add(v, to, nn, it.e)) < 0) return r;
        if (is_dir && from != to) {
            if (dir_find(v, self, "..", 0, &other) != 1) return -ZX_EIO;
            set_cluster(&other.e, to == v->bpb.root_cluster ? 0 : to);
            if ((r = dir_put(v, self, other.slot, 1, &other.e)) < 0) return r;
        }
        if ((r = dir_put(v, from, it.slot, it.count, NULL)) < 0) return r;
    }

    /* Açık fd'ler çalışmaya devam etsin: önbellek kaydı yeni yere taşınır */
    int s = find_slot(v, from, it.name);
    if (s >= 0) {
        v->files[s].entry_dir_cluster = to;
        name_copy(v->files[s].name, nn);
        name_copy(v->nodes[s].name, nn);
    }
    kdbg("fat32", "renamed '%s' -> '%s'", it.name, nn);
    return 0;
}

/* ── VFS giriş noktaları (hepsi kilitli) ────────────────────────────────── */

static vfs_node_t *op_finddir(vfs_node_t *node, const char *name) {
    dir_item_t it;
    vol_t *v = enter(node);
    if (!v) { vfs_set_lookup_error(-ZX_EIO); return NULL; }
    int found = dir_find(v, node->inode, name, 0, &it);
    if (found < 0) vfs_set_lookup_error(found);
    vfs_node_t *r = found == 1 ? get_vnode(v, &it, node->inode) : NULL;
    fat_unlock(v);
    return r;
}

static struct dirent *op_readdir(vfs_node_t *node, uint32_t index) {
    static struct dirent de;
    dir_item_t it;
    vol_t *v = enter(node);
    if (!v) return NULL;
    int r = dir_find(v, node->inode, NULL, index, &it);
    if (r == 1) {
        name_copy(de.name, it.name);
        de.ino = entry_cluster(&it.e);
    }
    fat_unlock(v);
    return r == 1 ? &de : NULL;
}

/* Silinmiş dosyaya ya da çıkarılmış belleğe -EIO: aynı adla açılan yeni dosyanın kaydı bozulmasın */
static int32_t op_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    vol_t *v = enter(node);
    if (!v) return -ZX_EIO;
    int32_t r = file_read_nl(v, node, offset, size, buffer);
    fat_unlock(v);
    return r;
}

static int32_t op_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    vol_t *v = enter(node);
    if (!v) return -ZX_EIO;
    int32_t r = file_write_nl(v, node, offset, size, buffer);
    if (v->fat_failed) { r = -ZX_EIO; v->fat_failed = 0; }
    fat_unlock(v);
    return r;
}

static int op_sync(vfs_node_t *node) {
    vol_t *v = enter(node);
    return v ? leave(v, 0) : -ZX_EIO;
}

static int op_truncate(vfs_node_t *node, uint32_t size) {
    vol_t *v = enter(node);
    return v ? leave(v, truncate_nl(v, node, size)) : -ZX_EIO;
}

static int op_create(vfs_node_t *dir, const char *name) {
    vol_t *v = enter(dir);
    return v ? leave(v, make_nl(v, dir->inode, name, 0)) : -ZX_EIO;
}

static int op_mkdir(vfs_node_t *dir, const char *name) {
    vol_t *v = enter(dir);
    return v ? leave(v, make_nl(v, dir->inode, name, 1)) : -ZX_EIO;
}

/* Silme ve taşıma dizindeki kayda bakar: bekleyen boy ve cluster önce oraya yazılmalı */
static int op_unlink(vfs_node_t *dir, const char *name) {
    vol_t *v = enter(dir);
    if (v && v->lazy) vol_sync(v);
    return v ? leave(v, remove_nl(v, dir->inode, name, 0)) : -ZX_EIO;
}

static int op_rmdir(vfs_node_t *dir, const char *name) {
    vol_t *v = enter(dir);
    return v ? leave(v, remove_nl(v, dir->inode, name, 1)) : -ZX_EIO;
}

static int op_rename(vfs_node_t *od, const char *on, vfs_node_t *nd, const char *nn) {
    vol_t *v = enter(od);
    if (!v) return -ZX_EIO;
    if (v->lazy) vol_sync(v);
    const fat32_real_file_t *to = (const fat32_real_file_t *)nd->device_data;
    int r = to->vol != v ? -ZX_EXDEV : !to->in_use ? -ZX_EIO : rename_nl(v, od->inode, on, nd->inode, nn);
    return leave(v, r);
}

static vfs_node_ops_t g_fat32_file_ops = {
    .read = op_read, .write = op_write, .truncate = op_truncate, .sync = op_sync, .open = node_open, .close = node_close,
};

static vfs_node_ops_t g_fat32_dir_ops = {
    .finddir = op_finddir, .readdir = op_readdir, .create = op_create, .mkdir = op_mkdir, .unlink = op_unlink,
    .rmdir = op_rmdir, .rename = op_rename, .open = node_open, .close = node_close,
};

/* ── Bağlama ────────────────────────────────────────────────────────────── */

/* start'taki önyükleme sektörü desteklenen bir FAT32 birimi mi? Alanlar bölümün sınırlarıyla denetlenir. */
static int read_bpb(vol_t *v, const blk_part_t *p) {
    uint8_t sec[512];
    const fat32_bpb_t *b = &v->bpb;
    if (blk_read(v->dev, p->start, 1, sec) != 0) return -ZX_EIO;
    for (uint32_t i = 0; i < sizeof(fat32_bpb_t); i++) ((uint8_t *)&v->bpb)[i] = sec[i];
    if (kstrncmp(b->fs_type_string, "FAT32   ", 8) || b->bytes_per_sector != 512 || !b->sectors_per_cluster ||
        (b->sectors_per_cluster & (b->sectors_per_cluster - 1)) || !b->reserved_sector_count || !b->num_fats || b->num_fats > 4 ||
        !b->fat_size_32 || b->fat_size_32 > 0x200000) return -ZX_EINVAL;
    uint32_t meta = b->reserved_sector_count + b->num_fats * b->fat_size_32;
    if (meta >= b->total_sectors_32 || b->total_sectors_32 > p->sectors) return -ZX_EINVAL;
    v->fat_lba  = p->start + b->reserved_sector_count;
    v->data_lba = p->start + meta;
    v->clusters = (b->total_sectors_32 - meta) / b->sectors_per_cluster;
    if (v->clusters > b->fat_size_32 * 128 - 2) v->clusters = b->fat_size_32 * 128 - 2;
    return IS_CLUSTER(v, b->root_cluster) ? 0 : -ZX_EINVAL;
}

/* Yeniden kullanılabilir mi: çıkarılmış bir birimin düğümünü tutan fd kalmamış olmalı */
static int vol_unused(const vol_t *v) {
    if (v->mounted || v->owner || v->root_file.open_count) return 0;
    for (uint32_t i = 0; i < v->node_count; i++) if (v->files[i].open_count) return 0;
    return 1;
}

int fat32_mount(const char *path, blk_dev_t *dev) {
    blk_part_t part[BLK_MAX_PART];
    vol_t *v = NULL;
    int system = !kstrcmp(path, "/disk/fat0");
    for (int i = !system; i < (system ? 1 : MAX_VOLUMES) && !v; i++) if (vol_unused(&g_vol[i])) v = &g_vol[i];
    if (!v) return -ZX_ENFILE;
    int n = blk_partitions(dev, part, BLK_MAX_PART), r = n < 0 ? -ZX_EIO : -ZX_EINVAL, i = 0;
    v->dev = dev;
    v->fat_at = v->fat_dirty = v->fat_failed = v->sec_at = v->sec_dirty = v->lazy = 0;
    hints_drop(v);
    for (; i < n && (r = read_bpb(v, &part[i])) < 0; i++) { }
    if (r < 0) { v->dev = NULL; return r; }

    uint32_t k = 0;
    for (; path[k] && k < sizeof(v->path) - 1; k++) v->path[k] = path[k];
    v->path[k] = '\0';
    v->node_count = 0;
    v->alloc_from = 2;
    v->root_file.vol = v;
    v->root_file.in_use = 1;
    name_copy(v->root.name, path);
    v->root.flags       = VFS_DIRECTORY;
    v->root.ops         = &g_fat32_dir_ops;
    v->root.inode       = v->bpb.root_cluster;
    v->root.device_data = &v->root_file;
    v->fsinfo = v->bpb.fs_info_sector && v->bpb.fs_info_sector < v->bpb.reserved_sector_count ? part[i].start + v->bpb.fs_info_sector : 0;
    v->mounted = 1;
    if (vfs_register_mount(v->path, &v->root) < 0) { v->mounted = 0; v->dev = NULL; return -ZX_ENFILE; }
    kinfo("fat32", "%s mounted: %u MB, %u clusters x %u B", v->path, fat32_size_mb(v->path), v->clusters, cluster_bytes(v));
    return 0;
}

/* Kopan sistem diski geri geldi: aynı yere baştan bağlanır. Açık dosyalar -EIO almayı sürdürür;
 * düğümleri kapanana kadar yeniden kullanılmaz (get_vnode open_count'a bakar). */
int fat32_remount_system(blk_dev_t *dev) {
    vol_t *v = &g_vol[0];
    blk_part_t part[BLK_MAX_PART];
    if (!v->mounted || !v->dev->gone) return -ZX_EBUSY;
    int n = blk_partitions(dev, part, BLK_MAX_PART), r = n < 0 ? -ZX_EIO : -ZX_EINVAL, i = 0;
    fat_lock(v);
    blk_dev_t *old = v->dev;
    v->dev = dev;
    v->fat_at = v->fat_dirty = v->fat_failed = v->sec_at = v->sec_dirty = v->lazy = 0;
    hints_drop(v);
    for (; i < n && (r = read_bpb(v, &part[i])) < 0; i++) { }
    if (r == 0) {
        for (uint32_t k = 0; k < v->node_count; k++) v->files[k].in_use = v->files[k].changed = 0;
        v->alloc_from = 2;
        v->root.inode = v->bpb.root_cluster;
        v->fsinfo = v->bpb.fs_info_sector && v->bpb.fs_info_sector < v->bpb.reserved_sector_count ? part[i].start + v->bpb.fs_info_sector : 0;
        kinfo("fat32", "%s mounted again", v->path);
    } else v->dev = old;
    fat_unlock(v);
    return r;
}

/* Sistem diski çıkarılamaz. force: aygıt zaten yok; açık dosyalar hata vermeye başlar */
static int unmount(vol_t *v, int force) {
    if (v == &g_vol[0] && !force) return -ZX_EBUSY;
    fat_lock(v);
    if (v == &g_vol[0]) { v->lazy = 0; fat_unlock(v); return -ZX_EBUSY; }     /* bağlı kalır, her erişim -EIO alır */
    int busy = v->root_file.open_count != 0;
    for (uint32_t i = 0; i < v->node_count; i++) busy |= v->files[i].open_count != 0;
    if (!v->mounted || (busy && !force)) { fat_unlock(v); return v->mounted ? -ZX_EBUSY : -ZX_EINVAL; }
    int r = force ? 0 : vol_sync(v);
    if (force) kevent("disk", "lost", v->path);          /* ardından "umount" gelir */
    vfs_unregister_mount(&v->root);
    v->mounted = 0;
    v->dev = NULL;
    v->lazy = 0;
    v->root_file.in_use = 0;
    for (uint32_t i = 0; i < v->node_count; i++) v->files[i].in_use = 0;
    fat_unlock(v);
    kinfo("fat32", "%s unmounted%s", v->path, force ? " (device removed)" : "");
    return r;
}

/* klogd saniyede bir çağırır; kapatırken ve yeniden başlatırken de */
void fat32_sync_all(void) {
    for (int i = 0; i < MAX_VOLUMES; i++) {
        vol_t *v = &g_vol[i];
        if (!v->lazy) continue;
        fat_lock(v);
        if (v->mounted && !v->dev->gone && vol_sync(v) < 0) kerr("fat32", "%s: delayed write failed", v->path);
        fat_unlock(v);
    }
}

int fat32_unmount(const char *path) {
    for (int i = 0; i < MAX_VOLUMES; i++) if (g_vol[i].mounted && !kstrcmp(g_vol[i].path, path)) return unmount(&g_vol[i], 0);
    return -ZX_EINVAL;
}

void fat32_unmount_dev(const blk_dev_t *dev) {
    for (int i = 0; i < MAX_VOLUMES; i++) if (g_vol[i].mounted && g_vol[i].dev == dev) unmount(&g_vol[i], 1);
}

int fat32_volume(uint32_t index, char *path, uint32_t max, blk_dev_t *dev) {
    if (index >= MAX_VOLUMES) return -1;
    uint32_t fl = irq_save(), i = 0;
    const vol_t *v = &g_vol[index];
    if (v->mounted) {
        for (; v->path[i] && i + 1 < max; i++) path[i] = v->path[i];
        *dev = *v->dev;
    }
    path[i] = '\0';
    irq_restore(fl);
    return 0;
}

uint32_t fat32_size_mb(const char *path) {
    for (int i = 0; i < MAX_VOLUMES; i++)
        if (g_vol[i].mounted && !kstrcmp(g_vol[i].path, path))
            return (uint32_t)(((uint64_t)g_vol[i].clusters * g_vol[i].bpb.sectors_per_cluster) >> 11);
    return 0;
}
