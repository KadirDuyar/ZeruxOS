/* =============================================================================
 * malloctest — bellek ayırıcı testi (libc/malloc.c)
 * =============================================================================
 * Kullanım:  malloctest test       (systest de çalıştırır)
 *            malloctest speed      yalnızca süreler
 */
#include "apptest.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"
#include <errno.h>
#include <pthread.h>

#define ALIGNED(p) (((uintptr_t)(p) & 15) == 0)

static int meminfo(const char *key) {
    static char buf[1024];
    int fd = open("/live/meminfo", O_RDONLY), n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    buf[n > 0 ? n : 0] = '\0';
    char *p = strstr(buf, key);
    while (p && *p && (*p < '0' || *p > '9')) p++;
    return p ? atoi(p) : -1;
}
static int free_pages(void) { return meminfo("Free Pages"); }

/* Biten thread'in yığını biraz sonra döner: sayı oturana dek bekle. 'want'a göre eksik kalan sayfa */
static int missing(int want) {
    int v = want - free_pages();
    for (int i = 0, same = 0, old = v; i < 30 && v > 0 && same < 4; i++, old = v) {
        sleep(50);
        v = want - free_pages();
        same = v == old ? same + 1 : 0;
    }
    return v;
}

/* Önceki denemenin yığınları geri dönerken ölçüme başlanmaz: 200 ms değişmeyen sayı */
static int settled_pages(void) {
    int v = free_pages();
    for (int i = 0, same = 0; i < 60 && same < 4; i++) {
        sleep(50);
        int now = free_pages();
        same = now == v ? same + 1 : 0;
        v = now;
    }
    return v;
}

static uint32_t rnd(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

/* Çoğu küçük, arada büyük: programlarınki gibi */
static uint32_t any_size(uint32_t *s) {
    uint32_t k = rnd(s) % 100;
    return 1 + rnd(s) % (k < 70 ? 200 : k < 90 ? 3000 : k < 98 ? 40000 : 300000);
}

/* FAIL'in sebebi: yer verilmedi mi, içerik mi yanlış? */
static int wrong(const char *what, uint32_t n) {
    printf("       %s, boy %u; bos %d sayfa, soz %d\n", what, n, meminfo("Free Pages"), meminfo("Reserved Pages"));
    return 0;
}

/* ── Sınırlar ───────────────────────────────────────────────────────────── */

static void test_edges(void) {
    free(0);
    app_check(!malloc(0) && !calloc(0, 5) && !calloc(5, 0), "malloc: sifir boy bos doner");
    int ok = 1;
    for (int i = 0; i < 6; i++) {
        size_t n = i < 5 ? (size_t)-1 - (size_t)i * 1000 : (size_t)-1 / 2;
        errno = 0;
        ok = ok && !malloc(n) && errno == ENOMEM;
    }
    errno = 0;
    ok = ok && !calloc((size_t)-1 / 4, 8) && errno == ENOMEM && !calloc(8, (size_t)-1 / 4);
#if __SIZEOF_POINTER__ == 8
    ok = ok && !malloc(((size_t)1 << 44) + 16);         /* 32 bite kırpılırsa 16 baytlık blok dönerdi */
#endif
    char *p = malloc(100);
    strcpy(p, "duruyor");
    app_check(ok && !realloc(p, (size_t)-1) && !strcmp(p, "duruyor"), "malloc: dev istek ve carpma tasmasi ENOMEM, realloc eskisini korur");
    app_check(!realloc(p, 0) && (p = realloc(0, 50)) != 0, "realloc: 0 boy birakir, bos adres ayirir");
    free(p);

    /* Her boy: hizalı, tamamı yazılabilir, komşusuna girmez */
    ok = 1;
    for (uint32_t n = 1; ok && n < 400000; n += 1 + n / 40) {
        unsigned char *a = malloc(n), *b = malloc(n), *c = malloc(n);
        ok = a && b && c && ALIGNED(a) && ALIGNED(b) && ALIGNED(c);
        if (!ok) { wrong(a && b && c ? "hizasiz" : "yer verilmedi", n); break; }
        memset(a, 1, n); memset(c, 3, n); memset(b, 2, n);
        ok = a[0] == 1 && a[n - 1] == 1 && c[0] == 3 && c[n - 1] == 3 && b[0] == 2 && b[n - 1] == 2;
        if (!ok) wrong("icerik yanlis", n);
        free(b); free(a); free(c);
    }
    app_check(ok, "malloc: 1 bayttan 400 KB'a her boy 16'ya hizali, komsular karismaz");
    ok = 1;
    for (uint32_t n = 1; ok && n < 200000; n = n * 3 + 1) {
        for (int round = 0; ok && round < 3; round++) {
            unsigned char *a = calloc(n, 1);
            for (uint32_t i = 0; a && ok && i < n; i++) ok = a[i] == 0;
            if (!a || !ok) wrong(a ? "sifir degil" : "yer verilmedi", n);
            if ((ok = ok && a)) memset(a, 0xAA, n);
            free(a);
        }
    }
    app_check(ok, "calloc: kullanilmis bellek de sifirli gelir");
}

/* ── Modelle karşılaştırma ──────────────────────────────────────────────── */

struct slot { unsigned char *p; uint32_t n, seed; };

static void fill(struct slot *s) {
    uint32_t x = s->seed;
    for (uint32_t i = 0; i < s->n; i++) s->p[i] = (unsigned char)(x += 37);
}
static int intact(const struct slot *s, uint32_t n) {
    uint32_t x = s->seed;
    for (uint32_t i = 0; i < n; i++) if (s->p[i] != (unsigned char)(x += 37)) return 0;
    return 1;
}

/* Her bloğun içeriği yalnızca kendi sahibince bilinir: çakışan ya da kaybolan blok hemen görülür. Hata sayısı döner */
static int model(struct slot *s, int slots, int ops, uint32_t seed) {
    int bad = 0;
    for (int i = 0; i < ops; i++) {
        struct slot *k = &s[rnd(&seed) % (uint32_t)slots];
        uint32_t n = any_size(&seed);
        if (k->p && rnd(&seed) % 3 == 0) {
            unsigned char *q = realloc(k->p, n);
            if (!q) { if (!bad++) wrong("realloc yer vermedi", n); continue; }
            k->p = q;
            if (!ALIGNED(q) || !intact(k, n < k->n ? n : k->n)) { if (!bad++) wrong("realloc icerigi yanlis", n); }
        } else if (k->p) {
            if (!intact(k, k->n) && !bad++) wrong("icerik yanlis", k->n);
            free(k->p);
            k->p = 0;
            continue;
        } else if (!(k->p = malloc(n))) { if (!bad++) wrong("yer verilmedi", n); continue; }
        k->n = n;
        k->seed = rnd(&seed);
        fill(k);
    }
    for (int i = 0; i < slots; i++) {
        if (s[i].p) bad += !intact(&s[i], s[i].n);
        free(s[i].p);
        s[i].p = 0;
    }
    return bad;
}

static void test_model(void) {
    static struct slot s[400];
    int t0 = uptime_ms(), bad = model(s, 400, 20000, 1);
    printf("       20.000 islem, %d ms\n", uptime_ms() - t0);
    app_check(!bad, "model: rastgele malloc, realloc, free; icerik hep dogru");
}

/* ── Bozukluk ───────────────────────────────────────────────────────────── */

/* Bozuk adresler derleyiciden gizlenir: uyarmasın, işlemi silmesin */
static void *hide(void *p) { __asm__ volatile ("" : "+r"(p)); return p; }

static void test_corrupt(void) {
    enum { N = 100 };
    static char *p[N];
    char *a = malloc(700), *stale = hide(a);
    free(a);
    free(stale);
    free(stale);
    int ok = 1;
    for (int i = 0; i < N; i++) {
        p[i] = malloc(700);
        for (int k = 0; k < i; k++) ok = ok && p[k] != p[i];
    }
    app_check(ok, "free: cift birakilan blok iki kisiye verilmez");
    free(p[5] + 16);
    free(p[5] + 1);
    memset(p[5], 5, 700);
    char *q = malloc(700);
    app_check(q && q != p[5] + 16 && q != p[5] && !realloc(p[5] + 16, 10), "free: blogun ortasi yok sayilir");
    free(q);

    char *mid = p[50], old[16];
    memcpy(old, mid - 16, 16);
    memset(mid - 16, 0x41, 16);                              /* önceki blok taştı */
    free(mid);
    int refused = !realloc(mid, 2000);
    memcpy(mid - 16, old, 16);
    mid = realloc(mid, 2000);
    app_check(refused && mid, "free, realloc: basligi ezilmis blok reddedilir");
    p[50] = mid;

    /* Bırakılmış bloğun başlığına yazılırsa o blok ve ardındaki zincir bir daha verilmez */
    ok = 1;
    for (int hit = N - 1; ok && hit > 0; hit -= 7) {
        char *spoilt = hide(p[hit]);
        for (int i = 0; i < N; i++) { free(p[i]); if (i == hit) memset(spoilt - 8, 0x42, 8); }
        for (int i = 0; i < N; i++) { p[i] = malloc(700); ok = ok && p[i] && p[i] != spoilt; if (p[i]) memset(p[i], i, 700); }
        for (int i = 0; ok && i < N; i++) ok = p[i][0] == (char)i && p[i][699] == (char)i;
    }
    app_check(ok, "malloc: basligi ezilmis bos blok kullanilmaz, program surer");
    for (int i = 0; i < N; i++) free(p[i]);
}

/* ── Thread'ler ─────────────────────────────────────────────────────────── */

enum { WORKERS = 6, RING = 64, ITEMS = 10000 };
static volatile int g_bad;

static __thread int t_zero[8];       /* ilk değeri olan __thread yok: kalıp yine de sıfır gelmeli */

static void *model_worker(void *arg) {
    for (int i = 0; i < 8; i++) if (t_zero[i]) g_bad = 1;
    struct slot *s = calloc(100, sizeof(*s));
    if (!s || model(s, 100, 3000, 100u + (uint32_t)(uintptr_t)arg)) __sync_fetch_and_add(&g_bad, 1);
    free(s);
    return 0;
}

/* Ayıran ve bırakan ayrı thread: blok halkadan geçer */
static struct { struct slot s[RING]; volatile uint32_t head, tail; } g_ring[2];

static void *maker(void *arg) {
    int id = (int)(intptr_t)arg;
    uint32_t seed = 7u + (uint32_t)id;
    for (uint32_t i = 0; i < ITEMS; i++) {
        while (i - __atomic_load_n(&g_ring[id].tail, __ATOMIC_ACQUIRE) == RING) yield();
        struct slot *s = &g_ring[id].s[i % RING];
        s->n = 1 + rnd(&seed) % (i % 50 ? 600 : 50000);
        s->seed = i;
        if ((s->p = malloc(s->n))) fill(s); else { s->n = 0; g_bad = 1; }
        __atomic_store_n(&g_ring[id].head, i + 1, __ATOMIC_RELEASE);
    }
    return 0;
}

static void *taker(void *arg) {
    int id = (int)(intptr_t)arg;
    for (uint32_t i = 0; i < ITEMS; i++) {
        while (__atomic_load_n(&g_ring[id].head, __ATOMIC_ACQUIRE) == i) yield();
        struct slot *s = &g_ring[id].s[i % RING];
        if (!intact(s, s->n)) g_bad = 1;
        free(s->p);
        __atomic_store_n(&g_ring[id].tail, i + 1, __ATOMIC_RELEASE);
    }
    return 0;
}

/* Aynı bloğu iki thread aynı anda bırakır: yalnızca biri sayılır */
static void *volatile g_twice;
static volatile int g_ready;
static void *freer(void *arg) {
    (void)arg;
    for (int i = 1; i <= 2000; i++) {
        while (__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) < 3 * i - 2) yield();
        free(g_twice);
        __sync_fetch_and_add(&g_ready, 1);
    }
    return 0;
}

static int start(pthread_t *t, void *(*fn)(void *), int arg) {
    if (!pthread_create(t, 0, fn, (void *)(intptr_t)arg)) return 1;
    g_bad = 1;
    return 0;
}

static void test_threads(void) {
    pthread_t t[WORKERS];
    int n = 0;
    g_bad = 0;
    for (int i = 0; i < WORKERS; i++) n += start(&t[n], model_worker, i);
    while (n) pthread_join(t[--n], 0);
    app_check(!g_bad, "thread: 6 thread ayni anda modelle uyumlu");
    g_bad = 0;

    for (int i = 0; i < 2; i++) { n += start(&t[n], maker, i); n += start(&t[n], taker, i); }
    while (n) pthread_join(t[--n], 0);
    app_check(!g_bad, "thread: birinde ayrilan 20.000 blok otekinde birakilir");
    g_bad = 0;

    n += start(&t[n], freer, 0);
    n += start(&t[n], freer, 1);
    for (int i = 1; n == 2 && i <= 2000; i++) {
        g_twice = malloc(48);
        __atomic_store_n(&g_ready, 3 * i - 2, __ATOMIC_RELEASE);
        while (__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) != 3 * i) yield();
        char *a = malloc(48), *b = malloc(48);
        if (!a || a == b) g_bad = 1;
        free(a);
        free(b);
    }
    while (n) pthread_join(t[--n], 0);
    app_check(!g_bad, "thread: ayni blogu iki thread birakirsa bir kez sayilir");
}

/* ── Bellek geri dönüyor mu ─────────────────────────────────────────────── */

enum { BLOCKS = 8000 };
static void *g_all[BLOCKS];

static void *take_all(void *arg) {
    uint32_t seed = 3;
    (void)arg;
    for (int i = 0; i < BLOCKS; i++) {
        uint32_t n = 1 + rnd(&seed) % 1000;
        if (!(g_all[i] = malloc(n))) { g_bad = 1; continue; }
        memset(g_all[i], 1, n);
    }
    return 0;
}

static void drop_all(void) {
    uint32_t seed = 9;
    for (uint32_t i = BLOCKS - 1; i > 0; i--) {              /* karışık sırayla */
        uint32_t k = rnd(&seed) % (i + 1);
        void *x = g_all[i];
        g_all[i] = g_all[k];
        g_all[k] = x;
    }
    for (int i = 0; i < BLOCKS; i++) free(g_all[i]);
}

static void *take_and_drop(void *arg) { take_all(arg); drop_all(); return 0; }

/* Her thread önbelleğinde boş blok bırakıp biter */
static void *leaver(void *arg) {
    void *p[40];
    (void)arg;
    for (int i = 0; i < 40; i++) if ((p[i] = malloc(4000))) memset(p[i], 1, 4000);
    for (int i = 0; i < 40; i++) free(p[i]);
    return 0;
}

static void run(void *(*fn)(void *)) {
    pthread_t t;
    if (start(&t, fn, 0)) pthread_join(t, 0);
}

static void test_return(void) {
    enum { BIG = 4 << 20 };
    g_bad = 0;
    int before = settled_pages();
    char *p = malloc(BIG);
    if (p) memset(p, 1, BIG);
    int used = before - free_pages();
    free(p);
    int lost = missing(before);
    printf("       4 MB blok: %d sayfa kullandi, %d eksik\n", used, lost);
    app_check(p && used >= BIG / 4096 && lost <= 16, "bellek: buyuk blok birakilinca hemen geri doner");

    int kept = 0;
    for (int round = 0; round < 3; round++) {
        if (round) run(take_and_drop); else { run(take_all); used = before - free_pages(); drop_all(); }
        lost = missing(before);
        if (round == 0) kept = lost;
        printf("       8000 kucuk blok: %d eksik\n", lost);
    }
    app_check(!g_bad && used >= 950 && kept <= used / 4, "bellek: karisik sirayla birakilan kucuk bloklar geri doner");
    app_check(lost <= kept + 16, "bellek: yinelenince eksilme buyumez");

    run(leaver);
    int level = before - missing(before);
    for (int i = 0; i < 200; i++) run(leaver);
    lost = missing(level);
    if (lost > 16) printf("       %d sayfa eksik\n", lost);
    app_check(!g_bad && lost <= 16, "bellek: biten 200 thread'in elindeki bloklar kaybolmaz");
}

/* ── Süreler (yalnızca bilgi) ───────────────────────────────────────────── */

static void *small_loop(void *arg) {
    void *p[64] = { 0 };
    uint32_t seed = 5u + (uint32_t)(uintptr_t)arg;
    for (int i = 0; i < 200000; i++) {
        uint32_t k = rnd(&seed) % 64;
        free(p[k]);
        p[k] = malloc(1 + rnd(&seed) % 500);
    }
    for (int i = 0; i < 64; i++) free(p[i]);
    return 0;
}

static int timed(void *(*fn)(void *), int threads) {
    pthread_t t[4];
    int n = 0, t0 = uptime_ms();
    for (int i = 0; i < threads; i++) n += start(&t[n], fn, i);
    while (n) pthread_join(t[--n], 0);
    return uptime_ms() - t0;
}

static void speed(int rounds) {
    printf("       kucuk, 200.000 cift: %d ms; 4 thread'in her biri: %d ms\n", timed(small_loop, 1), timed(small_loop, 4));
    printf("       8000 blok ayir ve karisik birak: %d ms\n", timed(take_and_drop, 1));
    for (uint32_t n = 4096; n <= 1u << 18; n *= 2) {
        int t0 = uptime_ms();
        for (int i = 0; i < rounds; i++) { char *p = malloc(n); if (p) memset(p, i, n); free(p); }
        int touched = uptime_ms() - t0;
        t0 = uptime_ms();
        for (int i = 0; i < rounds; i++) { char *p = malloc(n); if (p) p[0] = 1; free(p); }
        printf("       %u KB, %d kez: %d ms; doldurmadan %d ms\n", n / 1024, rounds, touched, uptime_ms() - t0);
    }
}

int main(int argc, char **argv) {
    int all = argc == 2 && !strcmp(argv[1], "test");
    if (!all && (argc != 2 || strcmp(argv[1], "speed"))) { printf("Usage: malloctest test | speed\n"); return 2; }
    if (all) {
        test_edges();
        test_model();
        test_corrupt();
        test_threads();
        test_return();
    }
    speed(all ? 200 : 2000);
    return g_apptest_fail != 0;
}
