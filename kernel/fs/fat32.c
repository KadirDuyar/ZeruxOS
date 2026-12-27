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
 */

#include "fat32.h"
#include "vfs.h"
#include "ata.h"
#include "serial.h"
#include "kheap.h"
#include "task.h"
#include "klog.h"
#include "cpu.h"
#include "wait.h"
#include "zerux/abi.h"

/* ============================================================
 * Sürücü kilidi (yeniden girilebilir)
 * ============================================================
 * Masaüstü, shell, ağ servisleri ve kullanıcı işlemleri FAT32'ye aynı anda
 * erişebilir; zamanlayıcı bir işlemi FAT tablosu yazımının ortasında kesebilir.
 * Tüm dışa açık giriş noktaları bu kilidi alır. Aynı görev tekrar alabilir
 * (iç içe çağrılar), başka görevler kilit boşalana kadar uyur.
 */
static task_t * volatile g_fat_owner = 0;
static volatile uint32_t g_fat_depth = 0;
static wait_queue_head_t g_fat_waiters = INIT_WAIT_QUEUE_HEAD(g_fat_waiters);

static void fat_lock(void) {
    task_t *me = task_get_current();
    for (;;) {
        uint32_t fl = irq_save();
        if (g_fat_owner == 0 || g_fat_owner == me) {
            g_fat_owner = me;
            g_fat_depth++;
            irq_restore(fl);
            return;
        }
        wait_event_timeout(&g_fat_waiters, 1000);     /* süre yalnızca güvencedir */
        irq_restore(fl);
    }
}

static void fat_unlock(void) {
    uint32_t fl = irq_save();
    if (g_fat_depth > 0 && --g_fat_depth == 0) {
        g_fat_owner = 0;
        wake_up(&g_fat_waiters);
    }
    irq_restore(fl);
}

int fat32_lock_held_by(const task_t *t) {
    return t && g_fat_owner == t;
}

static uint32_t g_fat_cache_lba = 0;   /* bellekteki FAT sektörü, 0 = boş */

/* Çöken (oops) bir görev kilidi tutuyorsa serbest bırak */
void fat32_release_locks_of(task_t *t) {
    uint32_t fl = irq_save();
    if (t && g_fat_owner == t) {
        g_fat_owner = 0;
        g_fat_depth = 0;
        wake_up_all(&g_fat_waiters);
        g_fat_cache_lba = 0;   /* FAT güncellemesi yarıda kalmış olabilir: diskten yeniden oku */
    }
    irq_restore(fl);
}

/*
 * LBA 2048 = 1 MB. Kernel LBA 5'ten başlar, yükleyici en fazla 800 sektör okur.
 * Makefile (FAT_LBA), boot.asm bölüm tablosu ve mkfat32.py ile aynı olmalı.
 */
#define FAT32_VOLUME_START_LBA 2048
#define FAT32_MAX_NODES        256
#define FAT32_FREE             0x00000000u
#define FAT32_EOF              0x0FFFFFFFu
#define FAT32_BAD              0xFFFFFFFFu   /* okunamadı ya da geçersiz */
#define IS_CLUSTER(c)          ((c) >= 2 && (c) < g_total_clusters + 2)

#define DIR_SLOTS_MAX  65536u                /* FAT32 sınırı: dizin en çok 2 MB */
#define LFN_UNITS      13                    /* bir uzun ad girdisindeki UTF-16 birimi */
#define LFN_MAX        10                    /* 127 bayt UTF-8 en çok 127 birimdir */
#define NT_LOWER_BASE  0x08
#define NT_LOWER_EXT   0x10

static fat32_bpb_t g_bpb;
static uint32_t    g_first_fat_lba, g_first_data_lba, g_total_clusters;

typedef struct {
    char     name[VFS_MAX_NAME_LEN];
    uint32_t first_cluster;
    uint32_t size;
    uint32_t entry_dir_cluster;
    uint8_t  in_use;      /* Slot geçerli bir dizin girişine bağlı mı */
    uint32_t open_count;  /* Açık FD sayısı — slot ancak 0 iken yeniden kullanılır */
    uint32_t pos_index;   /* Son okunan cluster'ın dosyadaki sırası... */
    uint32_t pos_cluster; /* ...ve numarası (0 = bilinmiyor): sıralı okuma zinciri baştan yürümez */
    uint32_t last_used;   /* Son erişim sırası: havuz dolunca en eski kapalı slot geri alınır */
} fat32_real_file_t;

static fat32_real_file_t g_fat32_files[FAT32_MAX_NODES];
static vfs_node_t        g_fat32_vnodes[FAT32_MAX_NODES];
static uint32_t          g_fat32_node_count = 0;
static uint32_t          g_fat32_use_clock  = 0;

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

/* Son kullanılan FAT sektörü (128 cluster) bellekte tutulur; yazmalar hem diske
 * hem buraya gider. Yalnızca fat_lock altında kullanılır. */
static uint8_t g_fat_cache[512] __attribute__((aligned(4)));

static int load_fat_sector(uint32_t lba) {
    if (g_fat_cache_lba == lba) return 0;
    g_fat_cache_lba = 0;                  /* okuma yarıda kalırsa geçersiz */
    if (ata_read_sector(lba, g_fat_cache) != 0) return -ZX_EIO;
    g_fat_cache_lba = lba;
    return 0;
}

static uint32_t read_fat(uint32_t cluster) {
    if (!IS_CLUSTER(cluster) || load_fat_sector(g_first_fat_lba + cluster / 128) != 0) return FAT32_BAD;
    return ((uint32_t *)g_fat_cache)[cluster % 128] & 0x0FFFFFFF;
}

/* Tablonun bütün kopyalarına yazar */
static int write_fat(uint32_t cluster, uint32_t value) {
    uint32_t lba = g_first_fat_lba + cluster / 128;
    if (!IS_CLUSTER(cluster) || load_fat_sector(lba) != 0) return -ZX_EIO;
    uint32_t *entry = &((uint32_t *)g_fat_cache)[cluster % 128];
    *entry = (*entry & 0xF0000000) | (value & 0x0FFFFFFF);
    for (uint32_t i = 0; i < g_bpb.num_fats; i++) {
        if (ata_write_sector(lba + i * g_bpb.fat_size_32, g_fat_cache) != 0) {
            g_fat_cache_lba = 0;
            kerr("fat32", "cannot write FAT copy %u (cluster %u)", i, cluster);
            return -ZX_EIO;
        }
    }
    return 0;
}

/* Zincirdeki sonraki cluster; son ise FAT32_EOF, okunamıyor ya da bozuksa FAT32_BAD */
static uint32_t chain_next(uint32_t cluster) {
    uint32_t n = read_fat(cluster);
    if (IS_CLUSTER(n)) return n;
    return n >= 0x0FFFFFF8 && n <= FAT32_EOF ? FAT32_EOF : FAT32_BAD;
}

static uint32_t cluster_lba(uint32_t cluster) {
    return g_first_data_lba + (cluster - 2) * g_bpb.sectors_per_cluster;
}

static int zero_cluster(uint32_t cluster) {
    static const uint8_t zero[512];
    for (uint32_t s = 0; s < g_bpb.sectors_per_cluster; s++)
        if (ata_write_sector(cluster_lba(cluster) + s, zero) != 0) return -ZX_EIO;
    return 0;
}

/* Sıfırlanmış, zincir sonu olarak işaretli yeni cluster */
static int alloc_cluster(uint32_t *out) {
    static uint32_t from = 2;
    for (uint32_t n = 0; n < g_total_clusters; n++, from++) {
        if (!IS_CLUSTER(from)) from = 2;
        uint32_t v = read_fat(from);
        if (v == FAT32_BAD) return -ZX_EIO;
        if (v != FAT32_FREE) continue;
        uint32_t c = from++;
        if (write_fat(c, FAT32_EOF) != 0) return -ZX_EIO;
        if (zero_cluster(c) != 0) { write_fat(c, FAT32_FREE); return -ZX_EIO; }
        *out = c;
        return 0;
    }
    kerr("fat32", "disk full: no free clusters");
    return -ZX_ENOSPC;
}

static void free_chain(uint32_t cluster) {
    for (uint32_t n = 0; IS_CLUSTER(cluster) && n < g_total_clusters; n++) {
        uint32_t next = chain_next(cluster);
        if (write_fat(cluster, FAT32_FREE) != 0) return;     /* kalanı ayrılmış kalır: veri bozulmaz */
        cluster = next;
    }
}

/* Zincirde ilerler; sonundaysa yeni cluster ekler */
static int next_or_extend(uint32_t *cluster) {
    uint32_t n = chain_next(*cluster);
    if (n == FAT32_BAD) return -ZX_EIO;
    if (n == FAT32_EOF) {
        int r = alloc_cluster(&n);
        if (r < 0) return r;
        if (write_fat(*cluster, n) != 0) { write_fat(n, FAT32_FREE); return -ZX_EIO; }
    }
    *cluster = n;
    return 0;
}

/* ── Dizinler ───────────────────────────────────────────────────────────── */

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
static uint32_t dir_start(uint32_t dir) { return dir ? dir : g_bpb.root_cluster; }

static uint32_t slots_per_cluster(void) { return g_bpb.sectors_per_cluster * 16u; }

/* 1: *e sıradaki girdi, 0: dizin bitti, -ZX_EIO */
static int dir_next(dir_cur_t *c, fat32_dir_entry_t **e) {
    uint32_t n = c->slot, in = n % slots_per_cluster();
    if (n >= DIR_SLOTS_MAX) return 0;
    if (n && !in) {
        uint32_t next = chain_next(c->cluster);
        if (next == FAT32_BAD) return -ZX_EIO;
        if (next == FAT32_EOF) return 0;
        c->cluster = next;
    }
    if (n % 16 == 0 && (!IS_CLUSTER(c->cluster) || ata_read_sector(cluster_lba(c->cluster) + in / 16, c->buf) != 0)) return -ZX_EIO;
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

/* name verilirse o adlı (uzun ad ya da takma ad), NULL ise index'inci girdi.
 * 1: bulundu, 0: yok, -ZX_EIO */
static int dir_find(uint32_t dir, const char *name, uint32_t index, dir_item_t *it) {
    dir_cur_t c = { .cluster = dir_start(dir) };
    fat32_dir_entry_t *e;
    lfn_t l;
    int r;
    l.total = l.left = 0;
    while ((r = dir_next(&c, &e)) == 1) {
        if (!e->name[0]) return 0;
        if ((uint8_t)e->name[0] == 0xE5) { l.total = 0; continue; }
        if ((e->attr & 0x3F) == FAT_ATTR_LFN) { lfn_take(&l, (const uint8_t *)e); continue; }
        if (e->attr & FAT_ATTR_VOLUME_ID) { l.total = 0; continue; }

        char alias[13];
        uint32_t extra = l.total && !l.left && l.sum == short_sum(e->name) ? l.total : 0;
        l.total = 0;
        short_to_name(e, alias);
        if (!extra || extra > LFN_MAX || units_to_utf8(l.u, (int)extra * LFN_UNITS, it->name) < 0) name_copy(it->name, alias);
        if (name ? !name_eq(it->name, name) && !name_eq(alias, name) : index-- != 0) continue;
        it->e     = *e;
        it->slot  = c.slot - 1 - extra;
        it->count = extra + 1;
        return 1;
    }
    return r;
}

/* slot'tan başlayarak n girdi yazar; src NULL ise siler. Dizin o kadar uzun olmalı. */
static int dir_put(uint32_t dir, uint32_t slot, uint32_t n, const fat32_dir_entry_t *src) {
    uint32_t c = dir_start(dir), per = slots_per_cluster(), pos = slot % per;
    uint8_t buf[512];
    for (uint32_t i = slot / per; i && IS_CLUSTER(c); i--) c = chain_next(c);
    while (n) {
        if (pos == per) { c = chain_next(c); pos = 0; }
        if (!IS_CLUSTER(c)) return -ZX_EIO;
        uint32_t lba = cluster_lba(c) + pos / 16;
        if (ata_read_sector(lba, buf) != 0) return -ZX_EIO;
        do {
            fat32_dir_entry_t *d = (fat32_dir_entry_t *)(buf + pos % 16 * 32);
            if (src) *d = *src++;
            else d->name[0] = (char)0xE5;
            pos++;
            n--;
        } while (n && pos % 16);
        if (ata_write_sector(lba, buf) != 0) return -ZX_EIO;
    }
    return 0;
}

/* Art arda n boş girdi; gerekirse dizini uzatır */
static int dir_reserve(uint32_t dir, uint32_t n, uint32_t *slot) {
    dir_cur_t c = { .cluster = dir_start(dir) };
    fat32_dir_entry_t *e;
    uint32_t run = 0;
    int r, ended = 0;
    while ((r = dir_next(&c, &e)) == 1) {
        if (!e->name[0]) ended = 1;               /* buradan sonrası hiç kullanılmadı */
        run = ended || (uint8_t)e->name[0] == 0xE5 ? run + 1 : 0;
        if (run == n) { *slot = c.slot - n; return 0; }
    }
    if (r < 0) return r;
    if (c.slot >= DIR_SLOTS_MAX) return -ZX_ENOSPC;
    *slot = c.slot - run;
    for (; run < n; run += slots_per_cluster()) if ((r = next_or_extend(&c.cluster)) < 0) return r;
    return 0;
}

/* Uzun ad için dizinde kullanılmayan takma ad: RAPOR2~1.TXT; dördü doluysa RA1F3C~1.TXT */
static int make_alias(uint32_t dir, const char *name, fat32_dir_entry_t *e) {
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
        int r = dir_find(dir, alias, 0, &it);
        if (r <= 0) return r;
    }
    return -ZX_EEXIST;
}

/* e'yi (ad alanları dışında dolu) verilen adla dizine ekler */
static int dir_add(uint32_t dir, const char *name, fat32_dir_entry_t e) {
    fat32_dir_entry_t set[LFN_MAX + 1];
    uint32_t n = 0, slot;
    int r;
    if (!short_from_name(name, &e)) {
        uint16_t u[LFN_MAX * LFN_UNITS];
        int len = utf8_to_units(name, u, LFN_MAX * LFN_UNITS);
        if (len <= 0) return -ZX_EINVAL;
        if ((r = make_alias(dir, name, &e)) < 0) return r;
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
    if ((r = dir_reserve(dir, n + 1, &slot)) < 0) return r;
    return dir_put(dir, slot, n + 1, set);
}

static int update_entry(const fat32_real_file_t *f) {
    dir_item_t it;
    int r = dir_find(f->entry_dir_cluster, f->name, 0, &it);
    if (r <= 0) return -ZX_EIO;
    it.e.file_size = f->size;
    set_cluster(&it.e, f->first_cluster);
    return dir_put(f->entry_dir_cluster, it.slot + it.count - 1, 1, &it.e);
}

/* ── Dosya okuma / yazma ────────────────────────────────────────────────── */

static int32_t file_read_nl(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    fat32_real_file_t *file = node ? (fat32_real_file_t *)node->device_data : NULL;
    if (!file || !buffer) return -ZX_EINVAL;
    if (offset >= file->size) return 0;
    if (size > file->size - offset) size = file->size - offset;
    if (!size) return 0;

    uint32_t csize = g_bpb.sectors_per_cluster * 512u, index = offset / csize, at = 0;
    uint32_t c = file->first_cluster, done = 0;
    uint8_t  sec[512];
    if (file->pos_cluster && file->pos_index <= index) { c = file->pos_cluster; at = file->pos_index; }
    for (; at < index && IS_CLUSTER(c); at++) c = chain_next(c);
    while (IS_CLUSTER(c)) {                           /* boyut zincirden uzunsa kayıt bozuktur */
        uint32_t in = (offset + done) % csize, n = 512 - in % 512;
        if (n > size - done) n = size - done;
        if (n == 512) {
            /* Tam sektörler ara tampona uğramaz; diskte bitişik cluster'lar tek komutla okunur */
            uint32_t lba = cluster_lba(c) + in / 512, have = g_bpb.sectors_per_cluster - in / 512;
            uint32_t want = (size - done) / 512;
            if (want > 256) want = 256;
            for (; have < want && chain_next(c) == c + 1; have += g_bpb.sectors_per_cluster) { c++; index++; }
            if (have > want) have = want;
            if (ata_read_sectors(lba, have, buffer + done) != 0) return done ? (int32_t)done : -ZX_EIO;
            n = have * 512;
        } else {
            if (ata_read_sector(cluster_lba(c) + in / 512, sec) != 0) return done ? (int32_t)done : -ZX_EIO;
            for (uint32_t i = 0; i < n; i++) buffer[done + i] = sec[in % 512 + i];
        }
        file->pos_index   = index;
        file->pos_cluster = c;
        done += n;
        if (done == size) return (int32_t)done;
        if ((offset + done) % csize == 0) { c = chain_next(c); index++; }
    }
    return done ? (int32_t)done : -ZX_EIO;
}

static int32_t file_write_nl(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    fat32_real_file_t *file = node ? (fat32_real_file_t *)node->device_data : NULL;
    if (!buffer) return -ZX_EINVAL;
    if (size == 0) return 0;
    /* Silinmiş dosyaya yazılmaz: aynı adla açılan yeni dosyanın dizin kaydı bozulurdu */
    if (!file || !file->in_use) return -ZX_EIO;
    /* Diske hiç sığmayacak bir ofset, boş alanın tamamını boşuna ayırtırdı */
    if ((uint64_t)offset + size > fat32_total_bytes()) return -ZX_ENOSPC;

    uint32_t csize = g_bpb.sectors_per_cluster * 512u, done = 0;
    uint8_t  sec[512];
    int r = 0;
    if (!file->first_cluster) {
        if ((r = alloc_cluster(&file->first_cluster)) < 0) return r;
        node->inode = file->first_cluster;
    }
    uint32_t c = file->first_cluster;
    for (uint32_t i = offset / csize; i && r == 0; i--) r = next_or_extend(&c);
    while (r == 0) {
        uint32_t in = (offset + done) % csize, lba = cluster_lba(c) + in / 512, n = 512 - in % 512;
        if (n > size - done) n = size - done;
        if (!IS_CLUSTER(c) || ata_read_sector(lba, sec) != 0) { r = -ZX_EIO; break; }   /* çöpü geri yazma */
        for (uint32_t i = 0; i < n; i++) sec[in % 512 + i] = buffer[done + i];
        if (ata_write_sector(lba, sec) != 0) { r = -ZX_EIO; break; }
        done += n;
        if (done == size) break;
        if ((offset + done) % csize == 0) r = next_or_extend(&c);
    }
    if (done && offset + done > file->size) node->length = file->size = offset + done;
    /* Hiç yazılamasa da ilk cluster kayda geçmeli, yoksa sahipsiz kalır */
    int u = update_entry(file);
    if (u < 0) return u;
    return done ? (int32_t)done : r;
}

/* Dosyayı 0 bayta indir: ilk cluster kalır (kayıt hep geçerli bir zincire işaret
 * eder), gerisi boşaltılır. Önce dizin kaydı güncellenir. */
static int truncate_nl(vfs_node_t *node) {
    fat32_real_file_t *file = (fat32_real_file_t *)node->device_data;
    if (!file || !file->in_use) return -ZX_EIO;
    if (file->size == 0) return 0;
    file->size = file->pos_cluster = 0;
    node->length = 0;
    int r = update_entry(file);
    if (r < 0 || !IS_CLUSTER(file->first_cluster)) return r;
    uint32_t rest = chain_next(file->first_cluster);
    if (write_fat(file->first_cluster, FAT32_EOF) != 0 || zero_cluster(file->first_cluster) != 0) return -ZX_EIO;
    free_chain(rest);
    return 0;
}

/* ── Düğüm önbelleği ────────────────────────────────────────────────────── */

static vfs_node_ops_t g_fat32_file_ops, g_fat32_dir_ops;

/* Önbellekte (üst dizin, isim) anahtarıyla canlı bir slot arar */
static int find_slot(uint32_t dir, const char *name) {
    for (uint32_t i = 0; i < g_fat32_node_count; i++)
        if (g_fat32_files[i].in_use && g_fat32_files[i].entry_dir_cluster == dir && name_eq(g_fat32_files[i].name, name)) return (int)i;
    return -1;
}

static vfs_node_t *get_vnode(const dir_item_t *it, uint32_t dir) {
    /* Anahtar: cluster değil (boş dosyaların hepsinde 0'dır) üst dizin + isim */
    int s = find_slot(dir, it->name);
    if (s >= 0) {
        g_fat32_files[s].last_used = ++g_fat32_use_clock;
        return &g_fat32_vnodes[s];
    }
    /* Önce silinmiş ve açık FD'si kalmamış bir slotu geri kazan */
    for (uint32_t i = 0; i < g_fat32_node_count && s < 0; i++)
        if (!g_fat32_files[i].in_use && g_fat32_files[i].open_count == 0) s = (int)i;
    if (s < 0 && g_fat32_node_count < FAT32_MAX_NODES) s = (int)g_fat32_node_count++;
    /* Havuz dolu: açık olmayan en eski kaydı at (yalnızca önbellektir; diskte duruyor) */
    for (uint32_t i = 0, full = s < 0; full && i < g_fat32_node_count; i++)
        if (g_fat32_files[i].open_count == 0 && (s < 0 || g_fat32_files[i].last_used < g_fat32_files[s].last_used)) s = (int)i;
    if (s < 0) {
        kwarn("fat32", "vnode pool exhausted: %u files open", (uint32_t)FAT32_MAX_NODES);
        return NULL;
    }
    fat32_real_file_t *f = &g_fat32_files[s];
    vfs_node_t *v = &g_fat32_vnodes[s];
    int is_dir = (it->e.attr & FAT_ATTR_DIRECTORY) != 0;
    name_copy(f->name, it->name);
    f->first_cluster     = entry_cluster(&it->e);
    f->size              = it->e.file_size;
    f->entry_dir_cluster = dir;
    f->in_use            = 1;
    f->open_count        = 0;
    f->pos_cluster       = 0;
    f->last_used         = ++g_fat32_use_clock;
    name_copy(v->name, it->name);
    v->flags       = is_dir ? VFS_DIRECTORY : VFS_FILE;
    v->inode       = f->first_cluster;
    v->length      = f->size;
    v->ops         = is_dir ? &g_fat32_dir_ops : &g_fat32_file_ops;
    v->device_data = f;
    return v;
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

static int make_nl(uint32_t dir, const char *name, int is_dir) {
    dir_item_t it;
    uint32_t c;
    int r = check_name(name);
    if (r < 0) return r;
    if ((r = dir_find(dir, name, 0, &it)) != 0) return r < 0 ? r : -ZX_EEXIST;
    if ((r = alloc_cluster(&c)) < 0) return r;

    fat32_dir_entry_t e;
    for (int i = 0; i < 32; i++) ((uint8_t *)&e)[i] = 0;
    e.attr = is_dir ? FAT_ATTR_DIRECTORY : FAT_ATTR_ARCHIVE;
    e.creation_date = e.write_date = (1 << 5) | 1;
    set_cluster(&e, c);
    if (is_dir) {
        fat32_dir_entry_t dots[2] = { e, e };
        for (int i = 0; i < 11; i++) { dots[0].name[i] = i < 1 ? '.' : ' '; dots[1].name[i] = i < 2 ? '.' : ' '; }
        set_cluster(&dots[1], dir == g_bpb.root_cluster ? 0 : dir);
        r = dir_put(c, 0, 2, dots);
    }
    if (r == 0) r = dir_add(dir, name, e);
    if (r < 0) { free_chain(c); return r; }
    kdbg("fat32", "created %s '%s' (cluster %u)", is_dir ? "dir" : "file", name, c);
    return 0;
}

/* 1: boş, 0: dolu, -ZX_EIO */
static int dir_is_empty(uint32_t dir) {
    dir_item_t it;
    int r = 0;
    for (uint32_t i = 0; (r = dir_find(dir, NULL, i, &it)) == 1; i++) if (!is_dots(it.name)) return 0;
    return r < 0 ? r : 1;
}

static int remove_nl(uint32_t dir, const char *name, int want_dir) {
    dir_item_t it;
    if (is_dots(name)) return -ZX_EINVAL;       /* dizin yapısının parçası */
    int r = dir_find(dir, name, 0, &it);
    if (r <= 0) return r < 0 ? r : -ZX_ENOENT;
    int is_dir = (it.e.attr & FAT_ATTR_DIRECTORY) != 0;
    uint32_t c = entry_cluster(&it.e);
    if (is_dir != want_dir) return is_dir ? -ZX_EISDIR : -ZX_ENOTDIR;
    if (is_dir && (r = dir_is_empty(c)) <= 0) return r < 0 ? r : -ZX_ENOTEMPTY;
    if ((r = dir_put(dir, it.slot, it.count, NULL)) < 0) return r;
    free_chain(c);

    /* Önbellekteki slotu geçersiz kıl; açık FD kalmadığında yeniden kullanılabilir */
    int s = find_slot(dir, it.name);
    if (s >= 0) {
        g_fat32_vnodes[s].inode = g_fat32_vnodes[s].length = 0;
        g_fat32_files[s].first_cluster = g_fat32_files[s].size = g_fat32_files[s].pos_cluster = 0;
        g_fat32_files[s].in_use = 0;
    }
    kdbg("fat32", "deleted '%s'", name);
    return 0;
}

/* Önce yeni girdi, sonra ".." yazılır, eski girdi en son silinir: arada elektrik
 * kesilirse dosya kaybolmaz, iki yerde görünür. */
static int rename_nl(uint32_t from, const char *on, uint32_t to, const char *nn) {
    dir_item_t it, other;
    int r = check_name(nn);
    if (is_dots(on)) return -ZX_EINVAL;
    if (r < 0) return r;
    if ((r = dir_find(from, on, 0, &it)) <= 0) return r < 0 ? r : -ZX_ENOENT;
    if ((r = dir_find(to, nn, 0, &other)) < 0) return r;
    if (r == 1 && (from != to || other.slot != it.slot)) return -ZX_EEXIST;      /* kendisiyse yalnızca harfleri değişir */

    uint32_t self = entry_cluster(&it.e);
    int is_dir = (it.e.attr & FAT_ATTR_DIRECTORY) != 0;
    if (is_dir) {                                       /* dizin kendi altına taşınamaz */
        uint32_t c = to;
        for (int depth = 0; c != g_bpb.root_cluster && c != 0; depth++) {
            if (c == self || depth > 128) return -ZX_EINVAL;
            if (dir_find(c, "..", 0, &other) != 1) return -ZX_EIO;
            c = entry_cluster(&other.e);
        }
    }

    fat32_dir_entry_t moved = it.e;
    if (from == to && it.count == 1 && short_from_name(nn, &moved)) {
        if ((r = dir_put(from, it.slot, 1, &moved)) < 0) return r;               /* tek sektör: bölünmez */
    } else {
        if ((r = dir_add(to, nn, it.e)) < 0) return r;
        if (is_dir && from != to) {
            if (dir_find(self, "..", 0, &other) != 1) return -ZX_EIO;
            set_cluster(&other.e, to == g_bpb.root_cluster ? 0 : to);
            if ((r = dir_put(self, other.slot, 1, &other.e)) < 0) return r;
        }
        if ((r = dir_put(from, it.slot, it.count, NULL)) < 0) return r;
    }

    /* Açık fd'ler çalışmaya devam etsin: önbellek kaydı yeni yere taşınır */
    int s = find_slot(from, it.name);
    if (s >= 0) {
        g_fat32_files[s].entry_dir_cluster = to;
        name_copy(g_fat32_files[s].name, nn);
        name_copy(g_fat32_vnodes[s].name, nn);
    }
    kdbg("fat32", "renamed '%s' -> '%s'", it.name, nn);
    return 0;
}

/* ── VFS giriş noktaları (hepsi kilitli) ────────────────────────────────── */

static vfs_node_t *op_finddir(vfs_node_t *node, const char *name) {
    dir_item_t it;
    if (!node) return NULL;
    fat_lock();
    vfs_node_t *r = dir_find(node->inode, name, 0, &it) == 1 ? get_vnode(&it, node->inode) : NULL;
    fat_unlock();
    return r;
}

static struct dirent *op_readdir(vfs_node_t *node, uint32_t index) {
    static struct dirent de;
    dir_item_t it;
    if (!node) return NULL;
    fat_lock();
    int r = dir_find(node->inode, NULL, index, &it);
    if (r == 1) {
        name_copy(de.name, it.name);
        de.ino = entry_cluster(&it.e);
    }
    fat_unlock();
    return r == 1 ? &de : NULL;
}

static int32_t op_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    fat_lock();
    int32_t r = file_read_nl(node, offset, size, buffer);
    fat_unlock();
    return r;
}

static int32_t op_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    fat_lock();
    int32_t r = file_write_nl(node, offset, size, buffer);
    fat_unlock();
    return r;
}

static int op_truncate(vfs_node_t *node) {
    fat_lock();
    int r = truncate_nl(node);
    fat_unlock();
    return r;
}

static int op_make(vfs_node_t *dir, const char *name, int is_dir) {
    fat_lock();
    int r = make_nl(dir->inode, name, is_dir);
    fat_unlock();
    return r;
}

static int op_remove(vfs_node_t *dir, const char *name, int want_dir) {
    fat_lock();
    int r = remove_nl(dir->inode, name, want_dir);
    fat_unlock();
    return r;
}

static int op_create(vfs_node_t *dir, const char *name) { return op_make(dir, name, 0); }
static int op_mkdir(vfs_node_t *dir, const char *name)  { return op_make(dir, name, 1); }
static int op_unlink(vfs_node_t *dir, const char *name) { return op_remove(dir, name, 0); }
static int op_rmdir(vfs_node_t *dir, const char *name)  { return op_remove(dir, name, 1); }

static int op_rename(vfs_node_t *od, const char *on, vfs_node_t *nd, const char *nn) {
    fat_lock();
    int r = rename_nl(od->inode, on, nd->inode, nn);
    fat_unlock();
    return r;
}

static vfs_node_ops_t g_fat32_file_ops = {
    .read = op_read, .write = op_write, .truncate = op_truncate, .open = node_open, .close = node_close,
};

static vfs_node_ops_t g_fat32_dir_ops = {
    .finddir = op_finddir, .readdir = op_readdir, .create = op_create, .mkdir = op_mkdir, .unlink = op_unlink,
    .rmdir = op_rmdir, .rename = op_rename, .open = node_open, .close = node_close,
};

/* ── Bağlama ────────────────────────────────────────────────────────────── */

static vfs_node_t g_fat32_root_node = { .name = "fat", .flags = VFS_DIRECTORY, .ops = &g_fat32_dir_ops };

/* FSInfo'daki boş alan sayacını tutmuyoruz: "bilinmiyor" yazılır, Linux ve Windows
 * diski açınca kendisi sayar. Eski değer bırakılsaydı yanlış boş alan gösterirlerdi. */
static void reset_fsinfo(void) {
    uint8_t s[512];
    uint32_t *w = (uint32_t *)s, lba = FAT32_VOLUME_START_LBA + g_bpb.fs_info_sector;
    if (!g_bpb.fs_info_sector || g_bpb.fs_info_sector >= g_bpb.reserved_sector_count || ata_read_sector(lba, s) != 0) return;
    if (w[0] != 0x41615252 || w[121] != 0x61417272 || w[122] == 0xFFFFFFFF) return;
    w[122] = w[123] = 0xFFFFFFFF;
    if (ata_write_sector(lba, s) != 0) kwarn("fat32", "cannot update FSInfo sector");
}

void fat32_init(void) {
    uint8_t sec[512] __attribute__((aligned(4)));
    g_fat32_node_count = 0;
    g_fat_cache_lba    = 0;

    if (ata_read_sector(FAT32_VOLUME_START_LBA, sec) != 0) {
        kerr("fat32", "cannot read boot sector (LBA %u); /disk/fat0 not mounted", FAT32_VOLUME_START_LBA);
        return;
    }
    for (uint32_t i = 0; i < sizeof(fat32_bpb_t); i++) ((uint8_t *)&g_bpb)[i] = sec[i];

    uint32_t meta = g_bpb.reserved_sector_count + g_bpb.num_fats * g_bpb.fat_size_32;
    if (g_bpb.bytes_per_sector != 512 || !g_bpb.sectors_per_cluster || !g_bpb.num_fats || !g_bpb.fat_size_32 ||
        g_bpb.fat_size_32 > 0x200000 || meta >= g_bpb.total_sectors_32) {
        kerr("fat32", "unsupported volume (bytes/sector=%u, sectors/cluster=%u)", g_bpb.bytes_per_sector, g_bpb.sectors_per_cluster);
        return;
    }
    if (g_bpb.total_sectors_32 > ata_get_sector_count() - FAT32_VOLUME_START_LBA)
        kwarn("fat32", "volume (%u sectors) is larger than the disk", g_bpb.total_sectors_32);

    g_first_fat_lba  = FAT32_VOLUME_START_LBA + g_bpb.reserved_sector_count;
    g_first_data_lba = FAT32_VOLUME_START_LBA + meta;
    g_total_clusters = (g_bpb.total_sectors_32 - meta) / g_bpb.sectors_per_cluster;
    if (g_total_clusters > g_bpb.fat_size_32 * 128 - 2) g_total_clusters = g_bpb.fat_size_32 * 128 - 2;
    reset_fsinfo();

    g_fat32_root_node.inode = g_bpb.root_cluster;
    vfs_register_mount("/disk/fat0", &g_fat32_root_node);

    kinfo("fat32", "/disk/fat0 mounted: %u MB, %u clusters x %u B",
          fat32_total_bytes() / (1024 * 1024), g_total_clusters, g_bpb.sectors_per_cluster * 512);
}

uint32_t fat32_total_bytes(void) {
    return g_total_clusters * g_bpb.sectors_per_cluster * 512u;
}
