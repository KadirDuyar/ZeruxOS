/* stress <tohum> <adet> — kernel'e rastgele argumanli sistem cagrilari yapar.
 * Beklenen: her cagri hata kodu doner ya da yalnizca bu islem sonlanir; kernel
 * ayakta kalir. make test-fault FAULT=10 bunu cok sayida tohumla calistirir. */
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"

static unsigned int g_seed;
static unsigned int rnd(void) {
    g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5;
    return g_seed;
}
static int raw(int n, uintptr_t a, uintptr_t b, uintptr_t c) {
    int r;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"((intptr_t)n), "b"(a), "c"(b), "d"(c) : "memory", "cc");
    return r;
}

#define DATA "/disk/fat0/data/stress"
static char g_buf[8192];
static const char *const g_paths[] = {
    "", "/", ".", "..", "/yok/yok", "/disk/fat0", DATA "/stress.tmp", DATA "/stress uzun ad.tmp",
    DATA "/sdir", DATA "/sdir/a.tmp", "/disk/fat0/stress.tmp", "/disk/fat0/data/aurora/a.tmp", "/wire", "/wire/null", "/live", "/user/s.tmp", "/disk/fat0/cfg/boot.cfg/x",
};

static unsigned arg32(void) {
    static const unsigned edge[] = { 0, 1, 2, 3, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 0xFFFFF000u, 0x1000,
                                     0x100000, 0x40000000, 0x48000000, 0x4FFFFFFF, 0x50000000, 0x7FEFFFFC, 0x7FF00000 };
    switch (rnd() % 8) {
        case 0:  return rnd();
        case 1:  return edge[rnd() % (sizeof(edge) / sizeof(edge[0]))];
        case 2: case 3: return (unsigned)(uintptr_t)(g_buf + rnd() % sizeof(g_buf));
        case 4:  return (unsigned)(uintptr_t)(g_paths[rnd() % (sizeof(g_paths) / sizeof(g_paths[0]))]);
        case 5:  return rnd() % 5000;
        default: return 3 + rnd() % 14;
    }
}

/* 64 bitte ara sıra üst yarı da dolar: 4 GB'ın üstü, kanonik olmayan ve kırpılınca geçerli görünen adresler */
static uintptr_t arg(void) {
    uintptr_t v = arg32();
#if __SIZEOF_POINTER__ == 8
    static const unsigned top[] = { 1, 0x80, 0x7FFF, 0x8000, 0x80000000u, 0xFFFF8000u, 0xFFFFFFFFu };
    if (rnd() % 6 == 0) v |= (uintptr_t)(rnd() & 1 ? rnd() : top[rnd() % 7]) << 32;
#endif
    return v;
}

int main(int argc, char **argv) {
    if (argc < 3) { printf("kullanim: stress <tohum> <adet>\n"); return 1; }
    g_seed = (unsigned)atoi(argv[1]) * 2654435761u + 1;
    int count = atoi(argv[2]);
    if (count == 0) return 0;
    char dir[64];
    sec_data_dir(dir, sizeof(dir));      /* yazılabilir tek yeri */
    close(0); close(1); close(2);
    for (int i = 0; i < count; i++) {
        int n = 1 + (int)(rnd() % 70);
        uintptr_t a = arg(), b = arg(), c = arg();
        if ((rnd() & 15) == 0) for (unsigned k = 0; k < sizeof(g_buf) / sizeof(uintptr_t); k++) ((uintptr_t *)g_buf)[k] = arg();
        if (n == ZX_SYS_EXIT || n == ZX_SYS_EXECVE || n == ZX_SYS_SPAWN || n == ZX_SYS_SPAWNVE) continue;
        if (n == ZX_SYS_SLEEP) a &= 15;
        if (n == ZX_SYS_POLL) c &= 15;
        if (n == ZX_SYS_WAIT) c |= ZX_WNOHANG;
        if (n == ZX_SYS_WIN_EVENT) c &= 15;
        if (n == ZX_SYS_SBRK) a &= 0xFFFFF;
        /* Bellek çağrılarının çoğu geçerli olsun: bölgeler bölünüp birleşsin, üst üste binsin */
        static struct zx_mmap map;
        static uintptr_t last;
        if (n >= ZX_SYS_MMAP && n <= ZX_SYS_MPROTECT && rnd() % 4) {
            uintptr_t at = last + (rnd() % 64) * 4096u, len = (rnd() % 48) * 4096u + rnd() % 3;
            if (n == ZX_SYS_MMAP) {
                static const unsigned how[] = { 0, 0, ZX_MAP_FIXED, ZX_MAP_FIXED, ZX_MAP_FIXED_NOREPLACE, ZX_MAP_NORESERVE };
                map = (struct zx_mmap){ rnd() % 8 ? at : arg(), rnd() % 8 ? len : arg(), rnd() % 8, ZX_MAP_PRIVATE | (rnd() % 4 ? ZX_MAP_ANONYMOUS : 0) | how[rnd() % 6],
                                        (int)(rnd() % 18) - 1, 0, rnd() % 8 ? (rnd() % 64) * 4096u : arg() };
                intptr_t r = syscall1(ZX_SYS_MMAP, (intptr_t)&map);
                if (r > 0 && (r & 0xFFF) == 0) last = (uintptr_t)r;
                continue;
            }
            a = at; b = len; c = rnd() % 8;
        }
        raw(n, a, b, c);
    }
    return 0;
}
