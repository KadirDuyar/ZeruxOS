/* =============================================================================
 * ZeruX libc — malloc / free / calloc / realloc
 * =============================================================================
 * Büyük istek kendi mmap bölgesidir, free onu hemen geri verir. Küçükler 48 boy sınıfına
 * yuvarlanır; her sınıfın blokları kendi parçalarından (span) kesilir, boşalan parça geri
 * verilir. Her thread son bıraktığı blokları kendinde tutar, havuz kilidine yalnızca bu
 * önbellek dolunca ya da boşalınca girer.
 */
#include "syscall.h"
#include "string.h"
#include "stdlib.h"
#include <pthread.h>
#include <sys/mman.h>

#define CLASSES    48
#define SMALL_MAX  131072u           /* bundan büyüğü kendi bölgesinde; altında sayfaları yeniden doldurmak blok başına 0,3 ms tutuyor */
#define SPAN_MIN   16384u
#define SPARES     8                 /* programın elinde tutulan boş parça */
#define PAGE_UP(n) (((n) + 4095u) & ~(size_t)4095)

/* Her bloğun önünde durur; yük 16'ya hizalı kalır */
typedef struct block {
    uint32_t seal;                   /* öteki alanlar, adres ve durumdan: üzerine yazılan ya da iki kez bırakılan blok tanınır */
    uint32_t span;                   /* parçanın başına uzaklık; 0: kendi bölgesi */
    union { size_t size; struct block *next; };      /* kullanımda: yükün boyu, boşta: sonraki boş blok */
} __attribute__((aligned(16))) block_t;

typedef struct span {
    struct span *next, *prev;
    block_t     *free;
    uint32_t     used, made, total;  /* verilmiş, şimdiye dek kesilmiş, sığan blok */
    int          listed;
} __attribute__((aligned(16))) span_t;

static struct pool { int lock; span_t *open; } g_pool[CLASSES];      /* open: boş yeri olabilen parçalar */
/* Son boşalan parçalar: sınırda alıp bırakan program her seferinde kernel'e girmesin */
static struct { int lock; uint32_t oldest; struct { span_t *s; size_t len; } at[SPARES]; } g_spare;
/* .tdata: program yalnız sıfırlı __thread değişkenleri taşırsa bağlayıcı kalıba (__tls_start) yer ayırmaz, .bss ile üst üste gelir */
static __thread struct { block_t *head; uint16_t count, limit; } t_cache[CLASSES] __attribute__((section(".tdata")));

enum { USED = 0x4D414C43, FREE = 0x46524545 };

void *sbrk(int increment) {
    intptr_t r = syscall1(SYS_SBRK, increment);
    if (r == -1) { errno = ENOMEM; return (void *)-1; }
    return (void *)r;
}

static uint32_t seal_of(const block_t *b, uint32_t state) {
    uint64_t v = b->size;
    return state ^ (uint32_t)((uintptr_t)b >> 4) ^ b->span * 0x9E3779B1u ^ (uint32_t)v ^ (uint32_t)(v >> 32);
}

/* 128'e dek 16'şar, sonra her iki kat arasında dört boy: 160, 192, 224, 256, 320 ... 131072 */
static uint32_t class_of(uint32_t n) {
    if (n <= 128) return (n - 1) / 16;
    uint32_t top = 31u - (uint32_t)__builtin_clz(n - 1);
    return (top - 6) * 4 + ((n - 1) >> (top - 2));
}
static uint32_t class_size(uint32_t c) { return c < 8 ? (c + 1) * 16 : (5 + c % 4) << (c / 4 + 3); }

/* Bir thread'in bu sınıftan elinde tutacağı en çok blok. Önbellek boşaldıkça sınır dörde katlanır, doldukça
 * yarılanır: alıp bırakan kilitsiz çalışır, topluca bırakanın elinde parçaları ayakta tutan blok kalmaz.
 * 8 KB'tan büyüğü tutulmaz: thread başına bir megabaytı aşardı */
static uint32_t cache_limit(uint32_t size, uint32_t limit) {
    uint32_t max = size <= 512 ? 32 : size > 8192 ? 0 : 16384 / size, min = max < 4 ? max : 4;
    return limit > max ? max : limit < min ? min : limit;
}

/* En az dört blok; büyüklerde tek blok: dokunulmasa da parçanın tamamı boş RAM'den düşülür */
static size_t span_len(uint32_t size) {
    size_t n = PAGE_UP(sizeof(span_t) + (size > 16384 ? 1 : 4) * (sizeof(block_t) + size));
    return n < SPAN_MIN ? SPAN_MIN : n;
}

static void *map(size_t len) {
    void *p = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}

/* Kernel'in bölge listesi doluysa adres kalır, RAM yine geri gider */
static void unmap(void *p, size_t len) { if (munmap(p, len) < 0) madvise(p, len, MADV_DONTNEED); }

static span_t *span_get(size_t len) {
    span_t *s = 0;
    __lock(&g_spare.lock);
    for (int i = 0; i < SPARES && !s; i++) {
        if (g_spare.at[i].len != len) continue;
        s = g_spare.at[i].s;
        g_spare.at[i].len = 0;
    }
    __unlock(&g_spare.lock);
    return s ? s : map(len);
}

static void span_put(span_t *s, size_t len) {
    uint32_t i = 0;
    __lock(&g_spare.lock);
    while (i < SPARES && g_spare.at[i].len) i++;
    if (i == SPARES) i = g_spare.oldest++ % SPARES;
    span_t *old = g_spare.at[i].s;
    size_t old_len = g_spare.at[i].len;
    g_spare.at[i].s = s;
    g_spare.at[i].len = len;
    __unlock(&g_spare.lock);
    if (old_len) unmap(old, old_len);
}

/* ── Havuz: kilit tutulurken çağrılır ───────────────────────────────────── */

static void span_list(struct pool *p, span_t *s) {
    s->next = p->open;
    s->prev = 0;
    if (p->open) p->open->prev = s;
    p->open = s;
    s->listed = 1;
}

static void span_unlist(struct pool *p, span_t *s) {
    if (s->next) s->next->prev = s->prev;
    if (s->prev) s->prev->next = s->next; else p->open = s->next;
    s->listed = 0;
}

static block_t *span_take(span_t *s, uint32_t size) {
    block_t *b = s->free;
    if (b && b->seal != seal_of(b, FREE)) b = s->free = 0;      /* üzerine yazılmış: zincirin kalanına güvenilmez */
    if (b) {
        s->free = b->next;
    } else {
        if (s->made == s->total) return 0;
        b = (block_t *)((char *)(s + 1) + s->made++ * (sizeof(block_t) + size));
        b->span = (uint32_t)((char *)b - (char *)s);
    }
    s->used++;
    return b;
}

/* ── Thread önbelleği ile havuz arası ───────────────────────────────────── */

/* Boş önbelleği yarısına dek (önbelleksiz sınıfta tek blokla) doldurur; 0: bellek yok */
static int refill(uint32_t c) {
    struct pool *p = &g_pool[c];
    uint32_t size = class_size(c), limit = cache_limit(size, t_cache[c].limit * 4u), want = limit ? limit / 2 : 1, got = 0;
    block_t *head = 0;
    __lock(&p->lock);
    while (got < want) {
        span_t *s = p->open;
        if (!s) {
            if (got) break;
            size_t len = span_len(size);
            if (!(s = span_get(len))) break;
            s->free = 0;
            s->used = s->made = 0;
            s->total = (uint32_t)(len - sizeof(span_t)) / (uint32_t)(sizeof(block_t) + size);
            span_list(p, s);
        }
        block_t *b = span_take(s, size);
        if (!b) { span_unlist(p, s); continue; }
        b->next = head;
        b->seal = seal_of(b, FREE);
        head = b;
        got++;
    }
    __unlock(&p->lock);
    t_cache[c].head = head;
    t_cache[c].count = (uint16_t)got;
    t_cache[c].limit = (uint16_t)limit;
    return got != 0;
}

/* Zinciri parçalarına geri koyar */
static void give_back(uint32_t c, block_t *b) {
    struct pool *p = &g_pool[c];
    __lock(&p->lock);
    for (block_t *next; b && b->seal == seal_of(b, FREE); b = next) {
        next = b->next;
        span_t *s = (span_t *)((char *)b - b->span);
        b->next = s->free;
        b->seal = seal_of(b, FREE);
        s->free = b;
        if (!s->listed) span_list(p, s);
        if (--s->used) continue;
        span_unlist(p, s);
        span_put(s, span_len(class_size(c)));
    }
    __unlock(&p->lock);
}

void __malloc_thread_end(void) {
    for (uint32_t c = 0; c < CLASSES; c++) {
        if (t_cache[c].head) give_back(c, t_cache[c].head);
        t_cache[c].head = 0;
        t_cache[c].count = 0;
    }
}

/* ── Arayüz ─────────────────────────────────────────────────────────────── */

void *malloc(size_t n) {
    if (n == 0) return 0;
    block_t *b;
    if (n > SMALL_MAX) {
        size_t len = PAGE_UP(n + sizeof(block_t));
        if (len < n) { errno = ENOMEM; return 0; }
        if (!(b = map(len))) return 0;
        b->size = len - sizeof(block_t);
    } else {
        uint32_t c = class_of((uint32_t)n);
        b = t_cache[c].head;
        if (!b || b->seal != seal_of(b, FREE)) {
            if (!refill(c)) return 0;
            b = t_cache[c].head;
        }
        t_cache[c].head = b->next;
        t_cache[c].count--;
        b->size = class_size(c);
    }
    b->seal = seal_of(b, USED);
    return b + 1;
}

void free(void *p) {
    if (!p) return;
    block_t *b = (block_t *)p - 1;
    if (((uintptr_t)p & 15) || !__sync_bool_compare_and_swap(&b->seal, seal_of(b, USED), 0)) return;   /* bozuk veya çift free: yok say */
    if (!b->span) { unmap(b, b->size + sizeof(block_t)); return; }

    uint32_t c = class_of((uint32_t)b->size), keep = cache_limit((uint32_t)b->size, t_cache[c].limit) / 2;
    b->next = t_cache[c].head;
    b->seal = seal_of(b, FREE);
    t_cache[c].head = b;
    if (++t_cache[c].count <= keep * 2) return;
    block_t *rest = b, *last = 0;
    uint32_t i = 0;
    for (; i < keep && rest->seal == seal_of(rest, FREE); i++) { last = rest; rest = rest->next; }     /* en son bırakılanlar kalır */
    if (last) {
        last->next = 0;
        last->seal = seal_of(last, FREE);
    } else {
        t_cache[c].head = 0;
    }
    t_cache[c].count = (uint16_t)i;
    t_cache[c].limit = (uint16_t)keep;
    give_back(c, rest);
}

void *calloc(size_t count, size_t size) {
    size_t n = count * size;
    if (size && n / size != count) { errno = ENOMEM; return 0; }
    void *p = malloc(n);
    if (p && n <= SMALL_MAX) memset(p, 0, n);                   /* büyük blok kernel'den sıfırlı gelir */
    return p;
}

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    if (n == 0) { free(p); return 0; }
    block_t *b = (block_t *)p - 1;
    if (((uintptr_t)p & 15) || b->seal != seal_of(b, USED)) return 0;
    if (n <= b->size && n >= b->size / 2) return p;
    void *q = malloc(n);
    if (!q) return n <= b->size ? p : 0;
    memcpy(q, p, n < b->size ? n : b->size);
    free(p);
    return q;
}
