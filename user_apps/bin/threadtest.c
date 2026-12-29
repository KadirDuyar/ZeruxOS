/* =============================================================================
 * threadtest — thread, futex ve TLS testi
 * =============================================================================
 * Kullanım:  threadtest test      (systest de çalıştırır)
 * child-* kipleri: işlemin nasıl bittiğini görmek için kendini alt işlem olarak çalıştırır.
 */
#include "apptest.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>

#define PG 4096

static int meminfo(const char *key) {
    static char buf[1024];
    int fd = open("/live/meminfo", O_RDONLY), n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    buf[n > 0 ? n : 0] = '\0';
    char *p = strstr(buf, key);
    while (p && *p && (*p < '0' || *p > '9')) p++;
    return p ? atoi(p) : -1;
}

/* Biten thread'leri kernel'in toplayıcısı serbest bırakır: sayı oturana dek bekle */
static int settled(const char *key, int want, int slack) {
    int v = 0;
    for (int i = 0; i < 50; i++) {
        v = meminfo(key);
        if (v >= want - slack && v <= want + slack) return 1;
        sleep(100);
    }
    printf("       %s: %d, beklenen %d\n", key, v, want);
    return 0;
}

static int cpus(void) {
    static char buf[1024];
    int fd = open("/live/cpus", O_RDONLY), n = read(fd, buf, sizeof(buf) - 1), count = 1;
    close(fd);
    buf[n > 0 ? n : 0] = '\0';
    for (char *p = buf; (p = strstr(p, "given")); p += 5) count++;
    for (char *p = buf; (p = strstr(p, ": off")); p += 5) count--;
    return count;
}

/* ── Temel ──────────────────────────────────────────────────────────────── */

static __thread int t_num = 7;
static __thread char t_buf[100];

static void *basic(void *arg) {
    int *v = arg, ok = t_num == 7 && t_buf[99] == 0 && errno == 0;
    t_num = v[0];
    t_buf[99] = 1;
    ok = ok && open("/yok", O_RDONLY) < 0 && errno == ENOENT;
    v[1] = ok && getpid() == v[2] && gettid() != getpid() && gettid() == pthread_self()->tid;
    return &v[1];
}

static void test_basic(void) {
    int v[3] = { 42, 0, getpid() };
    void *ret = 0;
    pthread_t t;
    errno = 0;
    app_check(gettid() == getpid(), "thread: ilk thread'in numarasi islemin numarasidir");
    app_check(!pthread_create(&t, 0, basic, v) && !pthread_join(t, &ret) && ret == &v[1] && v[1], "thread: parametre, donus degeri, ayni pid, ayri tid");
    app_check(t_num == 7 && !t_buf[99] && errno == 0, "thread: __thread degiskenleri ve errno her thread'in kendisininki");
}

/* ── Yarış: 200 thread, 10 milyon artırma ───────────────────────────────── */

enum { MANY = 200, ROUNDS = 50000 };
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_c = PTHREAD_COND_INITIALIZER;
static volatile int g_count, g_flag;
/* Yığınlar RAM'den baştan düşülür: 64 MB'lık test makinesine 256 thread ancak küçük yığınla sığar */
static const pthread_attr_t SMALL = { 16 * 1024, 0 };

static void *counter(void *arg) {
    (void)arg;
    for (int i = 0; i < ROUNDS; i++) { pthread_mutex_lock(&g_m); g_count = g_count + 1; pthread_mutex_unlock(&g_m); }
    return 0;
}

static void test_many(void) {
    static pthread_t t[ZX_THREADS_MAX + 1];
    int n = 0, joined = 0, t0 = uptime_ms();
    while (n < MANY && !pthread_create(&t[n], &SMALL, counter, 0)) n++;
    for (int i = 0; i < n; i++) joined += !pthread_join(t[i], 0);
    printf("       %d thread, %d artirma, %d ms\n", n, g_count, uptime_ms() - t0);
    app_check(n == MANY && joined == MANY && g_count == MANY * ROUNDS, "thread: 200 thread mutex ile 10 milyon kez artirir, eksik yok");
}

static void *wait_flag(void *arg) {
    (void)arg;
    pthread_mutex_lock(&g_m);
    while (!g_flag) pthread_cond_wait(&g_c, &g_m);
    pthread_mutex_unlock(&g_m);
    return 0;
}

static void set_flag(void) {
    pthread_mutex_lock(&g_m);
    g_flag = 1;
    pthread_cond_broadcast(&g_c);
    pthread_mutex_unlock(&g_m);
}

static void test_limit(void) {
    static pthread_t t[ZX_THREADS_MAX + 1];
    int n = 0, r = 0;
    g_flag = 0;
    while (n <= ZX_THREADS_MAX && !(r = pthread_create(&t[n], &SMALL, wait_flag, 0))) n++;
    sleep(100);
    set_flag();
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
    app_check(n == ZX_THREADS_MAX - 1 && r == EAGAIN, "thread: islem basina 256 siniri, asinca EAGAIN; broadcast hepsini uyandirir");
}

/* ── Üretici / tüketici ─────────────────────────────────────────────────── */

enum { ITEMS = 20000, RING = 8 };
static struct { pthread_mutex_t m; pthread_cond_t more, room; int ring[RING], head, tail; } g_q;

static void *producer(void *arg) {
    int base = (int)(intptr_t)arg;
    for (int i = 0; i < ITEMS; i++) {
        pthread_mutex_lock(&g_q.m);
        while (g_q.head - g_q.tail == RING) pthread_cond_wait(&g_q.room, &g_q.m);
        g_q.ring[g_q.head++ % RING] = base + i;
        pthread_cond_signal(&g_q.more);
        pthread_mutex_unlock(&g_q.m);
    }
    return 0;
}

static void *consumer(void *arg) {
    unsigned *sum = arg;
    for (int i = 0; i < ITEMS; i++) {
        pthread_mutex_lock(&g_q.m);
        while (g_q.head == g_q.tail) pthread_cond_wait(&g_q.more, &g_q.m);
        *sum += (unsigned)g_q.ring[g_q.tail++ % RING];
        pthread_cond_signal(&g_q.room);
        pthread_mutex_unlock(&g_q.m);
    }
    return 0;
}

static void test_cond(void) {
    pthread_t t[4];
    unsigned sum[2] = { 0, 0 }, want = 0;
    int n = 0;
    for (int i = 0; i < ITEMS; i++) want += (unsigned)(2 * i + 1000000);
    n += !pthread_create(&t[0], 0, producer, 0);
    n += !pthread_create(&t[1], 0, producer, (void *)1000000);
    n += !pthread_create(&t[2], 0, consumer, &sum[0]);
    n += !pthread_create(&t[3], 0, consumer, &sum[1]);
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
    app_check(n == 4 && sum[0] + sum[1] == want, "kosul degiskeni: 2 uretici 2 tuketici, 40.000 is kaybolmaz");

    pthread_mutex_lock(&g_m);
    int t0 = uptime_ms(), r = pthread_cond_timedwait_ms(&g_c, &g_m, 200), took = uptime_ms() - t0;
    pthread_mutex_unlock(&g_m);
    app_check(r == ETIMEDOUT && took >= 190 && took < 2000, "kosul degiskeni: sureli bekleme zamaninda doner");
}

/* ── Futex ──────────────────────────────────────────────────────────────── */

static volatile int g_word;
static volatile int g_woke[2];

static int futex(volatile void *addr, int op, int val, int ms, unsigned bits) {
    struct zx_futex f = { (uintptr_t)addr, (uint32_t)op, (uint32_t)val, ms, bits };
    return (int)syscall1(ZX_SYS_FUTEX, (intptr_t)&f);
}

static void *bit_waiter(void *arg) {
    int i = (int)(intptr_t)arg;
    if (futex(&g_word, ZX_FUTEX_WAIT, 0, 5000, 1u << i) == 0) g_woke[i] = 1;
    return 0;
}

static void test_futex(void) {
    char *none = mmap(0, PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    app_check(futex(&g_word, ZX_FUTEX_WAIT, 1, -1, 1) == -EAGAIN && futex(&g_word, ZX_FUTEX_WAIT, 0, 0, 1) == -ETIMEDOUT &&
              futex(&g_word, ZX_FUTEX_WAKE, 9, 0, 1) == 0, "futex: deger baskaysa uyumaz, sure 0, bekleyen yok");
    app_check(futex((char *)&g_word + 1, ZX_FUTEX_WAIT, 0, 0, 1) == -EFAULT && futex(none, ZX_FUTEX_WAIT, 0, 0, 1) == -EFAULT && futex(0, ZX_FUTEX_WAKE, 1, 0, 1) == -EFAULT &&
              futex(&g_word, 9, 0, 0, 1) == -EINVAL && futex(&g_word, ZX_FUTEX_WAIT, 0, 0, 0) == -EINVAL && syscall1(ZX_SYS_FUTEX, 4) == -EFAULT,
              "futex: egri, kapali ve bos adres, bilinmeyen islem reddedilir");
    munmap(none, PG);
    pthread_t t[2];
    int n = 0;
    for (int i = 0; i < 2; i++) n += !pthread_create(&t[i], 0, bit_waiter, (void *)(intptr_t)i);
    sleep(100);
    int first = futex(&g_word, ZX_FUTEX_WAKE, 9, 0, 2);
    sleep(100);
    int only = !g_woke[0] && g_woke[1], second = futex(&g_word, ZX_FUTEX_WAKE, 9, 0, 0xFFFFFFFFu);
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
    app_check(n == 2 && first == 1 && only && second == 1 && g_woke[0], "futex: bit maskesi yalnizca isteneni uyandirir");
}

/* ── Diğer pthread işleri ───────────────────────────────────────────────── */

static pthread_mutex_t g_rec = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static pthread_once_t  g_once = PTHREAD_ONCE_INIT;
static pthread_key_t   g_key;
static volatile int    g_onces, g_destroyed;

static void once_fn(void) { sleep(50); g_onces++; }
static void destroy_fn(void *v) { g_destroyed += *(int *)v; }

static void *misc(void *arg) {
    int *v = arg;
    pthread_once(&g_once, once_fn);
    v[1] = g_onces == 1 && pthread_getspecific(g_key) == 0 && pthread_mutex_unlock(&g_rec) == EPERM && pthread_mutex_trylock(&g_rec) == EBUSY;
    pthread_setspecific(g_key, &v[0]);
    pthread_exit(0);
}

static void test_misc(void) {
    int v[4][2] = { { 1, 0 }, { 10, 0 }, { 100, 0 }, { 1000, 0 } }, n = 0, ok = 1;
    pthread_t t[4];
    pthread_key_create(&g_key, destroy_fn);
    pthread_setspecific(g_key, v);
    ok = !pthread_mutex_lock(&g_rec) && !pthread_mutex_lock(&g_rec) && !pthread_mutex_trylock(&g_rec);
    for (int i = 0; i < 4; i++) n += !pthread_create(&t[i], 0, misc, v[i]);
    for (int i = 0; i < n; i++) { pthread_join(t[i], 0); ok = ok && v[i][1]; }
    ok = ok && !pthread_mutex_unlock(&g_rec) && !pthread_mutex_unlock(&g_rec) && !pthread_mutex_unlock(&g_rec) && pthread_mutex_unlock(&g_rec) == EPERM;
    app_check(n == 4 && ok && g_onces == 1, "pthread: once bir kez, recursive mutex, trylock");
    app_check(g_destroyed == 1111 && pthread_getspecific(g_key) == v, "pthread: thread'e ozel deger ve yikicisi");
    app_check(pthread_join(pthread_self(), 0) == EINVAL, "pthread: kendini beklemek reddedilir");
}

/* Zamanlayıcı araya girdikçe her thread'in yazmaçları kendisine kalmalı */
static void *floats(void *arg) {
    double x = 0, step = 1.0 + (double)(intptr_t)arg;
    for (int i = 0; i < 3000000; i++) x += step;
    return (void *)(intptr_t)(x == step * 3000000);
}

static void test_fpu(void) {
    pthread_t t[4];
    int n = 0, good = 0;
    for (int i = 0; i < 4; i++) n += !pthread_create(&t[i], 0, floats, (void *)(intptr_t)i);
    for (int i = 0; i < n; i++) { void *r = 0; pthread_join(t[i], &r); good += r != 0; }
    app_check(good == 4, "thread: ondalik sayi yazmaclari karismaz");
}

/* ── Ortak kaynaklar ────────────────────────────────────────────────────── */

static volatile int g_bad, g_stop;

static void *alloc_loop(void *arg) {
    unsigned s = 77u + (unsigned)(uintptr_t)arg;
    for (int i = 0; i < 4000; i++) {
        s = s * 1103515245u + 12345u;
        unsigned n = 1 + (s >> 16) % 3000;
        unsigned char *p = malloc(n);
        if (!p) { g_bad++; continue; }
        memset(p, (int)(s & 255), n);
        if (i % 16 == 0) yield();
        if (p[0] != (s & 255) || p[n - 1] != (s & 255)) g_bad++;
        free(p);
    }
    return 0;
}

static void *map_loop(void *arg) {
    (void)arg;
    for (int i = 0; i < 300; i++) {
        char *p = mmap(0, 100 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { g_bad++; continue; }
        for (int k = 0; k < 100; k += 7) { if (p[k * PG]) g_bad++; p[k * PG] = 1; }
        if (mprotect(p + 10 * PG, 50 * PG, PROT_READ) < 0 || munmap(p, 100 * PG) < 0) g_bad++;
    }
    return 0;
}

static void run_all(void *(*fn)(void *), int count) {
    pthread_t t[16];
    int n = 0;
    while (n < count && !pthread_create(&t[n], 0, fn, (void *)(intptr_t)n)) n++;
    if (n != count) g_bad++;
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
}

static void *file_loop(void *arg) {
    int id = (int)(intptr_t)arg;
    char path[40], buf[600], back[600];
    snprintf(path, sizeof(path), "/disk/fat0/thr%d.tst", id);
    memset(buf, 'a' + id, sizeof(buf));
    for (int i = 0; i < 10; i++) {
        int fd = open(path, O_CREAT | O_RDWR | O_TRUNC);
        if (fd < 0 || write(fd, buf, sizeof(buf)) != sizeof(buf) || lseek(fd, 0, SEEK_SET) != 0 || read(fd, back, sizeof(back)) != sizeof(back) || memcmp(buf, back, sizeof(buf))) g_bad++;
        if (fd >= 0) close(fd);
    }
    unlink(path);
    return 0;
}

/* Dosya tampona okunurken öteki thread tamponu kaldırıp geri koyar: okuma ya tamamlanır ya EFAULT verir */
static char *g_area;
static void *unmap_loop(void *arg) {
    (void)arg;
    while (!g_stop) {
        munmap(g_area, 16 * PG);
        if (mmap(g_area, 16 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != g_area) g_bad++;
    }
    return 0;
}

static void test_shared(void) {
    g_bad = 0;
    run_all(alloc_loop, 8);
    app_check(!g_bad, "malloc: 8 thread, 32.000 ayirma, bloklar karismaz");
    run_all(map_loop, 6);
    app_check(!g_bad, "mmap: 6 thread ayni anda ayirir, korur, birakir");
    run_all(file_loop, 6);
    app_check(!g_bad, "dosya: 6 thread ayni anda acar, yazar, okur, siler");

    pthread_t t;
    int fd = open("/disk/fat0/bin/systest.elf", O_RDONLY), done = 0, fault = 0;
    g_area = mmap(0, 16 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_stop = 0;
    int up = !pthread_create(&t, 0, unmap_loop, 0);
    for (int i = 0; i < 300; i++) {
        lseek(fd, 0, SEEK_SET);
        int r = read(fd, g_area, 16 * PG);
        if (r > 0) done++;
        else if (errno == EFAULT) { fault++; yield(); }     /* hata hemen döner: sıra vermezse bütün denemeler tek ana denk gelir */
        else g_bad++;
    }
    g_stop = 1;
    if (up) pthread_join(t, 0);
    close(fd);
    munmap(g_area, 16 * PG);
    printf("       %d okuma tamam, %d EFAULT\n", done, fault);
    app_check(up && fd >= 0 && !g_bad && done + fault == 300 && done >= 10 && fault >= 10, "bellek: okunurken kaldirilan tampon kernel'i dusurmez");
}

/* ── fd ve handle, kullanılırken kapatılırsa ────────────────────────────── */

static int g_pipe[2];
static volatile int g_got;
static void *pipe_reader(void *arg) { char c = 0; (void)arg; int r = read(g_pipe[0], &c, 1); g_got = r == 1 ? c : -1; return 0; }

static void test_close(void) {
    pthread_t t;
    pipe(g_pipe);
    int up = !pthread_create(&t, 0, pipe_reader, 0);
    sleep(100);
    int other[2], c1 = close(g_pipe[0]), p2 = pipe(other);      /* aynı fd numarası yeniden kullanılır */
    write(g_pipe[1], "x", 1);
    if (up) pthread_join(t, 0);
    app_check(up && !c1 && !p2 && g_got == 'x', "fd: okuma surerken kapatilan boru okumayi bozmaz");
    close(g_pipe[1]); close(other[0]); close(other[1]);
}

/* Thread biterken yığını kernel bırakır; 300 kez hiçbir şey eksilmemeli */
static void *quick(void *arg) { __sync_fetch_and_add((volatile int *)arg, 1); return 0; }

/* İki thread eventfd ile paslaşır, her biri kendi epoll'ünde uyur: kaçan uyandırma süreyi patlatır */
static int g_ev[2];
static void *ev_loop(void *arg) {
    int me = (int)(intptr_t)arg, ep = epoll_create1(0);
    struct epoll_event e = { EPOLLIN | EPOLLET, { .fd = g_ev[me] } };
    uint64_t v = 1;
    int bad = epoll_ctl(ep, EPOLL_CTL_ADD, g_ev[me], &e) != 0;
    for (int i = 0; i < 1000 && !bad; i++) {
        if (me) bad = write(g_ev[0], &v, 8) != 8;
        if (!bad) bad = epoll_wait(ep, &e, 1, 5000) != 1 || e.data.fd != g_ev[me] || read(g_ev[me], &v, 8) != 8 || v != 1;
        if (!me && !bad) bad = write(g_ev[1], &v, 8) != 8;
    }
    close(ep);
    return (void *)(intptr_t)bad;
}

static void test_epoll(void) {
    pthread_t t[2];
    void *bad[2] = { (void *)1, (void *)1 };
    g_ev[0] = eventfd(0, EFD_NONBLOCK);
    g_ev[1] = eventfd(0, EFD_NONBLOCK);
    int t0 = uptime_ms(), n = 0;
    for (; n < 2; n++) if (pthread_create(&t[n], 0, ev_loop, (void *)(intptr_t)n)) break;
    for (int i = 0; i < n; i++) pthread_join(t[i], &bad[i]);
    int took = uptime_ms() - t0;
    printf("       epoll: 2000 pas %d ms\n", took);
    app_check(n == 2 && !bad[0] && !bad[1] && took < 20000, "epoll: thread'ler eventfd ile paslasir, uyandirma kacmaz");
    close(g_ev[0]); close(g_ev[1]);
}

static void test_leak(void) {
    static volatile int ran;
    pthread_attr_t det = { 0, 1 };
    for (int i = 0; i < 20; i++) pthread_create(0, &det, quick, (void *)&ran);
    sleep(300);
    int free0 = meminfo("Free Pages"), owed = meminfo("Reserved Pages"), made = 0;
    ran = 0;
    for (int i = 0; i < 300; i++) {
        pthread_t t;
        int r = i % 3 == 0 ? pthread_create(0, &det, quick, (void *)&ran) : pthread_create(&t, 0, quick, (void *)&ran);
        if (r) { sleep(20); continue; }
        made++;
        if (i % 3 == 1) pthread_join(t, 0);
        if (i % 3 == 2) { if (i & 1) sleep(10); pthread_detach(t); }
    }
    for (int i = 0; i < 50 && ran < made; i++) sleep(100);
    app_check(made == 300 && ran == made, "thread: join, detach ve bagimsiz baslatma");
    int a = settled("Reserved Pages", owed, 0), b = settled("Free Pages", free0, 24);
    app_check(a && b, "thread: 300 thread sonra bellek geri geldi");
}

/* ── Bozuk istekler ─────────────────────────────────────────────────────── */

static int create(uint64_t entry, uint64_t sp, uint64_t tls, uint64_t tid) {
    struct zx_thread a = { entry, sp, tls, tid };
    return (int)syscall2(ZX_SYS_THREAD, ZX_THREAD_CREATE, (intptr_t)&a);
}

static void test_bad(void) {
    static uint64_t stack[64];
    uint64_t top = (uintptr_t)&stack[64], code = (uintptr_t)quick, far = 0x8000000000000000ull, kernel = 0x100000;
    app_check(create(0, top, 0, 0) < 0 && create(far, top, 0, 0) < 0 && create(kernel, top, 0, 0) < 0 && create(code, 0, 0, 0) < 0 && create(code, far, 0, 0) < 0 && create(code, kernel, 0, 0) < 0 &&
              create(code, top, far, 0) < 0 && create(code, top, kernel, 0) < 0 && create(code, top, 0, kernel) < 0 && create(code, top, 0, (uintptr_t)stack + 1) < 0 &&
              syscall2(ZX_SYS_THREAD, ZX_THREAD_CREATE, 8) == -EFAULT && syscall1(ZX_SYS_THREAD, 99) == -EINVAL && syscall2(ZX_SYS_THREAD, ZX_THREAD_TLS, (intptr_t)kernel) == -EFAULT,
              "thread: bozuk giris, yigin, TLS ve numara adresi reddedilir");
}

/* ── İşlemin bitişi ─────────────────────────────────────────────────────── */

static void *sleeper(void *arg) { (void)arg; for (;;) sleep(1000); return 0; }
static volatile unsigned g_spins;
static void *spinner(void *arg) { (void)arg; for (;;) g_spins++; return 0; }
static void *locker(void *arg)  { (void)arg; for (;;) futex_wait(&g_word, 0, -1); return 0; }
static void *writer(void *arg)  {
    char path[40], buf[2000];
    snprintf(path, sizeof(path), "/disk/fat0/thrx%d.tst", (int)(intptr_t)arg);
    memset(buf, 'x', sizeof(buf));
    for (;;) {
        int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC);
        write(fd, buf, sizeof(buf));
        close(fd);
    }
    return 0;
}
static void *exiter(void *arg)  { sleep(200); exit((int)(intptr_t)arg); }
static void *crasher(void *arg) { (void)arg; sleep(200); volatile uintptr_t at = 4; *(volatile int *)at = 1; return 0; }
static void *execer(void *arg)  { const char *av[] = { "hello", 0 }; int r = execvp("hello", av); *(int *)arg = r < 0 && errno == EPERM; return 0; }
static void *last(void *arg)    { sleep(300); g_got = 1; write(1, "", 0); return arg; }
static void *waiter(void *arg)  { int st = -1, r = wait_pid(*(int *)arg, &st); *(int *)arg = r > 0 && st == 5; return 0; }

static void fill(void) {
    static void *(*const kinds[])(void *) = { sleeper, spinner, locker, pipe_reader, writer, writer, alloc_loop, map_loop };
    pipe(g_pipe);
    for (int i = 0; i < 8; i++) pthread_create(0, 0, kinds[i], (void *)(intptr_t)i);
}

static int child_tlb(int protect);

static int child(const char *kind) {
    if (!strcmp(kind, "child-5")) return 5;
    if (!strcmp(kind, "child-last")) { pthread_create(0, 0, last, 0); pthread_exit(0); }
    if (!strcmp(kind, "child-unmap")) return child_tlb(0);
    if (!strcmp(kind, "child-protect")) return child_tlb(1);
    fill();
    if (!strcmp(kind, "child-main")) { sleep(200); return 3; }                 /* main döner */
    if (!strcmp(kind, "child-exit")) pthread_create(0, 0, exiter, (void *)4);
    if (!strcmp(kind, "child-crash")) pthread_create(0, 0, crasher, 0);
    if (!strcmp(kind, "child-exec")) { const char *av[] = { "threadtest", "child-5", 0 }; sleep(200); execvp("threadtest", av); return 99; }
    sleep(20000);
    return 98;
}

static int start(const char *kind) {
    const char *av[] = { "threadtest", kind, 0 };
    return spawnvp("threadtest", av);
}

static int status(const char *kind) {
    int st = -99, pid = start(kind), t0 = uptime_ms();
    if (pid <= 0 || wait_pid(pid, &st) != pid) return -98;
    if (uptime_ms() - t0 > 15000) return -97;
    return st;
}

static void test_process(void) {
    int warm = status("child-main"), free0;
    sleep(500);
    free0 = meminfo("Free Pages");
    app_check(warm == 3, "islem: main donunce sekiz mesgul thread de biter, cikis kodu dogru");
    app_check(status("child-exit") == 4, "islem: herhangi bir thread'in exit'i islemi bitirir");
    app_check(status("child-crash") == -1, "islem: hata yapan thread islemi bitirir, sistem surer");
    app_check(status("child-last") == 0, "islem: ilk thread bitse de son thread bitene dek surer");
    app_check(status("child-exec") == 5, "execve: oteki thread'ler biter, yeni program ayni pid ile calisir");
    int killed = 0;
    for (int i = 0; i < 5; i++) {
        int st = 0, pid = start("child-kill");
        sleep(300 + 37 * i);
        killed += pid > 0 && !kill_pid(pid) && wait_pid(pid, &st) == pid && st == -1;
    }
    app_check(killed == 5, "kill: butun thread'ler birlikte biter");

    int ok = 0;
    pthread_t t;
    if (!pthread_create(&t, 0, execer, &ok)) pthread_join(t, 0);
    app_check(ok, "execve: ilk thread disindan EPERM");
    int arg = start("child-5");
    if (!pthread_create(&t, 0, waiter, &arg)) pthread_join(t, 0);
    app_check(arg == 1, "wait: cocugu baska bir thread bekleyebilir");
    for (int i = 0; i < 8; i++) {
        char path[40];
        snprintf(path, sizeof(path), "/disk/fat0/thrx%d.tst", i);
        unlink(path);
    }
    app_check(settled("Free Pages", free0, 24), "islem: biten islemlerin bellegi geri geldi");
}

/* ── Okuma/yazma kilidi ve semafor ──────────────────────────────────────── */

static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static volatile int g_a, g_b, g_torn;
static sem_t g_empty, g_full;
static volatile int g_sum, g_slot[4], g_in, g_out;

static void *rw_worker(void *arg) {
    int write = (int)(intptr_t)arg;
    for (int i = 0; i < 3000; i++) {
        if (write) { pthread_rwlock_wrlock(&g_rw); g_a++; if (i % 64 == 0) yield(); g_b++; }
        else       { pthread_rwlock_rdlock(&g_rw); if (g_a != g_b) g_torn++; }
        pthread_rwlock_unlock(&g_rw);
    }
    return 0;
}

static void *sem_producer(void *arg) {
    (void)arg;
    for (int i = 1; i <= 2000; i++) { sem_wait(&g_empty); g_slot[g_in++ % 4] = i; sem_post(&g_full); }
    return 0;
}

static void *rw_try(void *arg) {
    int r = pthread_rwlock_tryrdlock(&g_rw), w = pthread_rwlock_trywrlock(&g_rw);
    if (!r) pthread_rwlock_unlock(&g_rw);
    if (!w) pthread_rwlock_unlock(&g_rw);
    *(int *)arg = (r == EBUSY) | (w == EBUSY) << 1;
    return 0;
}

static void test_rw_sem(void) {
    pthread_t t[6];
    int seen = 0, v = -1;
    for (int i = 0; i < 6; i++) pthread_create(&t[i], 0, rw_worker, (void *)(intptr_t)(i < 2));
    for (int i = 0; i < 6; i++) pthread_join(t[i], 0);
    app_check(g_a == 6000 && g_b == 6000 && !g_torn, "rwlock: okuyan yarim yazilani gormez, hicbir yazma kaybolmaz");
    pthread_rwlock_rdlock(&g_rw);
    if (!pthread_create(&t[0], 0, rw_try, &seen)) pthread_join(t[0], 0);
    app_check(seen == 2 && !pthread_rwlock_unlock(&g_rw), "rwlock: okuyan varken okunur, yazilmaz");
    pthread_rwlock_wrlock(&g_rw);
    if (!pthread_create(&t[0], 0, rw_try, &seen)) pthread_join(t[0], 0);
    app_check(seen == 3 && !pthread_rwlock_unlock(&g_rw) && pthread_rwlock_unlock(&g_rw) == EPERM, "rwlock: yazan varken kimse giremez, bosu birakmak EPERM");

    sem_init(&g_empty, 0, 4);
    sem_init(&g_full, 0, 0);
    pthread_create(&t[0], 0, sem_producer, 0);
    for (int i = 0; i < 2000; i++) { sem_wait(&g_full); g_sum += g_slot[g_out++ % 4]; sem_post(&g_empty); }
    pthread_join(t[0], 0);
    app_check(g_sum == 2001000 && !sem_getvalue(&g_empty, &v) && v == 4, "semafor: 4 gozlu halkadan 2000 oge sirayla gecti");
    int t0 = uptime_ms(), r = sem_timedwait_ms(&g_full, 100), e = errno, ms = uptime_ms() - t0;
    app_check(r < 0 && e == ETIMEDOUT && ms >= 90 && ms < 3000, "semafor: sureli bekleme zamaninda doner");
    r = sem_trywait(&g_full);
    e = errno;
    app_check(r < 0 && e == EAGAIN && sem_init(&g_full, 0, 0x80000000u) < 0 && !sem_init(&g_full, 0, 0x7FFFFFFF) && sem_post(&g_full) < 0 && errno == EOVERFLOW,
              "semafor: sifirken EAGAIN, sinirda EOVERFLOW");
}

/* ── Çok çekirdek ───────────────────────────────────────────────────────── */

enum { TURNS = 1000, TOUCH = 2000 };
static volatile int g_ball;
static volatile int *g_page;
static volatile uint32_t g_reads;

/* Sistem çağrısı yapmadan paslaşma: tek çekirdekte her pas bir zaman dilimi (20 ms) sürerdi */
static void *pong(void *arg) {
    (void)arg;
    for (int i = 0; i < TURNS; i++) { while (g_ball != 2 * i + 1) __asm__ volatile ("pause"); g_ball = 2 * i + 2; }
    return 0;
}

/* 64 MB'lık makinede başka program çalışırken yer kalmayabilir: 5 saniye yinelenir. 0 | hata */
static int open_thread(pthread_t *t, void *(*fn)(void *), void *arg) {
    int r = 0;
    for (int i = 0; i < 50 && (r = pthread_create(t, 0, fn, arg)) != 0; i++) sleep(100);
    if (r) printf("       thread acilamadi: %s, bos %d sayfa, soz %d\n", strerror(r), meminfo("Free Pages"), meminfo("Reserved Pages"));
    return r;
}

static void *toucher(void *arg) {
    for (int i = 0; i < TOUCH; i++) __sync_fetch_and_add((int *)((char *)arg + (size_t)i * PG), 1);
    return 0;
}

static void *reader(void *arg) { (void)arg; for (;;) { (void)*g_page; g_reads++; } return 0; }
static void *storer(void *arg) { (void)arg; for (;;) { *g_page = 1; g_reads++; } return 0; }

/* Okuyan öteki çekirdekteyken sayfa kaldırılır: eski çeviri orada kalırsa thread ölmez ve 7 döner */
static int child_tlb(int protect) {
    pthread_t t;
    g_page = mmap(0, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    *g_page = 0;
    pthread_create(&t, 0, protect ? storer : reader, 0);
    for (uint32_t from = 0, n = 0; n < 50; ) if (g_reads != from) { from = g_reads; n++; }
    if (protect) mprotect((void *)g_page, PG, PROT_READ); else munmap((void *)g_page, PG);
    sleep(1500);
    return 7;
}

static void *work(void *arg) {
    volatile uint32_t x = 1;
    for (uint32_t i = 0; i < *(uint32_t *)arg; i++) x = x * 1664525u + 1013904223u;
    return 0;
}

static int timed(int threads, uint32_t loops) {
    pthread_t t[16];
    int t0 = uptime_ms(), n = 0;
    while (n < threads && pthread_create(&t[n], 0, work, &loops) == 0) n++;       /* bellek azsa daha az thread */
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
    return uptime_ms() - t0;
}

/* Yalnızca bilgi: sanal makinede gerçek çekirdek sayısına bağlıdır */
static void speed(int n) {
    uint32_t loops = 1000000;
    int one;
    if (n > 16) n = 16;
    while ((one = timed(1, loops)) < 300 && loops < 1u << 30) loops *= 2;
    int all = timed(n, loops), x10 = all > 0 ? 10 * n * one / all : 0;
    printf("       hesap: 1 thread %d ms, ayni isten %d tane birlikte %d ms: %d.%d kat hiz\n", one, n, all, x10 / 10, x10 % 10);
}

/* 8 MB'a dokunan üç thread'i biten program: çıkar ya da çöker */
static int child_big(int crash) {
    pthread_t t[3];
    int n = 0;
    char *a = mmap(0, TOUCH * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    while (a != MAP_FAILED && n < 3 && open_thread(&t[n], toucher, a) == 0) n++;
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
    if (crash) *(volatile char *)0 = 1;
    return n == 3 ? 0 : 1;
}

/* Bellek, biten thread'lerin kaydı toplanana dek askıda kalmamalı: sonraki program yer bulamazdı */
static void test_freed(void) {
    int worst = 0, ok = 1;
    for (int i = 0; i < 20; i++) {
        int free0 = meminfo("Free Pages");
        ok = ok && status(i & 1 ? "child-big-crash" : "child-big") == (i & 1 ? -1 : 0);
        int lost = free0 - meminfo("Free Pages");
        if (lost > worst) worst = lost;
    }
    if (worst >= 400) printf("       %d sayfa askida\n", worst);
    app_check(ok && worst < 400, "islem: thread'li programin bellegi, program toplaninca hemen doner");
}

static void test_cores(void) {
    int n = cpus(), ok = 1;
    app_check(status("child-unmap") == -1, "cekirdek: munmap, sayfayi okuyan thread'i hemen durdurur");
    app_check(status("child-protect") == -1, "cekirdek: mprotect, sayfaya yazan thread'i hemen durdurur");
    for (int round = 0; round < 5 && ok; round++) {
        pthread_t t[4];
        char *a = mmap(0, TOUCH * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        int up = 0;
        if (a == MAP_FAILED) { printf("       yer yok: bos %d sayfa, soz %d\n", meminfo("Free Pages"), meminfo("Reserved Pages")); ok = 0; break; }
        while (up < 4 && open_thread(&t[up], toucher, a) == 0) up++;
        for (int i = 0; i < up; i++) pthread_join(t[i], 0);
        ok = up == 4;
        for (int i = 0; i < TOUCH; i++) ok = ok && *(int *)(a + (size_t)i * PG) == 4;
        munmap(a, TOUCH * PG);
    }
    app_check(ok, "cekirdek: ayni sayfaya ilk kez birlikte dokunanlarin hicbir yazmasi kaybolmaz");
    if (n < 2) { printf("       tek cekirdek: paralellik olculmedi\n"); return; }
    pthread_t t;
    int t0 = uptime_ms();
    g_ball = 0;
    if (open_thread(&t, pong, 0)) { app_check(0, "cekirdek: thread acilamadi"); return; }
    for (int i = 0; i < TURNS; i++) { g_ball = 2 * i + 1; while (g_ball != 2 * i + 2) __asm__ volatile ("pause"); }
    pthread_join(t, 0);
    int ms = uptime_ms() - t0;
    printf("       %d cekirdek, %d pas: %d ms\n", n, 2 * TURNS, ms);
    speed(n);
    app_check(ms < 2 * TURNS * 5, "cekirdek: iki thread gercekten ayni anda calisiyor");
}

int main(int argc, char **argv) {
    if (argc > 1 && !strncmp(argv[1], "child-big", 9)) return child_big(argv[1][9] != 0);
    if (argc > 1 && !strncmp(argv[1], "child-", 6)) return child(argv[1]);
    if (argc < 2 || strcmp(argv[1], "test")) { printf("usage: threadtest test\n"); return 2; }
    int free0 = meminfo("Free Pages");
    test_basic();
    test_futex();
    test_cond();
    test_misc();
    test_fpu();
    test_bad();
    test_many();
    test_limit();
    test_shared();
    test_close();
    test_epoll();
    test_leak();
    test_rw_sem();
    test_process();
    test_freed();
    test_cores();
    app_check(settled("Free Pages", free0, 400), "kernel: yuzlerce thread sonra kernel yiginlari da geri verildi");
    return g_apptest_fail;
}
