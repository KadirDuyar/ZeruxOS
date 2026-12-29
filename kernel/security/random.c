/* =============================================================================
 * ZeruX OS — Güvenli rastgele sayı üreteci
 * File: kernel/security/random.c
 * =============================================================================
 * Kaynak: donanım kesmelerinin geliş anı (işlemci sayacıyla), açılışta yonga setinden okumanın
 * süresindeki oynama ve varsa RDRAND. Hepsi BLAKE2s ile bir havuzda karıştırılır.
 * Çıktı: ChaCha20. Her istekten sonra anahtar kendi çıktısıyla değişir: bellek sonradan ele
 * geçse de eski çıktılar hesaplanamaz.
 *
 * Belirsizlik ihtiyatlı sayılır. Anahtar ancak 256 yeni bit birikince havuzdan yenilenir;
 * azar azar yenilense, dışarıdan izleyen her adımı tek tek deneyebilirdi.
 * Yalnızca ilk çekirdekte çalışır (kernel kodu gibi); kesmeler kapalıyken bütündür.
 * =============================================================================
 */
#include "random.h"
#include "cpu.h"
#include "klog.h"
#include "ports.h"
#include "rtc.h"
#include "task.h"

#define NEED      256u                   /* bit */
#define BOOT_MAX  128u                   /* açılış ölçümüne en çok bu kadar güvenilir */
#define STIR      64u                    /* bu kadar kesmede bir havuza karıştırılır */

static uint8_t  g_pool[32];
static uint32_t g_key[8];
static uint32_t g_fast[16], g_events;    /* kesmenin hızlı yolu: yalnızca birkaç işlem */
static uint32_t g_credit;                /* son yenilemeden beri biriken, 1/16 bit */
static volatile int g_ready;

static uint32_t rotl(uint32_t v, int n) { return v << n | v >> (32 - n); }
static uint32_t rotr(uint32_t v, int n) { return v >> n | v << (32 - n); }
static void copy(void *to, const void *from, uint32_t n) { for (uint32_t i = 0; i < n; i++) ((uint8_t *)to)[i] = ((const uint8_t *)from)[i]; }
/* Derleyici "bir daha okunmuyor" diye atmasın */
static void wipe(void *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) ((volatile uint8_t *)p)[i] = 0; }

/* ── BLAKE2s-256 (RFC 7693) ─────────────────────────────────────────────── */

static const uint32_t IV[8] = { 0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19 };
static const uint8_t SIGMA[10][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 }, { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 }, { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 }, { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 }, { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};
/* Dört sütun, sonra dört köşegen */
static const uint8_t LANE[8][4] = { { 0, 4, 8, 12 }, { 1, 5, 9, 13 }, { 2, 6, 10, 14 }, { 3, 7, 11, 15 }, { 0, 5, 10, 15 }, { 1, 6, 11, 12 }, { 2, 7, 8, 13 }, { 3, 4, 9, 14 } };

void blake2s(uint8_t out[32], const void *in, uint32_t len) {
    const uint8_t *p = in;
    uint32_t h[8], v[16], m[16], done = 0;
    for (int i = 0; i < 8; i++) h[i] = IV[i];
    h[0] ^= 0x01010020;                                      /* 32 baytlık özet, anahtarsız */
    do {
        uint32_t part = len - done > 64 ? 64 : len - done;
        for (int i = 0; i < 16; i++) m[i] = 0;
        copy(m, p + done, part);
        done += part;
        for (int i = 0; i < 8; i++) { v[i] = h[i]; v[i + 8] = IV[i]; }
        v[12] ^= done;
        if (done == len) v[14] = ~v[14];
        for (int r = 0; r < 10; r++)
            for (int i = 0; i < 8; i++) {
                uint32_t *a = &v[LANE[i][0]], *b = &v[LANE[i][1]], *c = &v[LANE[i][2]], *d = &v[LANE[i][3]];
                *a += *b + m[SIGMA[r][2 * i]];     *d = rotr(*d ^ *a, 16); *c += *d; *b = rotr(*b ^ *c, 12);
                *a += *b + m[SIGMA[r][2 * i + 1]]; *d = rotr(*d ^ *a, 8);  *c += *d; *b = rotr(*b ^ *c, 7);
            }
        for (int i = 0; i < 8; i++) h[i] ^= v[i] ^ v[i + 8];
    } while (done < len);
    copy(out, h, 32);
    wipe(m, sizeof(m));
    wipe(v, sizeof(v));
}

/* ── ChaCha20 (RFC 8439) ────────────────────────────────────────────────── */

void chacha20_block(uint8_t out[64], const uint32_t key[8], uint32_t counter, const uint32_t nonce[3]) {
    uint32_t s[16] = { 0x61707865, 0x3320646E, 0x79622D32, 0x6B206574 }, x[16];
    for (int i = 0; i < 8; i++) s[4 + i] = key[i];
    s[12] = counter;
    for (int i = 0; i < 3; i++) s[13 + i] = nonce[i];
    for (int i = 0; i < 16; i++) x[i] = s[i];
    for (int r = 0; r < 10; r++)
        for (int i = 0; i < 8; i++) {
            uint32_t *a = &x[LANE[i][0]], *b = &x[LANE[i][1]], *c = &x[LANE[i][2]], *d = &x[LANE[i][3]];
            *a += *b; *d = rotl(*d ^ *a, 16); *c += *d; *b = rotl(*b ^ *c, 12);
            *a += *b; *d = rotl(*d ^ *a, 8);  *c += *d; *b = rotl(*b ^ *c, 7);
        }
    for (int i = 0; i < 16; i++) x[i] += s[i];
    copy(out, x, 64);
    wipe(x, sizeof(x));
    wipe(s, sizeof(s));
}

/* ── Havuz ──────────────────────────────────────────────────────────────── */

static void mix(const void *data, uint32_t len) {            /* en çok 64 bayt */
    uint8_t in[32 + 64];
    copy(in, g_pool, 32);
    copy(in + 32, data, len);
    blake2s(g_pool, in, 32 + len);
    wipe(in, sizeof(in));
}

/* Anahtar = özet(eski anahtar, havuz); havuz da değişir ki anahtardan geri bulunamasın */
static void rekey(void) {
    uint8_t in[65];
    copy(in, g_key, 32);
    copy(in + 32, g_pool, 32);
    in[64] = 1;
    blake2s((uint8_t *)g_key, in, sizeof(in));
    in[64] = 2;
    blake2s(g_pool, in, sizeof(in));
    wipe(in, sizeof(in));
    g_credit = 0;
}

void random_irq(int irq) {
    uint32_t *f = &g_fast[g_events % 16];
    *f = rotl(*f, 7) ^ (uint32_t)cpu_rdtsc() ^ (uint32_t)irq << 27;
    g_credit += irq == 0 ? 2 : 8;                            /* saat 1/8, aygıt yarım bit */
    if (++g_events % STIR) return;
    mix(g_fast, sizeof(g_fast));
    if (g_credit < NEED * 16) return;
    rekey();
    if (!g_ready) kinfo("random", "ready");
    g_ready = 1;
}

/* Yonga setindeki yazmacı okumak ayrı bir saatle sürer; işlemci sayacıyla ölçülünce süre oynar */
void random_init(void) {
    uint32_t moved = 0, last = 0, buf[16], a = 1, b, c = 0, d;
    for (uint32_t i = 0; i < 4096; i++) {
        uint32_t t = (uint32_t)cpu_rdtsc();
        (void)inb(0x61);
        uint32_t took = (uint32_t)cpu_rdtsc() - t;
        buf[i % 16] = took ^ rotl(t, 16);
        if (took != last) moved++;
        last = took;
        if (i % 16 == 15) mix(buf, sizeof(buf));
    }
    rtc_time_t now;
    rtc_read_time(&now);
    mix(&now, sizeof(now));
    __asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (c & (1u << 30)) {                                    /* RDRAND: katılır ama sayılmaz, içi denetlenemiyor */
        for (int i = 0; i < 16; i++) __asm__ volatile ("rdrand %0" : "=r"(buf[i]) : : "cc");
        mix(buf, sizeof(buf));
    }
    rekey();
    uint32_t bits = moved / 16 < BOOT_MAX ? moved / 16 : BOOT_MAX;
    g_credit = bits * 16;
    kdbg("random", "boot jitter: %u of 4096 reads differ, %u bits", moved, bits);
}

int random_ready(void) { return g_ready; }

void random_wait(void) { while (!g_ready) task_sleep_ms(10); }

void random_bytes(void *out, uint32_t n) {
    static const uint32_t NONCE[3];
    uint8_t *to = out, block[64];
    uint32_t key[8], fl = irq_save();
    copy(key, g_key, 32);
    chacha20_block(block, key, 0, NONCE);
    copy(g_key, block, 32);                                  /* ilk yarı yeni anahtardır, dışarı verilmez */
    irq_restore(fl);
    uint32_t part = n < 32 ? n : 32;
    copy(to, block + 32, part);
    for (uint32_t done = part, ctr = 1; done < n; done += part, ctr++) {
        chacha20_block(block, key, ctr, NONCE);
        part = n - done < 64 ? n - done : 64;
        copy(to + done, block, part);
    }
    wipe(key, sizeof(key));
    wipe(block, sizeof(block));
}

uint32_t random_u32(void) {
    uint32_t v;
    random_bytes(&v, sizeof(v));
    return v;
}
