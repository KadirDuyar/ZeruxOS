/* =============================================================================
 * ZeruX OS — Video: önden okuma
 * File: user_apps/apps/video/onden.c
 * =============================================================================
 * Aygıtta en çok 150 ms'lik ses bekler; USB belleğin tek bir gecikmesi sesi bozar, görüntüyü durdurur.
 * Ayrı bir thread dosyanın çalınan yerden sonraki 1 MB'ını küçük parçalarla bellekte hazır tutar. Tek büyük
 * okuma kernel'i uzun tutar, arka arkaya okumalar da görüntüyü açılışta takar: acil olmayanlar aralıklıdır.
 * Hazır olmayan parça (ilk kareler, sarma) doğrudan diskten okunur.
 */
#include "onden.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include <pthread.h>

#define BLOCK 16384u
#define SLOTS 64u
#define AHEAD (SLOTS - 8u)                       /* ses ile görüntünün okuduğu yer 128 KB'a kadar ayrılabilir */
#define QUIET_MS 400                             /* başlarken ve sarınca disk önce sesle ilk karelerindir: aygıtın kuyruğu dolsun */

/* İki okuma arası (ms): hazır veri azken sık, çokken seyrek. Hepsi birden okunursa kernel meşgul kalır, ilk saniyede ses kesilir */
static int pace(uint32_t ready) { return ready < 4 ? 2 : ready < 16 ? 15 : 60; }

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;     /* aşağıdakilerin hepsi */
static uint8_t *g_data, *g_new;                  /* SLOTS parça; diskten yeni okunan */
static uint32_t g_tag[SLOTS];                    /* yuvadaki parça + 1; 0 = boş */
static uint32_t g_size, g_at;                    /* dosyanın boyu, en son istenen parça */
static int      g_fd = -1, g_busy, g_started, g_quiet;    /* g_busy: thread g_fd'den okuyor */

static void *reader(void *arg) {
    for (;;) {
        uint32_t b = 0, last = 0;
        pthread_mutex_lock(&g_lock);
        if (g_fd >= 0 && uptime_ms() - g_quiet >= 0) {
            last = (g_size + BLOCK - 1) / BLOCK;
            if (last > g_at + AHEAD + 1) last = g_at + AHEAD + 1;
            for (b = g_at; b < last && g_tag[b % SLOTS] == b + 1; b++) {}
        }
        int fd = g_fd, want = b < last, wait = pace(b - g_at);
        g_busy = want;
        pthread_mutex_unlock(&g_lock);
        if (!want) { sleep(10); continue; }

        uint32_t n = g_size - b * BLOCK;         /* g_busy iken onden_start / onden_stop bekler */
        if (n > BLOCK) n = BLOCK;
        int ok = pread(fd, g_new, (int)n, (long)(b * BLOCK)) == (int)n;
        pthread_mutex_lock(&g_lock);
        if (ok) { memcpy(g_data + b % SLOTS * BLOCK, g_new, (int)n); g_tag[b % SLOTS] = b + 1; }
        g_busy = 0;
        pthread_mutex_unlock(&g_lock);
        sleep(ok ? wait : 100);
    }
    return arg;
}

void onden_stop(void) {
    for (;;) {
        pthread_mutex_lock(&g_lock);
        int busy = g_busy;
        if (!busy) { g_fd = -1; memset(g_tag, 0, sizeof(g_tag)); }
        pthread_mutex_unlock(&g_lock);
        if (!busy) return;
        sleep(1);
    }
}

void onden_start(int fd, uint32_t size) {
    pthread_t t;
    onden_stop();
    if (!g_data) g_data = malloc(SLOTS * BLOCK);
    if (!g_new)  g_new = malloc(BLOCK);
    if (!g_data || !g_new) return;               /* bellek yok: her okuma diskten */
    pthread_mutex_lock(&g_lock);
    g_fd = fd;
    g_size = size;
    g_at = 0;
    g_quiet = uptime_ms() + QUIET_MS;
    pthread_mutex_unlock(&g_lock);
    if (!g_started) g_started = pthread_create(&t, 0, reader, 0) == 0;
}

int onden_read(int fd, void *buf, uint32_t n, uint32_t at) {
    uint32_t in = at % BLOCK, b = at / BLOCK;
    if (n > BLOCK - in) n = BLOCK - in;
    pthread_mutex_lock(&g_lock);
    int hit = 0;
    if (fd == g_fd) {
        if (b > g_at + AHEAD || b + (SLOTS - AHEAD) < g_at) g_quiet = uptime_ms() + QUIET_MS;
        g_at = b;
        hit = g_tag[b % SLOTS] == b + 1 && n <= g_size - at;
        if (hit) memcpy(buf, g_data + b % SLOTS * BLOCK + in, (int)n);
    }
    pthread_mutex_unlock(&g_lock);
    return hit ? (int)n : pread(fd, buf, (int)n, (long)at);
}

uint32_t onden_ready(void) {
    uint32_t n = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < SLOTS; i++) n += g_tag[i] != 0;
    pthread_mutex_unlock(&g_lock);
    return n * BLOCK;
}
