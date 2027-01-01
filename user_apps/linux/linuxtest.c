/* =============================================================================
 * ZeruX OS — Linux kapısının testi (kernel/arch/x86_64/linux.c)
 * =============================================================================
 * Bu bir ZeruX programı değildir: derleyicinin kendi C kütüphanesiyle (glibc, -static-pie)
 * bağlanmış sıradan bir Linux programıdır. Linux'ta da çalışır, iki sonuç karşılaştırılabilir.
 * "systest" başlatır; çıkış kodu başarısız denetim sayısıdır.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <math.h>
#include <netinet/in.h>
#include <setjmp.h>
#include <signal.h>
#include <ucontext.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <time.h>
#include <unistd.h>

static int g_fail, g_zerux;
static const int g_relro = 7;
static const int *const g_relro_ptr = &g_relro;       /* yer değiştirme (relocation) ister */
static __thread int g_tls = 42;
static char g_bss[300000];

static void check(int ok, const char *what) {
    printf("[%s] linux: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_fail++;
}

static int error_of(long r) { return r == -1 ? errno : 0; }

static double now(clockid_t id) {
    struct timespec t;
    return clock_gettime(id, &t) ? -1 : (double)t.tv_sec + t.tv_nsec / 1e9;
}

static void test_start(int argc, char **argv) {
    const char *env = getenv("LINUXTEST");
    check(argc == 3 && !strcmp(argv[1], "bir iki") && !strcmp(argv[2], "") && !argv[3], "argumanlar");
    check(env && !strcmp(env, "evet"), "ortam degiskeni");
    const unsigned char *rnd = (void *)getauxval(AT_RANDOM);
    int mix = 0;
    for (int i = 1; rnd && i < 16; i++) mix |= rnd[i] ^ rnd[0];
    check(getauxval(AT_PAGESZ) == 4096 && getauxval(AT_PHDR) && getauxval(AT_ENTRY) && mix && getauxval(AT_SECURE) == 0, "auxv");
    check(((uintptr_t)__builtin_frame_address(0) & 15) == 0, "yigin hizasi");
    int zero = 1;
    for (size_t i = 0; i < sizeof(g_bss); i++) zero &= !g_bss[i];
    check(*g_relro_ptr == 7 && g_tls == 42 && zero, "yer degistirme, TLS ve bss");
}

static void test_memory(void) {
    char *small[200], *big = malloc(8 << 20);
    int ok = big != NULL;
    if (big) { memset(big, 0x5A, 8 << 20); ok = big[(8 << 20) - 1] == 0x5A; }
    for (int i = 0; i < 200; i++) if ((small[i] = malloc(1000 + i))) memset(small[i], i, 1000 + i); else ok = 0;
    for (int i = 0; ok && i < 200; i++) ok = (unsigned char)small[i][999 + i] == i;
    for (int i = 0; i < 200; i++) free(small[i]);
    free(big);
    check(ok, "malloc: 8 MB ve 200 kucuk parca");

    char *old = sbrk(0);
    ok = sbrk(1 << 20) == old && sbrk(0) == old + (1 << 20);
    if (ok) { old[0] = 1; old[(1 << 20) - 1] = 2; ok = sbrk(-(1 << 20)) == old + (1 << 20) && sbrk(0) == old; }
    check(ok, "brk buyur ve kuculur");

    char *m = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    ok = m != MAP_FAILED;
    if (ok) {
        m[4096] = 9;
        ok = !mprotect(m + 4096, 4096, PROT_READ) && m[4096] == 9 && !munmap(m, 3 * 4096);
    }
    check(ok, "mmap, mprotect, munmap");
    void *huge = mmap(NULL, 16ull << 30, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    check(huge != MAP_FAILED && !munmap(huge, 16ull << 30), "16 GB bos adres ayrilir");

    /* Kod: yazılır, izni değişir, çalışır (JavaScript derleyicisi böyle yapar) */
    static const unsigned char RET42[] = { 0xB8, 42, 0, 0, 0, 0xC3 };
    void *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ok = code != MAP_FAILED;
    if (ok) { memcpy(code, RET42, sizeof(RET42)); ok = !mprotect(code, 4096, PROT_READ | PROT_EXEC) && ((int (*)(void))code)() == 42; munmap(code, 4096); }
    check(ok, "calisma aninda yazilan kod");
}

static int filled(const char *p, size_t n, char c) { for (size_t i = 0; i < n; i++) if (p[i] != c) return 0; return 1; }

static int status_of(pid_t pid) { int st = -1; return pid > 0 && waitpid(pid, &st, 0) == pid ? st : -1; }
static int exited(int st, int code) { return WIFEXITED(st) && WEXITSTATUS(st) == code; }

static uint64_t gs_word(void) { uint64_t v; __asm__ volatile ("movq %%gs:8, %0" : "=r"(v)); return v; }
static void *gs_thread(void *own) {
    uint64_t first = gs_word();                         /* açanınki geçer */
    int ok = !syscall(SYS_arch_prctl, 0x1001, own);
    for (int i = 0; ok && i < 50; i++) { ok = gs_word() == ((uint64_t *)own)[1]; usleep(200); }
    return (void *)(intptr_t)(ok && first == 111);
}

static void test_gs(void) {
    uint64_t a[2] = { 0, 111 }, b[2] = { 0, 222 }, now = 1;
    pthread_t t;
    void *r = NULL;
    int ok = !syscall(SYS_arch_prctl, 0x1004, &now) && now == 0 && !syscall(SYS_arch_prctl, 0x1001, a) && gs_word() == 111 && !pthread_create(&t, NULL, gs_thread, b);
    for (int i = 0; ok && i < 50; i++) { ok = gs_word() == 111; usleep(200); }
    ok = ok && !pthread_join(t, &r) && r && !syscall(SYS_arch_prctl, 0x1004, &now) && now == (uintptr_t)a;
    fflush(stdout);
    pid_t pid = ok ? fork() : -1;
    if (pid == 0) _exit(gs_word() == 111 ? 7 : 1);
    ok = ok && exited(status_of(pid), 7) && error_of(syscall(SYS_arch_prctl, 0x1001, 0xFFFF800000000000)) == EPERM && error_of(syscall(SYS_arch_prctl, 0x1001, 0x1234000000000000)) == EPERM && gs_word() == 111;
    check(ok && !syscall(SYS_arch_prctl, 0x1001, 0), "GS tabani: her thread'in kendi, fork'ta gecer");
}

/* Dosya sayfası diskten beklenirken öteki thread bölge listesini kaydırır: gelen sayfa yine doğru yerinki olmalı */
static void *shifter(void *stop) {
    intptr_t rounds = 0;
    for (; !*(volatile int *)stop; rounds++) {
        char *a = mmap(NULL, 3 * 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (a == MAP_FAILED) return NULL;
        mprotect(a + 4096, 4096, PROT_READ);
        munmap(a + 4096, 4096); munmap(a, 4096); munmap(a + 2 * 4096, 4096);
    }
    return (void *)rounds;
}

static void test_shifting_map(void) {
    enum { P = 4096, PART = 16 * P, PARTS = 48 };
    int f = open("/tmp/lt-kayan", O_RDWR | O_CREAT | O_TRUNC, 0600), ok = 1, stop = 0;
    if (f < 0) { printf("kayan harita: yazilabilir /tmp yok, atlandi\n"); return; }
    static uint32_t part[PART / 4];
    for (uint32_t i = 0; i < PARTS; i++) {
        for (uint32_t k = 0; k < PART / 4; k++) part[k] = (i * PART + k * 4) / P;
        if (write(f, part, PART) != PART) ok = 0;
    }
    char *m[PARTS];                                     /* her parça ayrı bölge: aralarına başka tür girer */
    for (int i = 0; i < PARTS; i++) m[i] = mmap(NULL, PART, i & 1 ? PROT_READ | PROT_EXEC : PROT_READ, MAP_PRIVATE, f, (off_t)(PARTS - 1 - (i * 7) % PARTS) * PART);
    pthread_t t;
    void *rounds = NULL;
    int bad = 0;
    ok = ok && !pthread_create(&t, NULL, shifter, &stop);
    for (int i = 0; ok && i < PARTS; i++)
        for (int k = 0; k < PART; k += P)
            bad += m[i] == MAP_FAILED || *(volatile uint32_t *)(m[i] + k) != (uint32_t)((PARTS - 1 - (i * 7) % PARTS) * 16 + k / P);
    stop = 1;
    ok = ok && !pthread_join(t, &rounds) && rounds;
    for (int i = 0; i < PARTS; i++) munmap(m[i], PART);
    close(f); unlink("/tmp/lt-kayan");
    if (bad) printf("kayan harita: %d yanlis sayfa\n", bad);
    check(ok && !bad, "dosya sayfasi beklenirken harita degisir");
}

static void test_mremap(void) {
    enum { P = 4096 };
    char *area = mmap(NULL, 64 * P, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *m, *to;
    munmap(area, 64 * P);
    m = mmap(area, 4 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    memset(m, 'a', 4 * P);
    to = mremap(m, 4 * P, 8 * P, 0);
    int ok = to == m && filled(m, 4 * P, 'a') && filled(m + 4 * P, 4 * P, 0);
    m[8 * P - 1] = 'z';
    check(ok && mremap(m, 8 * P, 2 * P, 0) == m && error_of(madvise(m + 2 * P, P, MADV_NORMAL)) == ENOMEM, "mremap: yerinde buyur ve kuculur");

    mmap(m + 2 * P, P, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    ok = mremap(m, 2 * P, 6 * P, 0) == MAP_FAILED && errno == ENOMEM && filled(m, 2 * P, 'a');
    to = mremap(m, 2 * P, 300 * P, MREMAP_MAYMOVE);
    ok = ok && to != MAP_FAILED && to != m && filled(to, 2 * P, 'a') && filled(to + 2 * P, 298 * P, 0) && error_of(madvise(m, P, MADV_NORMAL)) == ENOMEM;
    if (ok) memset(to + P, 'b', 299 * P);
    check(ok && to[0] == 'a' && to[300 * P - 1] == 'b', "mremap: yani doluysa tasinir, icerik kalir");
    char *ro = mmap(area, P, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);      /* üstünde m + 2 * P var, arada bir boş sayfa */
    ro = mremap(ro, P, 9 * P, MREMAP_MAYMOVE);
    int pp[2];
    ok = ro != MAP_FAILED && ro != area && filled(ro, 9 * P, 0) && !pipe(pp) && write(pp[1], "k", 1) == 1;
    check(ok && error_of(read(pp[0], ro, 1)) == EFAULT && error_of(read(pp[0], ro + 8 * P, 1)) == EFAULT, "mremap: izin tasinir, eklenen sayfalar da onu alir");
    close(pp[0]); close(pp[1]); munmap(ro, 9 * P);

    fflush(stdout);
    pid_t pid = fork();                                 /* ortak sayfalar taşınırken ötekininki değişmemeli */
    if (pid == 0) {
        mmap(to + 300 * P, P, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        char *n = mremap(to, 300 * P, 310 * P, MREMAP_MAYMOVE);
        if (n == MAP_FAILED || n[P + 1] != 'b') _exit(1);
        memset(n + P, 'c', 309 * P);
        _exit(n[310 * P - 1] == 'c' && n[0] == 'a' ? 0 : 2);
    }
    int st = -1;
    waitpid(pid, &st, 0);
    check(st == 0 && filled(to + P + 1, 299 * P - 1, 'b'), "mremap: fork'tan sonra iki taraf ayri");
    ok = error_of((long)mremap(to + 1, P, 2 * P, 1)) == EINVAL && error_of((long)mremap(to, P, 0, 1)) == EINVAL && error_of((long)mremap(to, P, P, 128)) == EINVAL;
    check(!msync(to, 300 * P, MS_SYNC) && error_of(msync(to, P, MS_SYNC | MS_ASYNC)) == EINVAL && error_of(msync(to + 1, P, MS_SYNC)) == EINVAL, "msync");
    munmap(to, 300 * P); munmap(m + 2 * P, P);
    ok = ok && error_of(msync(to, P, MS_SYNC)) == ENOMEM;
    check(ok && error_of((long)mremap(to, P, 2 * P, MREMAP_MAYMOVE)) == EFAULT, "mremap: bozuk istekler");

    int f = open("/tmp/lt-mremap", O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (f < 0) { printf("mremap: yazilabilir /tmp yok, dosya denemesi atlandi\n"); return; }
    static char page[P];
    ok = 1;
    for (int i = 0; i < 6; i++) { memset(page, '0' + i, P); if (write(f, page, P) != P) ok = 0; }
    m = mmap(NULL, 2 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE, f, P);
    m[0] = 'x';
    to = mremap(m, 2 * P, 5 * P, MREMAP_MAYMOVE);
    ok = ok && to != MAP_FAILED && to[0] == 'x' && to[1] == '1' && to[P] == '2' && to[2 * P] == '3' && to[4 * P] == '5';
    munmap(to, 5 * P); close(f); unlink("/tmp/lt-mremap");
    check(ok, "mremap: dosya eslemesi buyur");
}

static __attribute__((noinline)) int deep(int n) {
    volatile char pad[4000];
    pad[0] = (char)n;
    return n ? deep(n - 1) + pad[0] - (char)n + 1 : 0;
}

static void test_cpu(void) {
    char text[64];
    snprintf(text, sizeof(text), "%.3f %.3f", sqrt(2.0), 1e9 / 3);
    check(!strcmp(text, "1.414 333333333.333"), "ondalikli sayi");
    check(deep(1000) == 1000, "4 MB'lik yigin");

    /* Çağrı yalnızca RAX, RCX ve R11'i değiştirebilir */
    uint64_t pid = (uint64_t)getpid();                   /* önce: dinamik programda işlev çağrısı yazmaçları değiştirir */
    register uint64_t r8 __asm__("r8") = 8, r9 __asm__("r9") = 9, r10 __asm__("r10") = 10, r12 __asm__("r12") = 12, r15 __asm__("r15") = 15;
    uint64_t a = SYS_getpid, di = 1, si = 2, dx = 3, rsp0, rsp1;
    __asm__ volatile ("mov %%rsp, %[s0]\n syscall\n mov %%rsp, %[s1]"
                      : "+a"(a), "+D"(di), "+S"(si), "+d"(dx), "+r"(r8), "+r"(r9), "+r"(r10), "+r"(r12), "+r"(r15), [s0] "=&b"(rsp0), [s1] "=&r"(rsp1)
                      : : "rcx", "r11", "memory");
    check(a == pid && di == 1 && si == 2 && dx == 3 && r8 == 8 && r9 == 9 && r10 == 10 && r12 == 12 && r15 == 15 && rsp0 == rsp1,
          "cagri yazmaclari korur");
    int same = 1;
    for (int i = 0; i < 200000; i++) same &= syscall(SYS_getpid) == (long)a;
    check(same && g_tls == 42, "200.000 cagri ust uste");
}

static void test_time(void) {
    double m0 = now(CLOCK_MONOTONIC), r0 = now(CLOCK_REALTIME);
    struct timespec ts = { 0, 50 * 1000 * 1000 };
    int ok = !nanosleep(&ts, NULL);
    double m1 = now(CLOCK_MONOTONIC), r1 = now(CLOCK_REALTIME);
    check(ok && m1 - m0 >= 0.05 && m1 - m0 < 5 && r1 - r0 >= 0.05 && r1 - r0 < 5, "nanosleep ve saatler");
    struct timeval tv;
    check(r0 > 1.7e9 && r0 < 4.2e9 && !gettimeofday(&tv, NULL) && tv.tv_sec - r1 < 5 && r1 - tv.tv_sec < 5, "takvim saati");
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_nsec += 30 * 1000 * 1000;
    if (ts.tv_nsec >= 1000000000) { ts.tv_nsec -= 1000000000; ts.tv_sec++; }
    m0 = now(CLOCK_MONOTONIC);
    ok = !clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    check(ok && now(CLOCK_MONOTONIC) - m0 >= 0.029, "belirli bir ana kadar uyku");
    check(error_of(clock_gettime(99, &ts)) == EINVAL, "olmayan saat -> EINVAL");
    check(!clock_getres(CLOCK_MONOTONIC, &ts) && ts.tv_sec == 0 && ts.tv_nsec > 0 && !clock_getres(CLOCK_REALTIME, NULL) && error_of(clock_getres(99, &ts)) == EINVAL, "clock_getres");
    ts.tv_nsec = 1000000000;
    check(error_of(nanosleep(&ts, NULL)) == EINVAL, "bozuk sure -> EINVAL");

    int word = 1;
    struct timespec wait = { 0, 20 * 1000 * 1000 };
    m0 = now(CLOCK_MONOTONIC);
    int late = error_of(syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, 1, &wait, NULL, 0));
    check(late == ETIMEDOUT && now(CLOCK_MONOTONIC) - m0 >= 0.02, "futex sure siniri");
    check(error_of(syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, 2, NULL, NULL, 0)) == EAGAIN &&
          syscall(SYS_futex, &word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0) == 0, "futex deger ve uyandirma");
}

static void test_files(void) {
    struct iovec v[3] = { { "[PASS] linux: ", 14 }, { NULL, 0 }, { "writev uc parcada\n", 18 } };
    fflush(stdout);
    check(writev(1, v, 3) == 32, "writev boyu");
    struct stat st;
    check(!fstat(1, &st) && (S_ISFIFO(st.st_mode) || S_ISCHR(st.st_mode) || S_ISREG(st.st_mode)), "fstat(1)");
    check(error_of(open("/yok/boyle/dosya", O_RDONLY)) == ENOENT && error_of(stat("/yok", &st)) == ENOENT && error_of(access("/yok", F_OK)) == ENOENT, "olmayan dosya -> ENOENT");
    check(error_of(open("", O_RDONLY)) == ENOENT, "bos yol -> ENOENT");
    check(error_of(close(77)) == EBADF && error_of(read(77, g_bss, 1)) == EBADF && error_of(fstat(77, &st)) == EBADF, "kapali fd -> EBADF");
    int fd = dup(1);
    check(fd > 2 && !close(fd), "dup ve close");
    char path[256];
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    path[n > 0 ? n : 0] = 0;
    check(n > 0 && strstr(path, "linuxtest"), "/proc/self/exe");
    check(getcwd(path, sizeof(path)) && path[0] == '/', "getcwd");
}

static void test_system(void) {
    struct utsname u;
    struct rlimit lim;
    unsigned char r1[300], r2[300];
    check(!uname(&u) && !strcmp(u.sysname, "Linux") && !strcmp(u.machine, "x86_64"), "uname");
    check(!getrlimit(RLIMIT_STACK, &lim) && lim.rlim_cur >= 1 << 20 && !getrlimit(RLIMIT_NOFILE, &lim) && lim.rlim_cur >= 256, "getrlimit");
    check(getrandom(r1, 300, 0) == 300 && getrandom(r2, 300, 0) == 300 && memcmp(r1, r2, 300), "getrandom");
    check(getpid() > 0 && getppid() > 0 && gettid() == getpid() && getuid() != 0 && geteuid() == getuid(), "kimlik: root degil");
    check(error_of(syscall(600)) == ENOSYS && error_of(syscall(1000000)) == ENOSYS && error_of(syscall(-1)) == ENOSYS, "olmayan cagri -> ENOSYS");
}

/* ── fork, execve, wait, thread ── */

static char g_page[3][4096] __attribute__((aligned(4096)));

static void test_fork(void) {
    fflush(stdout);
    char *heap = malloc(1 << 20);
    int *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    volatile double real = 1.5;
    memset(heap, 7, 1 << 20);
    memset(g_page, 1, sizeof(g_page));
    pid_t me = getpid(), pid = fork();
    if (pid == 0) {
        int ok = getpid() != me && getppid() == me && gettid() == getpid() && g_tls == 42 && real == 1.5 && heap[99999] == 7 && g_page[1][5] == 1;
        memset(heap, 9, 1 << 20);
        g_page[1][5] = 2;
        g_tls = 1;
        _exit(ok && heap[5] == 9 && g_page[1][5] == 2 ? 33 : 1);
    }
    real += 1;
    g_page[0][5] = 3;                                    /* baba da yazar: çocuk bunu görmemeli */
    int st = status_of(pid), ok = 1;
    check(exited(st, 33), "fork: cocuk babasinin kopyasidir");
    for (int i = 0; i < 1 << 20; i++) ok &= heap[i] == 7;
    check(ok && g_page[1][5] == 1 && g_page[0][5] == 3 && g_tls == 42 && real == 2.5, "fork: cocugun yazdigi babada gorunmez");
    free(heap);

    if (shared != MAP_FAILED) {
        *shared = 1;
        pid = fork();
        if (pid == 0) { *shared = 77; _exit(0); }
        check(exited(status_of(pid), 0) && *shared == 77, "fork: MAP_SHARED ortak kalir");
        munmap(shared, 4096);
    } else check(0, "fork: MAP_SHARED ortak kalir");

    /* Kernel'in programın sayfasına yazması da kopyalatır (read, getrandom) */
    int p[2];
    ok = !pipe2(p, O_CLOEXEC) && fcntl(p[0], F_GETFD) == FD_CLOEXEC && (fcntl(p[1], F_GETFL) & O_ACCMODE) == O_WRONLY;
    check(ok, "pipe2 ve fcntl");
    memset(g_page, 4, sizeof(g_page));
    pid = fork();
    if (pid == 0) _exit(read(p[0], g_page[2], 100) == 100 && g_page[2][0] == 8 && g_page[2][100] == 4 ? 0 : 1);
    char out[100];
    memset(out, 8, sizeof(out));
    ok = write(p[1], out, 100) == 100;
    st = status_of(pid);
    check(ok && exited(st, 0) && g_page[2][0] == 4, "fork: kernel'in yazdigi da yalnizca cocuga gider");
    close(p[0]); close(p[1]);

    /* Salt okunur sayfa çocukta da yazılamaz; izin geri gelince kopya yapılır */
    mprotect(g_page[1], 4096, PROT_READ);
    pid = fork();
    if (pid == 0) { mprotect(g_page[1], 4096, PROT_READ | PROT_WRITE); g_page[1][0] = 55; _exit(g_page[1][0] == 55 ? 0 : 1); }
    st = status_of(pid);
    mprotect(g_page[1], 4096, PROT_READ | PROT_WRITE);
    check(exited(st, 0) && g_page[1][0] == 4, "fork: mprotect'ten sonra da kopya");
    pid = fork();
    if (pid == 0) { mprotect(g_page[1], 4096, PROT_READ); g_page[1][0] = 1; _exit(0); }
    st = status_of(pid);
    check(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV, "salt okunur sayfaya yazan cocuk SIGSEGV ile biter");

    int depth = 0;
    for (; depth < 4 && (pid = fork()) == 0; depth++) g_page[0][0] = (char)depth;
    if (depth) { st = depth < 4 ? status_of(pid) : 0; _exit(depth == 4 || exited(st, 0) ? 0 : 1); }
    check(exited(status_of(pid), 0), "fork: bes kusak");
    int good = 0;
    for (int i = 0; i < 100; i++) { pid = fork(); if (pid == 0) { g_page[0][i] = 1; _exit(i); } good += exited(status_of(pid), i); }
    check(good == 100, "100 kez fork ve wait");
    check(error_of(waitpid(-1, &st, 0)) == ECHILD && error_of(waitpid(1, &st, WNOHANG)) == ECHILD, "cocuk yoksa ECHILD");
}

static void test_exec(void) {
    char *av[] = { "linuxtest", "exit", NULL }, *none[] = { NULL };
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) { execve("/proc/self/exe", av, none); _exit(1); }
    check(exited(status_of(pid), 51), "fork + execve");
    pid = vfork();
    if (pid == 0) { execve("/proc/self/exe", av, none); _exit(1); }
    check(exited(status_of(pid), 51), "vfork + execve");
    volatile int seen = 0;
    pid = vfork();
    if (pid == 0) { seen = 5; _exit(3); }
    check(seen == 5 && exited(status_of(pid), 3), "vfork: bellek ortak, baba bekler");
    check(posix_spawn(&pid, "/proc/self/exe", NULL, NULL, av, none) == 0 && exited(status_of(pid), 51), "posix_spawn");
    check(posix_spawn(&pid, "/yok", NULL, NULL, av, none) == ENOENT, "posix_spawn: olmayan program -> ENOENT");
    check(error_of(execve("/yok", av, none)) == ENOENT && error_of(syscall(SYS_execve, "/proc/self/exe", 16, 0)) == EFAULT, "basarisiz execve programi bozmaz");
}

/* ── Sinyaller ── */

static volatile sig_atomic_t g_got, g_last, g_sender, g_code, g_onstack;
static volatile uintptr_t g_addr;
static sigjmp_buf g_jump;
static char g_altstack[65536];

static void on_signal(int sig, siginfo_t *i, void *uc) {
    char here;
    volatile double noise = sig * 3.25;
    noise *= 2;
    g_got++; g_last = sig; g_sender = i->si_pid; g_code = i->si_code;
    g_onstack = &here >= g_altstack && &here < g_altstack + sizeof(g_altstack) && ((uintptr_t)__builtin_frame_address(0) & 15) == 0;
    (void)uc; (void)noise;
}
static void on_fault(int sig, siginfo_t *i, void *uc) { (void)uc; g_last = sig; g_code = i->si_code; g_addr = (uintptr_t)i->si_addr; siglongjmp(g_jump, 1); }
/* JavaScript derleyicisi gibi: hatalı komutun adresini değiştirip sürdürür */
static void on_skip(int sig, siginfo_t *i, void *uc) { (void)sig; (void)i; ((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP] += 2; ((ucontext_t *)uc)->uc_mcontext.gregs[REG_RBX] = 77; g_got++; }

static void handle(int sig, void (*fn)(int, siginfo_t *, void *), int flags) {
    struct sigaction a;
    memset(&a, 0, sizeof(a));
    a.sa_sigaction = fn;
    a.sa_flags = SA_SIGINFO | flags;
    sigaction(sig, &a, NULL);
}

static void *interrupted(void *arg) { struct timespec ts = { 5, 0 }; (void)arg; int r = nanosleep(&ts, &ts); return (void *)(intptr_t)(r == -1 && errno == EINTR && ts.tv_sec <= 4); }
static void *spinner(void *arg) { volatile int *stop = arg; double x = 1; while (!*stop) x = x * 1.0000001; return (void *)(intptr_t)(x > 0); }

static void test_signals(void) {
    handle(SIGUSR1, on_signal, 0);
    volatile double keep = 2.5;
    register double live __asm__("xmm9") = keep;
    __asm__ volatile ("" : "+x"(live));
    raise(SIGUSR1);
    check(g_got == 1 && g_last == SIGUSR1 && g_sender == getpid() && keep * 2 == 5.0, "raise ve isleyici");
    sigset_t s, old, pend;
    sigemptyset(&s); sigaddset(&s, SIGUSR1);
    sigprocmask(SIG_BLOCK, &s, &old);
    kill(getpid(), SIGUSR1); kill(getpid(), SIGUSR1);
    int held = g_got == 1 && !sigpending(&pend) && sigismember(&pend, SIGUSR1);
    sigprocmask(SIG_SETMASK, &old, NULL);
    check(held && g_got == 2, "kapali sinyal bekler, acilinca bir kez gelir");

    stack_t ss = { .ss_sp = g_altstack, .ss_size = sizeof(g_altstack) }, was;
    sigaltstack(&ss, NULL);
    handle(SIGUSR2, on_signal, SA_ONSTACK);
    raise(SIGUSR2);
    check(g_last == SIGUSR2 && g_onstack && !sigaltstack(NULL, &was) && was.ss_sp == g_altstack && was.ss_flags == 0, "ayri sinyal yigini");

    handle(SIGSEGV, on_fault, SA_ONSTACK);
    volatile int ok = 1;
    for (volatile int i = 0; i < 100; i++) if (!sigsetjmp(g_jump, 1)) { *(volatile int *)(uintptr_t)(0x1000 + i * 8) = 1; ok = 0; } else ok &= g_addr == (uintptr_t)(0x1000 + i * 8) && g_code == SEGV_MAPERR;
    check(ok, "SIGSEGV yakalanir ve program surer (100 kez)");
    mprotect(g_page[1], 4096, PROT_READ);
    if (!sigsetjmp(g_jump, 1)) { g_page[1][7] = 1; ok = 0; } else ok = g_addr == (uintptr_t)&g_page[1][7] && g_code == SEGV_ACCERR;
    mprotect(g_page[1], 4096, PROT_READ | PROT_WRITE);
    check(ok, "salt okunur sayfa: SEGV_ACCERR ve adresi");
    handle(SIGFPE, on_fault, 0);
    volatile int zero = 0;
    if (!sigsetjmp(g_jump, 1)) { zero = 5 / zero; ok = 0; } else ok = g_last == SIGFPE && g_code == FPE_INTDIV;
    check(ok, "sifira bolme: SIGFPE");
    handle(SIGILL, on_skip, 0);
    uint64_t rbx = 1;
    __asm__ volatile ("ud2" : "+b"(rbx));
    check(rbx == 77, "isleyici yazmaclari ve adresi degistirebilir");
    signal(SIGSEGV, SIG_DFL); signal(SIGFPE, SIG_DFL); signal(SIGILL, SIG_DFL);

    /* Bekleyen çağrıyı keser; SA_RESTART ile sürer */
    int p[2], st;
    char c = 0;
    fflush(stdout);
    if (pipe(p)) return;
    pid_t me = getpid(), pid = fork();
    if (pid == 0) { usleep(100000); kill(me, SIGUSR1); usleep(100000); kill(me, SIGUSR2); usleep(100000); _exit(write(p[1], "x", 1) != 1); }
    handle(SIGUSR2, on_signal, SA_RESTART);
    int e = error_of(read(p[0], &c, 1)), got = g_got;
    ok = read(p[0], &c, 1) == 1 && c == 'x' && g_got == got + 1 && g_sender == pid;
    check(e == EINTR && ok, "read: EINTR, SA_RESTART ile yeniden baslar");
    status_of(pid);

    got = g_got;
    handle(SIGCHLD, on_signal, 0);
    pid = fork();
    if (pid == 0) _exit(9);
    sigprocmask(SIG_BLOCK, &s, NULL);
    for (int i = 0; i < 100 && g_got == got; i++) usleep(20000);
    check(g_got == got + 1 && g_last == SIGCHLD && g_sender == pid && g_code == CLD_EXITED && exited(status_of(pid), 9), "SIGCHLD");
    signal(SIGCHLD, SIG_IGN);
    pid = fork();
    if (pid == 0) _exit(0);
    check(error_of(waitpid(pid, &st, 0)) == ECHILD, "SIGCHLD yok sayilinca cocuk beklenmez");
    signal(SIGCHLD, SIG_DFL);

    signal(SIGPIPE, SIG_IGN);
    close(p[0]);
    ok = error_of(write(p[1], "x", 1)) == EPIPE;
    pid = fork();
    if (pid == 0) { signal(SIGPIPE, SIG_DFL); if (write(p[1], "x", 1)) {} _exit(0); }
    st = status_of(pid);
    check(ok && WIFSIGNALED(st) && WTERMSIG(st) == SIGPIPE, "SIGPIPE ve EPIPE");
    close(p[1]);

    pid = fork();
    if (pid == 0) abort();
    st = status_of(pid);
    check(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT, "abort: SIGABRT");
    pid = fork();
    if (pid == 0) for (;;) { }                             /* çağrı yapmayan program da ölür */
    usleep(50000);
    ok = !kill(pid, SIGTERM);
    st = status_of(pid);
    check(ok && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM, "hesap yapan cocuga SIGTERM");
    pid = fork();
    if (pid == 0) { signal(SIGTERM, SIG_IGN); for (;;) pause(); }
    usleep(50000);
    kill(pid, SIGTERM);
    ok = waitpid(pid, &st, WNOHANG) == 0 && !kill(pid, SIGKILL);
    st = status_of(pid);
    check(ok && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL && error_of(kill(pid, 0)) == ESRCH, "SIGKILL yok sayilamaz");

    pid = fork();
    if (pid == 0) { raise(SIGKILL); _exit(0); }
    st = status_of(pid);
    check(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "kendine SIGKILL");

    struct timespec ts = { 0, 30000000 };
    sigemptyset(&s); sigaddset(&s, SIGUSR1);
    sigprocmask(SIG_BLOCK, &s, NULL);
    ok = error_of(sigtimedwait(&s, NULL, &ts)) == EAGAIN;
    siginfo_t si;
    kill(getpid(), SIGUSR1);
    got = g_got;
    ok &= sigwaitinfo(&s, &si) == SIGUSR1 && si.si_pid == getpid() && g_got == got;
    kill(getpid(), SIGUSR1);
    sigemptyset(&s);
    ok &= error_of(sigsuspend(&s)) == EINTR && g_got == got + 1 && !sigprocmask(SIG_BLOCK, NULL, &pend) && sigismember(&pend, SIGUSR1);
    sigemptyset(&s);
    sigprocmask(SIG_SETMASK, &s, NULL);
    check(ok, "sigtimedwait, sigwaitinfo, sigsuspend");
    handle(SIGUSR1, on_signal, SA_RESETHAND);
    raise(SIGUSR1);
    struct sigaction now_act;
    check(!sigaction(SIGUSR1, NULL, &now_act) && now_act.sa_handler == SIG_DFL && error_of(sigaction(SIGKILL, &now_act, NULL)) == EINVAL && error_of(kill(getpid(), 99)) == EINVAL, "SA_RESETHAND ve gecersiz sinyal");
}

static void test_alarm(void) {
    struct itimerval v = { { 0, 20000 }, { 0, 30000 } }, was;
    handle(SIGALRM, on_signal, 0);
    int from = g_got;
    double t = now(CLOCK_MONOTONIC);
    int ok = !setitimer(ITIMER_REAL, &v, NULL);
    while (g_got < from + 3 && now(CLOCK_MONOTONIC) - t < 5) pause();
    double took = now(CLOCK_MONOTONIC) - t;
    check(ok && g_got >= from + 3 && g_last == SIGALRM && took >= 0.068 && took < 3, "setitimer: tekrarlayan SIGALRM");
    ok = !getitimer(ITIMER_REAL, &was) && was.it_interval.tv_usec == 20000;
    memset(&v, 0, sizeof(v));
    setitimer(ITIMER_REAL, &v, NULL);
    from = g_got;
    usleep(60000);
    check(ok && g_got == from && !getitimer(ITIMER_REAL, &was) && !was.it_value.tv_sec && !was.it_value.tv_usec, "setitimer: kapatilir");
    /* Araya giren hesap da kesilir: programa dönmeden sinyal gelmeliydi */
    v.it_value.tv_usec = 20000;
    setitimer(ITIMER_REAL, &v, NULL);
    for (t = now(CLOCK_MONOTONIC); g_got == from && now(CLOCK_MONOTONIC) - t < 5; ) { }
    check(g_got == from + 1, "setitimer: calisan programi keser");
    ok = alarm(100) == 0;
    unsigned left = alarm(0);
    check(ok && left >= 99 && left <= 100 && alarm(0) == 0, "alarm");
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) { signal(SIGALRM, SIG_DFL); v.it_value.tv_usec = 10000; setitimer(ITIMER_REAL, &v, NULL); for (;;) pause(); }
    int st = 0;
    waitpid(pid, &st, 0);
    check(WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM, "alarm: isleyicisiz program biter");
}

static void test_groups(void) {
    fflush(stdout);
    pid_t me = getpgrp(), kid[2];
    for (int i = 0; i < 2; i++) if ((kid[i] = fork()) == 0) { for (;;) pause(); }
    int ok = me > 0 && getpgid(kid[0]) == me && getsid(kid[0]) == getsid(0);
    ok = ok && !setpgid(kid[0], 0) && !setpgid(kid[1], kid[0]) && getpgid(kid[1]) == kid[0] && getpgrp() == me;
    check(ok && error_of(setpgid(kid[1], 999999)) == EPERM && error_of(getpgid(999999)) == ESRCH && error_of(setpgid(1, 1)) == ESRCH, "islem grubu kurulur, cocuklar katilir");
    int st[2] = { 0, 0 };
    ok = !kill(-kid[0], 0) && waitpid(-kid[0], st, WNOHANG) == 0 && !kill(-kid[0], SIGTERM);
    pid_t a = waitpid(-kid[0], &st[0], 0), b = waitpid(-kid[0], &st[1], 0);
    ok = ok && a > 0 && b > 0 && a != b && WTERMSIG(st[0]) == SIGTERM && WTERMSIG(st[1]) == SIGTERM;
    check(ok && error_of(kill(-kid[0], 0)) == ESRCH && error_of(waitpid(-kid[0], st, 0)) == ECHILD, "kill(-grup) ve waitpid(-grup)");
    if ((kid[0] = fork()) == 0) _exit(setsid() == getpid() && getpgrp() == getpid() && getsid(0) == getpid() && error_of(setsid()) == EPERM && error_of(setpgid(0, 0)) == EPERM ? 0 : 1);
    waitpid(kid[0], st, 0);
    check(st[0] == 0, "setsid");
}

static void test_thread_signals(void) {
    pthread_t t;
    void *r = NULL;
    handle(SIGUSR1, on_signal, 0);
    int ok = !pthread_create(&t, NULL, interrupted, NULL), got = g_got;
    usleep(100000);
    ok = ok && !pthread_kill(t, SIGUSR1) && !pthread_join(t, &r);
    check(ok && r && g_got == got + 1, "uyuyan thread'e sinyal: EINTR ve kalan sure");
    volatile int stop = 0;
    ok = !pthread_create(&t, NULL, spinner, (void *)&stop);
    got = g_got;
    for (int i = 0; ok && i < 50; i++) { int was = g_got; pthread_kill(t, SIGUSR1); for (int k = 0; k < 500 && g_got == was; k++) usleep(1000); }
    stop = 1;
    check(ok && g_got == got + 50 && !pthread_join(t, &r) && r, "hesap yapan thread'e 50 sinyal");
    ok = !pthread_create(&t, NULL, interrupted, NULL) && !pthread_cancel(t) && !pthread_join(t, &r);
    check(ok && r == PTHREAD_CANCELED, "pthread_cancel");
    signal(SIGUSR1, SIG_DFL);
}

/* ── Bekleme: poll, select, epoll, eventfd, memfd ── */

static void test_waiting(void) {
    int p[2], q[2], ok;
    char c;
    if (pipe2(p, O_NONBLOCK) || pipe(q)) { check(0, "pipe"); return; }
    struct pollfd pf[3] = { { p[0], POLLIN, 0 }, { p[1], POLLOUT, 0 }, { -1, POLLIN, 9 } };
    double t = now(CLOCK_MONOTONIC);
    ok = poll(pf, 3, 0) == 1 && !pf[0].revents && pf[1].revents == POLLOUT && !pf[2].revents && poll(pf, 1, 30) == 0 && now(CLOCK_MONOTONIC) - t >= 0.029;
    if (write(p[1], "a", 1)) {}
    ok &= poll(pf, 1, -1) == 1 && pf[0].revents == POLLIN;
    pf[2].fd = 88;
    ok &= poll(&pf[2], 1, -1) == 1 && pf[2].revents == POLLNVAL;
    check(ok, "poll");

    fd_set rd, wr;
    FD_ZERO(&rd); FD_ZERO(&wr);
    FD_SET(p[0], &rd); FD_SET(q[0], &rd); FD_SET(p[1], &wr);
    struct timeval tv = { 1, 0 };
    ok = select(q[1] + 1, &rd, &wr, NULL, &tv) == 2 && FD_ISSET(p[0], &rd) && !FD_ISSET(q[0], &rd) && FD_ISSET(p[1], &wr);
    FD_ZERO(&rd); FD_SET(q[0], &rd);
    tv = (struct timeval){ 0, 30000 };
    t = now(CLOCK_MONOTONIC);
    ok &= select(q[0] + 1, &rd, NULL, NULL, &tv) == 0 && now(CLOCK_MONOTONIC) - t >= 0.029 && !FD_ISSET(q[0], &rd);
    FD_SET(50, &rd);                                      /* Linux, tablosunun dışındaki (64+) numaraya bakmaz */
    ok &= error_of(select(51, &rd, NULL, NULL, &tv)) == EBADF;
    check(ok, "select");

    int ep = epoll_create1(EPOLL_CLOEXEC), ev = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    struct epoll_event e = { EPOLLIN, { .u64 = 0x1122334455667788 } }, out[4];
    uint64_t v = 5;
    ok = ep >= 0 && ev >= 0 && fcntl(ep, F_GETFD) == FD_CLOEXEC && (fcntl(ev, F_GETFL) & O_NONBLOCK) && !epoll_ctl(ep, EPOLL_CTL_ADD, ev, &e);
    ok &= epoll_wait(ep, out, 4, 0) == 0 && error_of(read(ev, &v, 8)) == EAGAIN && write(ev, &v, 8) == 8 && epoll_wait(ep, out, 4, -1) == 1;
    ok &= out[0].events == EPOLLIN && out[0].data.u64 == 0x1122334455667788 && read(ev, &v, 8) == 8 && v == 5;
    ok &= !epoll_ctl(ep, EPOLL_CTL_DEL, ev, NULL) && error_of(epoll_ctl(ep, EPOLL_CTL_DEL, ev, NULL)) == ENOENT;
    check(ok, "epoll ve eventfd");

    /* Sinyal beklemeyi keser; maske yalnızca çağrı boyunca değişir */
    sigset_t s, none, cur;
    sigemptyset(&none); sigemptyset(&s); sigaddset(&s, SIGUSR1);
    handle(SIGUSR1, on_signal, SA_RESTART);
    sigprocmask(SIG_BLOCK, &s, NULL);
    struct timespec ts = { 2, 0 };
    int got = g_got;
    pf[0].fd = q[0];
    raise(SIGUSR1); ok = error_of(ppoll(pf, 1, &ts, &none)) == EINTR && g_got == got + 1;
    raise(SIGUSR1); ok &= error_of(epoll_pwait(ep, out, 4, 2000, &none)) == EINTR && g_got == got + 2;
    FD_ZERO(&rd); FD_SET(q[0], &rd);
    raise(SIGUSR1); ok &= error_of(pselect(q[0] + 1, &rd, NULL, NULL, &ts, &none)) == EINTR && g_got == got + 3;
    ok &= !sigprocmask(SIG_BLOCK, NULL, &cur) && sigismember(&cur, SIGUSR1);
    sigprocmask(SIG_UNBLOCK, &s, NULL);
    signal(SIGUSR1, SIG_DFL);
    check(ok, "ppoll, pselect, epoll_pwait: sinyal ve maske");
    while (read(p[0], &c, 1) == 1) { }
    close(p[0]); close(p[1]); close(q[0]); close(q[1]); close(ep); close(ev);

    int fd = memfd_create("deneme", MFD_CLOEXEC);
    ok = fd >= 0 && !ftruncate(fd, 8192);
    int *m = ok ? mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    ok = m != MAP_FAILED;
    fflush(stdout);
    pid_t pid = ok ? fork() : -1;
    if (pid == 0) { m[1024] = 1234; _exit(0); }
    ok = ok && exited(status_of(pid), 0) && m[1024] == 1234 && lseek(fd, 4096, SEEK_SET) == 4096 && read(fd, &ok, 4) == 4 && ok == 1234;
    check(ok, "memfd fork'tan sonra ortak");
    struct stat ms;
    ok = !fallocate(fd, 0, 4096, 20000) && !fstat(fd, &ms) && ms.st_size == 24096 && !fallocate(fd, 0, 0, 1) && !fstat(fd, &ms) && ms.st_size == 24096;
    check(ok && m[1024] == 1234 && error_of(fallocate(fd, 0, 0, 0)) == EINVAL && error_of(fallocate(999, 0, 0, 1)) == EBADF, "fallocate: memfd buyur, icerik kalir");
    close(fd);

    cpu_set_t cpus;
    siginfo_t si = { 0 };
    pid = fork();
    if (pid == 0) _exit(44);
    ok = !waitid(P_PID, (id_t)pid, &si, WEXITED) && si.si_pid == pid && si.si_status == 44 && si.si_code == CLD_EXITED;
    check(ok && !sched_getaffinity(0, sizeof(cpus), &cpus) && CPU_COUNT(&cpus) >= 1, "waitid ve sched_getaffinity");
}

/* ── Dosya ve klasör yönetimi: yalnızca /tmp'ye yazılabiliyorsa (ZeruX'ta ext2 bölümü) ── */

static int has_entry(const char *dir, const char *name, int *count) {
    DIR *d = opendir(dir);
    int found = 0;
    *count = 0;
    for (struct dirent *e; d && (e = readdir(d)); (*count)++) found |= !strcmp(e->d_name, name);
    if (d) closedir(d);
    return found;
}

/* Kernel dosya kayıtlarını sınırlı tutar: çoğu açıkken, derin klasörler arası taşıma kendi kullandığı kaydı başkasına vermemeli */
static volatile int g_walk;
static void *walker(void *unused) {
    char path[32];
    struct stat st;
    for (int i = 0; g_walk; i++) { snprintf(path, sizeof(path), "k%03d", i % 400); stat(path, &st); }
    return unused;
}

static void test_many_files(void) {
    static const char D[] = "/tmp/linuxtest.k";
    static int fd[400];
    char path[300] = "", to[320], back[16];
    pthread_t t;
    struct stat a, b;
    if (mkdir(D, 0755) && errno != EEXIST) return;
    int ok = !chdir(D), deep = 0;
    for (int i = 0; i < 400; i++) {
        snprintf(to, sizeof(to), "k%03d", i);
        ok &= (fd[i] = open(to, O_CREAT | O_EXCL | O_RDWR, 0644)) >= 0;
        if (i >= 250 && fd[i] >= 0) close(fd[i]);            /* 250'si açık kalır */
    }
    for (; deep < 40; deep++) { strcat(path, deep ? "/d" : "d"); ok &= !mkdir(path, 0755); }
    ok = ok && !mkdir("gezen", 0755) && !stat("gezen", &a);
    g_walk = 1;
    int walking = !pthread_create(&t, NULL, walker, NULL), moved = 0;
    snprintf(to, sizeof(to), "%s/gezen", path);
    for (; ok && moved < 60; moved++) if (rename("gezen", to) || stat(to, &b) || b.st_ino != a.st_ino || rename(to, "gezen")) break;
    g_walk = 0;
    if (walking) pthread_join(t, NULL);
    check(ok && walking && moved == 60 && !stat("gezen", &b) && b.st_ino == a.st_ino, "cok acik dosya varken derin klasorler arasi tasima");
    for (int i = 0; i < 400; i++) { snprintf(back, sizeof(back), "k%03d", i); ok &= !unlink(back); if (i < 250) close(fd[i]); }
    ok &= !rmdir("gezen");
    for (; deep; deep--) { ok &= !rmdir(path); path[deep > 1 ? 2 * (deep - 1) - 1 : 0] = '\0'; }
    check(ok && !chdir("/") && !rmdir(D), "derin klasorler ve dosyalar silinir, yazma surer");
}

static void test_folders(void) {
    static const char D[] = "/tmp/linuxtest.d";
    char path[64], text[8192];
    int n, ok;
    if (mkdir(D, 0755) && errno != EEXIST) return;
    check(!chdir(D) && getcwd(path, sizeof(path)) && !strcmp(path, D), "mkdir, chdir, getcwd");

    ok = 1;
    for (int i = 0; i < 200; i++) {                          /* bir getdents64 çağrısına sığmayacak kadar */
        snprintf(path, sizeof(path), "dosya-uzun-adli-%03d", i);
        int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0644);
        ok &= fd >= 0 && write(fd, path, 4) == 4 && !close(fd);
    }
    ok &= has_entry(".", "dosya-uzun-adli-199", &n) && n == 202;
    check(ok, "200 dosya: olustur ve listele");
    check(error_of(open("dosya-uzun-adli-000", O_RDONLY | O_DIRECTORY)) == ENOTDIR && error_of(rmdir(D)) != 0, "O_DIRECTORY ve dolu klasor");
    static char junk[8192];                                  /* içeriği dizin sanılırsa dosya sistemi "hasarlı" olur */
    memset(junk, 0xA7, sizeof(junk));
    int jf = open("dosya-uzun-adli-001", O_RDWR | O_TRUNC);
    ok = write(jf, junk, sizeof(junk)) == sizeof(junk) && error_of(open("dosya-uzun-adli-001/alt", O_RDONLY)) == ENOTDIR && error_of(open("dosya-uzun-adli-001/alt", O_CREAT | O_WRONLY, 0600)) == ENOTDIR;
    ok = ok && error_of(mkdir("dosya-uzun-adli-001/alt", 0700)) == ENOTDIR && error_of(unlink("dosya-uzun-adli-001/alt")) == ENOTDIR && error_of(access("dosya-uzun-adli-001/alt", F_OK)) == ENOTDIR;
    check(ok && !fsync(jf) && write(jf, "y", 1) == 1 && !close(jf), "dosyanin altinda ad -> ENOTDIR, yazma surer");
    struct stat s1, s2;
    int p1[2], p2[2];
    ok = !pipe(p1) && !pipe(p2) && !fstat(p1[0], &s1) && !fstat(p2[0], &s2);
    check(ok && (s1.st_ino != s2.st_ino || s1.st_dev != s2.st_dev), "iki borunun kimligi ayri");
    close(p1[0]); close(p1[1]); close(p2[0]); close(p2[1]);

    for (size_t i = 0; i < sizeof(text); i++) text[i] = (char)(i * 7);
    int fd = open("yeni", O_CREAT | O_TRUNC | O_RDWR, 0644);
    ok = fd >= 0 && write(fd, text, sizeof(text)) == sizeof(text) && !fsync(fd) && !rename("yeni", "dosya-uzun-adli-005");
    const char *m = ok ? mmap(NULL, sizeof(text), PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    ok = ok && m != MAP_FAILED && !memcmp(m, text, sizeof(text));
    if (fd >= 0) close(fd);
    struct stat st;
    ok = ok && !stat("dosya-uzun-adli-005", &st) && st.st_size == sizeof(text) && !memcmp(m, text, sizeof(text)) && access("yeni", F_OK);
    check(ok, "rename var olanin ustune yazar, mmap kapanan dosyada gecerli");

    /* Dosya sayfaları: paylaşılan görünüm, özel kopya, dosyanın sonundan ötesi */
    enum { LONG = 300000 };
    fd = open("uzun", O_CREAT | O_TRUNC | O_RDWR, 0644);
    ok = fd >= 0;
    for (int at = 0; ok && at < LONG; at += n) ok = (n = (int)write(fd, text + at % (int)sizeof(text), at + (int)sizeof(text) > LONG ? LONG - at : (int)sizeof(text))) > 0;
    char *own = mmap(NULL, 90 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0), *all = mmap(NULL, 90 * 4096, PROT_READ, MAP_SHARED, fd, 0);
    ok = ok && own != MAP_FAILED && all != MAP_FAILED;
    for (int i = 0; ok && i < LONG; i += 1021) ok = own[i] == (char)(i % (int)sizeof(text) * 7) && all[i] == own[i];
    check(ok && !all[LONG], "buyuk dosya eslemede bayt bayt ayni, artani sifir");
    if (ok) own[200000] = 'x';
    ok = ok && all[200000] != 'x' && pwrite(fd, "degisti", 7, 100000) == 7 && !memcmp(all + 100000, "degisti", 7) && own[200000] == 'x';
    check(ok, "ozel esleme dosyaya yazmaz, dosyaya yazilan eslemede gorunur");
    pid_t child = ok ? fork() : -1;
    if (child == 0) { own[200000] = 'y'; _exit(own[200001] == all[200001] && all[200000] != 'y' ? 7 : 8); }
    int st2 = 0;
    check(child > 0 && waitpid(child, &st2, 0) == child && WEXITSTATUS(st2) == 7 && own[200000] == 'x', "esleme fork'tan sonra da calisir");
    handle(SIGBUS, on_fault, 0);
    g_last = 0;
    if (!sigsetjmp(g_jump, 1)) g_last = ((volatile char *)all)[80 * 4096] ? 0 : 0;
    check(g_last == SIGBUS && g_code == BUS_ADRERR && g_addr == (uintptr_t)all + 80 * 4096, "dosyanin sonundan otesi SIGBUS");
    signal(SIGBUS, SIG_DFL);
    close(fd);
    unlink("uzun");
    check(!memcmp(all + 100000, "degisti", 7) && !munmap(own, 90 * 4096) && !munmap(all, 90 * 4096), "silinen dosyanin eslemesi durur");

    /* Açık klasöre göre yollar */
    int dir = open(D, O_RDONLY | O_DIRECTORY), sub = mkdirat(dir, "alt", 0755) ? -1 : openat(dir, "alt", O_RDONLY | O_DIRECTORY);
    fd = openat(sub, "../betik", O_CREAT | O_WRONLY | O_TRUNC, 0755);
    static const char SCRIPT[] = "#! /bin/linuxtest betik arg \nbu satir okunmaz\n";
    ok = dir >= 0 && sub >= 0 && fd >= 0 && write(fd, SCRIPT, sizeof(SCRIPT) - 1) == sizeof(SCRIPT) - 1 && !close(fd) &&
         !fstatat(dir, "betik", &st, 0) && st.st_size == sizeof(SCRIPT) - 1 && !faccessat(sub, "../betik", F_OK, 0);
    ok = ok && !fchdir(sub) && getcwd(path, sizeof(path)) && !strcmp(path, "/tmp/linuxtest.d/alt") && !chdir(D);
    ok = ok && error_of(openat(fd, "yok", O_RDONLY)) == EBADF && error_of(openat(1, "yok", O_RDONLY)) == ENOTDIR;
    check(ok && !unlinkat(dir, "alt", AT_REMOVEDIR), "acik klasore gore yollar: openat, mkdirat, fstatat, fchdir");
    close(dir); close(sub);
    if (!access("/bin/linuxtest", F_OK)) {
        child = fork();
        if (child == 0) { execl("./betik", "degisir", "son", (char *)NULL); _exit(1); }
        check(child > 0 && waitpid(child, &st2, 0) == child && WIFEXITED(st2) && WEXITSTATUS(st2) == 52, "#! betigi: yorumlayici, argumani, betigin yolu, kalanlar");
    }
    unlink("betik");

    ok = 1;
    for (int i = 0; i < 200; i++) { snprintf(path, sizeof(path), "dosya-uzun-adli-%03d", i); ok &= !unlink(path); }
    check(ok && !chdir("/") && !rmdir(D) && error_of(chdir(D)) == ENOENT, "unlink ve rmdir");
    check(error_of(open("/bin/linuxtest.yeni", O_CREAT | O_WRONLY, 0755)) == EACCES, "program klasorune yazilamaz");
}

/* ── Bağlar, izinler, zamanlar (ext2) ──────────────────────────────────── */

static int content_is(const char *path, const char *want) {
    char b[64];
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof(b));
    if (fd >= 0) close(fd);
    return n == (ssize_t)strlen(want) && !memcmp(b, want, (size_t)n);
}

static int put_file(const char *path, const char *text, int mode) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, mode);
    return fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text) && !close(fd);
}

static void test_links(void) {
    static const char D[] = "/tmp/linuxtest.b";
    char text[256];
    struct stat st, st2;
    if (mkdir(D, 0755) || chdir(D)) return;
    int ok = put_file("asil", "icerik", 0644) && !symlink("asil", "bag") && !mkdir("alt", 0755) && !symlink("/tmp/linuxtest.b/alt", "klasor") && put_file("klasor/ic", "ic", 0644);
    ok = ok && content_is("bag", "icerik") && content_is("alt/ic", "ic") && readlink("bag", text, sizeof(text)) == 4 && !memcmp(text, "asil", 4);
    ok = ok && !lstat("bag", &st) && S_ISLNK(st.st_mode) && st.st_size == 4 && !stat("bag", &st) && S_ISREG(st.st_mode) && st.st_size == 6 && error_of(readlink("asil", text, 9)) == EINVAL;
    check(ok, "sembolik bag: dosya, mutlak hedefli klasor, lstat, readlink");
    ok = !chdir("klasor") && getcwd(text, sizeof(text)) && !strcmp(text, "/tmp/linuxtest.b/alt") && !chdir(D);
    check(ok && realpath("klasor/../bag", text) && !strcmp(text, "/tmp/linuxtest.b/asil"), "bagli klasorde getcwd, realpath");

    ok = error_of(open("bag", O_RDONLY | O_NOFOLLOW)) == ELOOP && !symlink("dongu2", "dongu1") && !symlink("dongu1", "dongu2") && error_of(open("dongu1", O_RDONLY)) == ELOOP;
    ok = ok && !symlink("sonradan", "bos") && error_of(stat("bos", &st)) == ENOENT && error_of(open("bos", O_CREAT | O_EXCL | O_WRONLY, 0644)) == EEXIST;
    ok = ok && put_file("bos", "yeni", 0644) && content_is("sonradan", "yeni") && error_of(symlink("x", "bag")) == EEXIST && error_of(mkdir("bag", 0755)) == EEXIST;
    check(ok, "O_NOFOLLOW, dongu, hedefi olmayan bag");
    ok = !link("asil", "ikiz") && !stat("asil", &st) && !stat("ikiz", &st2) && st.st_ino == st2.st_ino && st.st_dev == st2.st_dev && st.st_nlink == 2;
    ok = ok && !unlink("asil") && content_is("ikiz", "icerik") && !stat("ikiz", &st) && st.st_nlink == 1 && error_of(open("bag", O_RDONLY)) == ENOENT && !unlink("bag");
    check(ok, "ikinci ad (link): ayni inode, ilki silinince durur");
    ok = !symlink("/dev/null", "cop") && !stat("cop", &st) && S_ISCHR(st.st_mode) && put_file("cop", "x", 0644) && !symlink("/proc/self/status", "durum") && !access("durum", R_OK);
    check(ok && !unlink("cop") && !unlink("durum"), "diskteki bag /dev ve /proc'a gider");

    mode_t old = umask(027);
    ok = put_file("izin", "a", 0666) && !stat("izin", &st) && (st.st_mode & 0777) == 0640 && st.st_uid == getuid() && !mkdir("izinli", 0777) && !stat("izinli", &st) && (st.st_mode & 07777) == 0750;
    ok = ok && umask(old) == 027 && !chmod("izin", 0400) && error_of(open("izin", O_WRONLY)) == EACCES && error_of(access("izin", W_OK)) == EACCES && !access("izin", R_OK) && error_of(access("izin", X_OK)) == EACCES;
    int fd = open("izin", O_RDONLY);
    ok = ok && !fchmod(fd, 0) && error_of(open("izin", O_RDONLY)) == EACCES && !chmod("izin", 0600) && !fchown(fd, getuid(), (gid_t)-1) && error_of(chown("izin", 0, 0)) == EPERM;
    close(fd);
    check(ok, "umask, chmod, fchmod, access, chown");
    ok = !chmod("izinli", 0500) && !put_file("izinli/x", "x", 0644) && errno == EACCES && error_of(mkdir("izinli/y", 0755)) == EACCES && !chmod("izinli", 0700) && put_file("izinli/x", "x", 0644) && !unlink("izinli/x");
    check(ok, "yazilamaz klasorde dosya acilmaz");

    struct timespec ts[2] = { { 1000000000, 0 }, { 0, UTIME_OMIT } };
    time_t t = time(NULL);
    ok = !stat("izin", &st) && st.st_mtime >= t - 60 && st.st_mtime <= t + 2 && !utimensat(AT_FDCWD, "izin", ts, 0) && !stat("izin", &st2) && st2.st_atime == 1000000000 && st2.st_mtime == st.st_mtime;
    struct statx x;
    ok = ok && !statx(AT_FDCWD, "izin", 0, STATX_BASIC_STATS, &x) && x.stx_size == 1 && x.stx_atime.tv_sec == 1000000000 && (x.stx_mode & 0777) == 0600 && x.stx_ino == st.st_ino;
    check(ok, "zamanlar: stat, utimensat, statx");
    struct statfs fs;
    check(!statfs(".", &fs) && fs.f_bsize >= 1024 && fs.f_blocks > fs.f_bfree && fs.f_bfree > 0 && fs.f_namelen > 100 && !truncate("izin", 5000) && !stat("izin", &st) && st.st_size == 5000, "statfs ve truncate");

    if (g_zerux) {                                           /* Linux'ta kullanıcının kendi dosyaları olabilir */
        ok = !symlink("/bin", "kacis") && error_of(open("kacis/yeni", O_CREAT | O_WRONLY, 0755)) == EACCES && error_of(open("kacis/linuxtest", O_WRONLY)) == EACCES && error_of(unlink("kacis/linuxtest")) == EACCES;
        ok = ok && error_of(link("/bin/linuxtest", "calinti")) == EACCES && error_of(chmod("kacis/linuxtest", 0777)) == EACCES && !symlink("../../../../../../disk/fat0", "disari") && error_of(stat("disari/cfg", &st)) == ENOENT;
        check(ok && !unlink("kacis") && !unlink("disari"), "bag yazma sinirini ve /linux'u asamaz");
    }
    const char *names[] = { "klasor/ic", "klasor", "dongu1", "dongu2", "bos", "sonradan", "ikiz", "izin" };
    ok = 1;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) ok &= !unlink(names[i]);
    check(ok && !rmdir("alt") && !rmdir("izinli") && !chdir("/") && !rmdir(D), "baglarin kendisi silinir, klasor bos kalir");
}

static int range(int fd, int cmd, int type, off_t start, off_t len) {
    struct flock l = { .l_type = (short)type, .l_whence = SEEK_SET, .l_start = start, .l_len = len };
    return error_of(fcntl(fd, cmd, &l));
}

static void test_locks(void) {
    static const char P[] = "/tmp/linuxtest.k";
    int fd = open(P, O_CREAT | O_RDWR, 0644), st = 0, go[2];
    if (fd < 0) return;
    int ok = !range(fd, F_SETLK, F_WRLCK, 0, 100) && !range(fd, F_SETLK, F_UNLCK, 40, 10) && !range(fd, F_SETLK, F_RDLCK, 200, 0) && !pipe(go);
    pid_t child = fork();
    if (child == 0) {                                        /* babasının kilitleri çocuğa geçmez */
        struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 45, .l_len = 100 };
        ok = range(fd, F_SETLK, F_RDLCK, 39, 1) == EAGAIN && !range(fd, F_SETLK, F_WRLCK, 40, 10) && range(fd, F_SETLK, F_RDLCK, 50, 1) == EAGAIN;
        ok = ok && !range(fd, F_SETLK, F_RDLCK, 5000, 10) && range(fd, F_SETLK, F_WRLCK, 5000, 10) == EAGAIN;
        ok = ok && !fcntl(fd, F_GETLK, &l) && l.l_type == F_WRLCK && l.l_start == 50 && l.l_len == 50 && l.l_pid == getppid();
        ok = ok && write(go[1], "x", 1) == 1 && !range(fd, F_SETLKW, F_WRLCK, 0, 0);      /* babası bırakana dek bekler */
        _exit(ok ? 21 : 1);
    }
    char c;
    ok = ok && read(go[0], &c, 1) == 1 && !usleep(50000) && waitpid(child, &st, WNOHANG) == 0;
    int other = open(P, O_RDONLY);
    ok = ok && range(other, F_SETLK, F_WRLCK, 0, 1) == EBADF;
    close(other);                                            /* POSIX: dosyanın herhangi bir fd'si kapanınca işlemin kilitleri düşer */
    ok = waitpid(child, &st, 0) == child && ok && WIFEXITED(st) && WEXITSTATUS(st) == 21;
    check(ok, "fcntl kilitleri: aralik, bolme, GETLK, bekleme, kapanista dusme");

    int a = open(P, O_RDWR), b = open(P, O_RDWR), a2 = dup(a);
    ok = !flock(a, LOCK_EX) && error_of(flock(b, LOCK_SH | LOCK_NB)) == EAGAIN && !flock(a2, LOCK_SH) && !flock(b, LOCK_SH | LOCK_NB) && !flock(b, LOCK_UN) && !flock(a, LOCK_EX);
    close(a);
    ok = ok && error_of(flock(b, LOCK_EX | LOCK_NB)) == EAGAIN;
    close(a2);
    check(ok && !flock(b, LOCK_EX | LOCK_NB), "flock: acik dosyaya bagli, son kopyayla duser");
    ok = !range(b, F_OFD_SETLK, F_WRLCK, 0, 10) && range(fd, F_OFD_SETLK, F_RDLCK, 5, 1) == EAGAIN && range(fd, F_SETLK, F_RDLCK, 5, 1) == EAGAIN;
    close(b);
    check(ok && !range(fd, F_SETLK, F_WRLCK, 0, 0), "OFD kilitleri ayni islemde de catisir");
    close(fd); close(go[0]); close(go[1]);
    unlink(P);
}

/* ── Soketler ───────────────────────────────────────────────────────────── */

static int send_fd(int s, int fd, const char *text) {
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c;
    struct iovec v = { (void *)text, strlen(text) };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };
    memset(&c, 0, sizeof(c));
    c.h.cmsg_len = CMSG_LEN(sizeof(int)); c.h.cmsg_level = SOL_SOCKET; c.h.cmsg_type = SCM_RIGHTS;
    memcpy(CMSG_DATA(&c.h), &fd, sizeof(fd));
    return sendmsg(s, &m, 0) == (ssize_t)strlen(text);
}

static int receive_fd(int s, char *text, size_t size, int flags) {
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c;
    struct iovec v[2] = { { text, 2 }, { text + 2, size - 2 } };
    struct msghdr m = { .msg_iov = v, .msg_iovlen = 2, .msg_control = &c, .msg_controllen = sizeof(c) };
    int fd = -1;
    ssize_t n = recvmsg(s, &m, flags);
    struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&m) : NULL;
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS && h->cmsg_len == CMSG_LEN(sizeof(int)) && !(m.msg_flags & (MSG_CTRUNC | MSG_TRUNC))) memcpy(&fd, CMSG_DATA(h), sizeof(fd));
    if (n >= 0) text[n] = '\0';
    return fd;
}

enum { FLOOD = 1500000 };
static void *flood(void *arg) {
    static char block[70000];
    for (size_t i = 0; i < sizeof(block); i++) block[i] = (char)(i % 251);
    int s = *(int *)arg, sent = 0;
    while (sent < FLOOD) {
        size_t at = (size_t)sent % 251, n = sizeof(block) - at < (size_t)(FLOOD - sent) ? sizeof(block) - at : (size_t)(FLOOD - sent);
        ssize_t r = write(s, block + at, n);
        if (r != (ssize_t)n) break;                           /* beklemeli yazma hepsini gönderir */
        sent += (int)r;
    }
    shutdown(s, SHUT_WR);
    return (void *)(intptr_t)sent;
}

static void test_local_sockets(void) {
    int p[2], q[2], n, ok;
    char text[64], big[4000];
    ok = !socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, p) && write(p[0], "merhaba", 7) == 7 && recv(p[1], text, 3, MSG_PEEK) == 3 && read(p[1], text, 64) == 7;
    struct stat st;
    check(ok && !memcmp(text, "merhaba", 7) && !fstat(p[0], &st) && S_ISSOCK(st.st_mode) && (fcntl(p[0], F_GETFD) & FD_CLOEXEC), "socketpair, MSG_PEEK, fstat");

    struct ucred cr;
    socklen_t len = sizeof(cr);
    int type = 0;
    ok = !getsockopt(p[0], SOL_SOCKET, SO_PEERCRED, &cr, &len) && len == sizeof(cr) && cr.pid == getpid() && cr.uid == getuid();
    len = sizeof(type);
    check(ok && !getsockopt(p[0], SOL_SOCKET, SO_TYPE, &type, &len) && type == SOCK_STREAM, "SO_PEERCRED ve SO_TYPE");

    int pipes[2], got = -1;
    ok = !pipe(pipes) && send_fd(p[0], pipes[1], "boru");
    close(pipes[1]);
    got = ok ? receive_fd(p[1], text, sizeof(text) - 1, MSG_CMSG_CLOEXEC) : -1;
    ok = got >= 0 && !strcmp(text, "boru") && (fcntl(got, F_GETFD) & FD_CLOEXEC) && write(got, "xy", 2) == 2 && read(pipes[0], text, 8) == 2;
    close(got);
    check(ok && read(pipes[0], text, 8) == 0, "SCM_RIGHTS: acik dosya gecer, son kopya kapaninca boru biter");
    close(pipes[0]);

    /* SO_PASSCRED: çekirdek gönderenin kimliğini ekler, dosyalardan önce gelir */
    int on = 1, cp[2], carried = -1;
    ok = !socketpair(AF_UNIX, SOCK_SEQPACKET, 0, cp) && !setsockopt(cp[1], SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
    fflush(stdout);
    pid_t sender = fork();
    if (sender == 0) _exit(!send_fd(cp[0], cp[0], "kim"));
    union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(cr)) + CMSG_SPACE(sizeof(int))]; } ctl;
    struct iovec part = { text, sizeof(text) };
    struct msghdr mh = { .msg_iov = &part, .msg_iovlen = 1, .msg_control = &ctl, .msg_controllen = sizeof(ctl) };
    ok = ok && recvmsg(cp[1], &mh, 0) > 0;
    memset(&cr, 0, sizeof(cr));
    for (struct cmsghdr *h = ok ? CMSG_FIRSTHDR(&mh) : NULL; h; h = CMSG_NXTHDR(&mh, h)) {
        if (h->cmsg_type == SCM_CREDENTIALS && h->cmsg_len == CMSG_LEN(sizeof(cr))) memcpy(&cr, CMSG_DATA(h), sizeof(cr));
        if (h->cmsg_type == SCM_RIGHTS && cr.pid) memcpy(&carried, CMSG_DATA(h), sizeof(int));
    }
    waitpid(sender, NULL, 0);
    len = sizeof(on); on = 0;
    check(ok && cr.pid == sender && cr.uid == getuid() && carried >= 0 && !getsockopt(cp[1], SOL_SOCKET, SO_PASSCRED, &on, &len) && on == 1, "SO_PASSCRED: gonderenin kimligi ve dosya birlikte gelir");
    close(carried); close(cp[0]); close(cp[1]);

    /* Çocuk bir memfd yollar: iki işlem aynı belleği görür (Firefox'un işlemleri böyle konuşur) */
    pid_t child = fork();
    if (child == 0) {
        int m = memfd_create("ortak", 0);
        char *a = ftruncate(m, 4096) ? MAP_FAILED : mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
        if (a == MAP_FAILED) _exit(1);
        strcpy(a, "cocuktan");
        ok = send_fd(p[0], m, "bellek") && read(p[0], text, 1) == 1 && !strcmp(a, "babadan");
        _exit(ok ? 9 : 1);
    }
    int m = receive_fd(p[1], text, sizeof(text) - 1, 0), status = 0;
    char *a = m >= 0 ? mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0) : MAP_FAILED;
    ok = a != MAP_FAILED && !strcmp(a, "cocuktan");
    if (ok) { strcpy(a, "babadan"); ok = write(p[1], "!", 1) == 1; }
    else close(p[1]);
    check(waitpid(child, &status, 0) == child && ok && WIFEXITED(status) && WEXITSTATUS(status) == 9, "iki islem soketten gecen ortak bellekte");
    if (m >= 0) close(m);

    pthread_t t;
    void *sent = NULL;
    int bad = 0, total = 0;
    ok = !pthread_create(&t, NULL, flood, &p[0]);
    while (ok && (n = (int)read(p[1], big, sizeof(big))) > 0) for (int i = 0; i < n; i++, total++) bad += big[i] != (char)(total % 251);
    if (ok) pthread_join(t, &sent);
    check(ok && !bad && total == FLOOD && (intptr_t)sent == FLOOD, "iki thread: 1,5 MB yerel soketten, yazan dolunca bekler");
    close(p[1]);
    signal(SIGPIPE, SIG_IGN);
    check(error_of(send(p[0], "x", 1, 0)) == EPIPE, "karsisi kapali sokete yazma EPIPE");
    signal(SIGPIPE, SIG_DFL);
    close(p[0]);

    /* İleti sınırları korunur: writev tek ileti */
    struct iovec v[2] = { { "bir", 3 }, { "iki", 3 } };
    ok = !socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0, q) && writev(q[0], v, 2) == 6 && write(q[0], "uc", 2) == 2;
    ok = ok && read(q[1], text, 64) == 6 && !memcmp(text, "biriki", 6) && read(q[1], text, 1) == 1 && error_of(read(q[1], text, 64)) == EAGAIN;
    check(ok, "SEQPACKET: writev tek ileti, sigmayan kesilir, EAGAIN");
    close(q[0]); close(q[1]);

    /* Adlı soket: soyut ad, accept4, epoll */
    struct sockaddr_un un = { .sun_family = AF_UNIX }, who;
    int l = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0), c = socket(AF_UNIX, SOCK_STREAM, 0), ep = epoll_create1(0);
    len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + sprintf(un.sun_path + 1, "linuxtest-%d", (int)getpid()));
    struct epoll_event e = { .events = EPOLLIN, .data.u32 = 5 };
    ok = error_of(connect(c, (void *)&un, len)) == ECONNREFUSED && !bind(l, (void *)&un, len) && !listen(l, 4) && error_of(accept(l, NULL, NULL)) == EAGAIN;
    ok = ok && !epoll_ctl(ep, EPOLL_CTL_ADD, l, &e) && epoll_wait(ep, &e, 1, 0) == 0 && !connect(c, (void *)&un, len) && epoll_wait(ep, &e, 1, 1000) == 1 && e.data.u32 == 5;
    socklen_t wl = sizeof(who);
    int s = ok ? accept4(l, (void *)&who, &wl, SOCK_CLOEXEC) : -1;
    ok = s >= 0 && wl == 2 && write(s, "selam", 5) == 5 && read(c, text, 64) == 5;
    wl = sizeof(who);
    ok = ok && !getpeername(c, (void *)&who, &wl) && wl == len && !memcmp(&who, &un, len);
    check(ok, "soyut adli soket: bind, listen, epoll, accept4, getpeername");
    close(s); close(c); close(l); close(ep);

    if (!access("/tmp", W_OK)) {
        strcpy(un.sun_path, "/tmp/linuxtest.sock");
        unlink(un.sun_path);
        l = socket(AF_UNIX, SOCK_DGRAM, 0); c = socket(AF_UNIX, SOCK_DGRAM, 0);
        ok = !bind(l, (void *)&un, sizeof(un)) && sendto(c, "yol", 3, 0, (void *)&un, sizeof(un)) == 3 && recvfrom(l, text, 64, 0, NULL, NULL) == 3 && !unlink(un.sun_path);
        check(ok && sendto(c, "yol", 3, 0, (void *)&un, sizeof(un)) == -1, "yol adli DGRAM soket, unlink");
        close(l); close(c);
    }
    check(error_of(getsockname(0, (void *)&who, &wl)) == ENOTSOCK && error_of(socket(AF_UNIX, 77, 0)) != 0 && error_of(send(99, "x", 1, 0)) == EBADF, "soket olmayan fd ENOTSOCK");
}

static void *echo_server(void *arg) {
    int l = *(int *)arg, s = accept(l, NULL, NULL), n;
    char buf[3000];
    while (s >= 0 && (n = (int)read(s, buf, sizeof(buf))) > 0) if (write(s, buf, (size_t)n) != n) break;
    close(s);
    return NULL;
}

static void test_inet_sockets(void) {
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }, from;
    socklen_t len = sizeof(a);
    char text[64];
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP), c = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0), n = 0, ok;
    ok = !bind(s, (void *)&a, len) && !getsockname(s, (void *)&a, &len) && a.sin_port && len == sizeof(a);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct iovec v[3] = { { "bir", 3 }, { "-", 1 }, { "iki", 3 } };
    struct mmsghdr mm[2] = { { .msg_hdr = { .msg_iov = v, .msg_iovlen = 3 } }, { .msg_hdr = { .msg_iov = v + 2, .msg_iovlen = 1 } } };
    ok = ok && !connect(c, (void *)&a, sizeof(a)) && sendmmsg(c, mm, 2, 0) == 2 && mm[0].msg_len == 7 && mm[1].msg_len == 3;
    struct pollfd pf = { .fd = s, .events = POLLIN };
    ok = ok && poll(&pf, 1, 2000) == 1 && !ioctl(s, FIONREAD, &n) && n == 7;
    len = sizeof(from);
    ok = ok && recvfrom(s, text, 64, 0, (void *)&from, &len) == 7 && !memcmp(text, "bir-iki", 7) && len == sizeof(from) && from.sin_family == AF_INET;
    ok = ok && recv(s, text, 64, 0) == 3 && sendto(s, "yanit", 5, 0, (void *)&from, len) == 5;
    pf.fd = c;
    ok = ok && poll(&pf, 1, 2000) == 1 && read(c, text, 64) == 5 && error_of(read(c, text, 64)) == EAGAIN;
    check(ok, "UDP: sendmmsg, FIONREAD, recvfrom, yanit");
    close(s); close(c);

    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1, err = -1;
    a.sin_port = htons((uint16_t)(20000 + getpid() % 20000));
    c = socket(AF_INET, SOCK_STREAM, 0);
    check(error_of(connect(c, (void *)&a, sizeof(a))) == ECONNREFUSED, "TCP: dinleyeni olmayan port ECONNREFUSED");
    close(c);
    c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    pthread_t t;
    ok = !setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) && !bind(l, (void *)&a, sizeof(a)) && !listen(l, 4) && !pthread_create(&t, NULL, echo_server, &l);
    if (!ok) { check(0, "TCP: dinleme"); close(l); close(c); return; }
    err = connect(c, (void *)&a, sizeof(a)) ? errno : 0;
    pf = (struct pollfd){ .fd = c, .events = POLLOUT };
    ok = (err == 0 || err == EINPROGRESS) && poll(&pf, 1, 3000) == 1 && (pf.revents & POLLOUT);
    len = sizeof(err);
    ok = ok && !getsockopt(c, SOL_SOCKET, SO_ERROR, &err, &len) && !err && !setsockopt(c, IPPROTO_TCP, 1, &one, sizeof(one));
    fcntl(c, F_SETFL, 0);
    static char big[40000], back[40000];
    for (size_t i = 0; i < sizeof(big); i++) big[i] = (char)(i * 13);
    size_t out = 0, in = 0;
    while (ok && in < sizeof(big)) {
        if (out < sizeof(big)) { ssize_t w = send(c, big + out, sizeof(big) - out < 2000 ? sizeof(big) - out : 2000, MSG_NOSIGNAL); if (w <= 0) ok = 0; else out += (size_t)w; }
        if (in == 0) ok = ok && recv(c, back, 1, MSG_PEEK) == 1 && back[0] == big[0];
        ssize_t r = recv(c, back + in, out - in, 0);
        if (r <= 0) ok = 0; else in += (size_t)r;
    }
    check(ok && !memcmp(big, back, sizeof(big)), "TCP: beklemesiz baglanma, 40 KB gidis donus, MSG_PEEK");
    close(c);
    pthread_join(t, NULL);
    close(l);
    if (g_zerux) check(error_of(socket(AF_INET6, SOCK_STREAM, 0)) == EAFNOSUPPORT && error_of(socket(AF_NETLINK, SOCK_RAW, 0)) == EAFNOSUPPORT, "olmayan aile EAFNOSUPPORT");
}

/* ── /proc ve /dev ──────────────────────────────────────────────────────── */

static void test_proc(void) {
    char line[512], path[64], text[256];
    FILE *f = fopen("/proc/self/maps", "r");
    int stack = 0, exec = 0, lines = 0;
    while (f && fgets(line, sizeof(line), f)) {
        unsigned long lo, hi;
        char perm[5] = "";
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, perm) != 3) continue;
        lines++;
        if (strstr(line, "[stack]") && (uintptr_t)line >= lo && (uintptr_t)line < hi) stack = 1;
        if (perm[2] == 'x' && (uintptr_t)test_proc >= lo && (uintptr_t)test_proc < hi) exec = 1;
    }
    if (f) fclose(f);
    check(stack && exec && lines > 3, "/proc/self/maps: yigin ve kod");

    pthread_attr_t at;
    void *base = NULL;
    size_t size = 0;
    int ok = !pthread_getattr_np(pthread_self(), &at) && !pthread_attr_getstack(&at, &base, &size);
    check(ok && (char *)line >= (char *)base && (char *)line < (char *)base + size, "pthread_getattr_np: ana thread'in yigini");

    struct stat st;
    int fd = open("/dev/null", O_RDWR), z = open("/dev/zero", O_RDONLY), u = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    text[0] = 'x';
    ok = fd >= 0 && write(fd, "abc", 3) == 3 && read(fd, text, 5) == 0 && read(z, text, 5) == 5 && !text[0] && !text[4] && read(u, text, 16) == 16;
    check(ok && !fstat(fd, &st) && S_ISCHR(st.st_mode) && st.st_rdev == makedev(1, 3) && !stat("/dev/zero", &st) && st.st_rdev == makedev(1, 5), "/dev/null, zero, urandom");
    close(z); close(u);

    sprintf(path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, text, sizeof(text));
    ok = n == 9 && !memcmp(text, "/dev/null", 9) && !lstat("/proc/self/exe", &st) && S_ISLNK(st.st_mode);
    int copy = open(path, O_RDWR), seen = 0;
    DIR *d = opendir("/proc/self/fd");
    for (struct dirent *e; d && (e = readdir(d)); ) seen |= atoi(e->d_name) == fd;
    if (d) closedir(d);
    check(ok && copy >= 0 && write(copy, "x", 1) == 1 && seen, "/proc/self/fd: baglari ve listesi");
    close(copy); close(fd);

    f = fopen("/proc/self/status", "r");
    int pid = 0;
    while (f && fgets(line, sizeof(line), f)) sscanf(line, "Pid: %d", &pid);
    if (f) fclose(f);
    long kb = 0;
    f = fopen("/proc/meminfo", "r");
    ok = f && fgets(line, sizeof(line), f) && sscanf(line, "MemTotal: %ld kB", &kb) == 1;
    if (f) fclose(f);
    check(ok && pid == getpid() && kb > 10000 && sysconf(_SC_NPROCESSORS_ONLN) >= 1, "/proc/self/status ve meminfo");

    sprintf(path, "/linuxtest-%d", (int)getpid());
    int s = shm_open(path, O_CREAT | O_EXCL | O_RDWR, 0600), s2 = shm_open(path, O_RDWR, 0);
    char *a = s < 0 || ftruncate(s, 8192) ? MAP_FAILED : mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, s, 0);
    char *b = s2 < 0 || a == MAP_FAILED ? MAP_FAILED : mmap(NULL, 8192, PROT_READ, MAP_SHARED, s2, 0);
    if (b != MAP_FAILED) strcpy(a + 5000, "ortak");
    check(b != MAP_FAILED && !strcmp(b + 5000, "ortak") && !shm_unlink(path) && error_of(shm_open(path, O_RDWR, 0)) == ENOENT, "shm_open: adla ortak bellek");
    close(s); close(s2);
    check(error_of(open("/proc/yok", O_RDONLY)) == ENOENT && error_of(open("/dev/yok", O_RDONLY)) == ENOENT && error_of(mkdir("/proc/x", 0755)) != 0, "/proc ve /dev'de olmayan ad");
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static int g_count, g_turn;

static void *adder(void *arg) {
    double sum = 0;
    g_tls = (int)(intptr_t)arg;
    for (int i = 0; i < 20000; i++) { pthread_mutex_lock(&g_lock); g_count++; pthread_mutex_unlock(&g_lock); sum += 0.5; }
    return (void *)(intptr_t)(g_tls == (int)(intptr_t)arg && sum == 10000 ? g_tls * 2 : -1);
}

static void *ponger(void *arg) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 200; i++) { while (g_turn != 1) pthread_cond_wait(&g_cond, &g_lock); g_turn = 0; pthread_cond_signal(&g_cond); }
    pthread_mutex_unlock(&g_lock);
    return arg;
}

static void test_threads(void) {
    pthread_t t[8];
    void *r;
    int ok = 1;
    for (intptr_t i = 0; i < 8; i++) ok &= !pthread_create(&t[i], NULL, adder, (void *)(i + 100));
    for (intptr_t i = 0; ok && i < 8; i++) ok &= !pthread_join(t[i], &r) && (intptr_t)r == (i + 100) * 2;
    check(ok && g_count == 160000 && g_tls == 42, "8 thread, kilit, TLS ve donus degeri");
    ok = !pthread_create(&t[0], NULL, ponger, NULL);
    pthread_mutex_lock(&g_lock);
    for (int i = 0; ok && i < 200; i++) { g_turn = 1; pthread_cond_signal(&g_cond); while (g_turn) pthread_cond_wait(&g_cond, &g_lock); }
    pthread_mutex_unlock(&g_lock);
    check(ok && !pthread_join(t[0], NULL), "kosul degiskeniyle 200 gidis-donus");
    ok = 1;
    for (int i = 0; i < 100; i++) ok &= !pthread_create(&t[0], NULL, adder, (void *)1) && !pthread_join(t[0], NULL);
    check(ok, "100 kez thread ac-kapat");
    fflush(stdout);
    ok = !pthread_create(&t[0], NULL, adder, (void *)5);
    pid_t pid = fork();                                   /* başka thread çalışırken: çocukta yalnızca çağıran var */
    if (pid == 0) { g_page[0][1] = 9; _exit(getpid() == gettid() ? 12 : 1); }
    check(ok && exited(status_of(pid), 12) && !pthread_join(t[0], NULL), "thread'li programda fork");
}

/* Kernel'i kandırmayı deneyen adresler. Yalnızca ZeruX'ta: sayılar onun bellek düzenindendir */
/* /dev/dsp: ALSA'nın "oss" eklentisinin kullandığı çağrılar */
static void test_sound(void) {
    int fd = open("/dev/dsp", O_WRONLY | O_NONBLOCK), v, rate = 44100, channels = 2, format = AFMT_S16_LE;
    if (fd < 0 && errno == ENOENT) { printf("ses: aygit yok, atlandi\n"); return; }
    struct audio_buf_info room;
    struct count_info at;
    struct pollfd p = { .fd = fd, .events = POLLOUT };
    v = 4 << 16 | 12;                                    /* 4 parça, 4096 bayt: 85 ms */
    int ok = fd >= 0 && !ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &v) && !ioctl(fd, SNDCTL_DSP_SETFMT, &format) && !ioctl(fd, SNDCTL_DSP_CHANNELS, &channels) &&
             !ioctl(fd, SNDCTL_DSP_SPEED, &rate) && !ioctl(fd, SNDCTL_DSP_GETOSPACE, &room);
    check(ok && rate == 44100 && channels == 2 && format == AFMT_S16_LE && room.bytes == 16384 && room.fragsize == 4096 && room.fragments == 4, "/dev/dsp: 44,1 kHz, 16 bit, stereo, istenen tampon");
    static char quiet[32768];
    ssize_t n = write(fd, quiet, sizeof(quiet));
    check(n == 16384 && write(fd, quiet, 4096) < 0 && errno == EAGAIN && !poll(&p, 1, 0), "/dev/dsp: dolu tampon beklemeden reddeder");
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int total = (int)n, bad = 0, last = 0;
    while (total < 176400 && poll(&p, 1, 1000) == 1) {
        if ((n = write(fd, quiet, 4096)) != 4096) break;
        total += (int)n;
        if (ioctl(fd, SNDCTL_DSP_GETOPTR, &at) || at.bytes < last || at.bytes > total || at.ptr != at.bytes % 16384) bad++;
        last = at.bytes;
    }
    ok = total >= 176400 && !ioctl(fd, SNDCTL_DSP_SYNC) && !ioctl(fd, SNDCTL_DSP_GETODELAY, &v) && !v;
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    printf("ses: %d bayt %ld ms, konum hatasi %d\n", total, ms, bad);
    check(ok && !bad && ms > 800 && ms < 3000, "/dev/dsp: 1 saniyelik ses 1 saniyede caliyor, konum ilerliyor");
    check(ioctl(fd, TCGETS, quiet) < 0 && errno == ENOTTY && !ioctl(fd, SNDCTL_DSP_RESET) && !close(fd), "/dev/dsp: ucbirim degil, sifirlanip kapaniyor");
}

static void test_attack(void) {
    static const uintptr_t BAD[] = { 0, 0x100000, 0x8000000000 - 1, 0x7FFFFFFFF000, 0x800000000000, 0xFFFF800000000000, 0xFFFF810000000000, ~0ull - 3 };
    int ok = 1;
    for (size_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) {
        struct iovec v = { (void *)BAD[i], 16 };
        ok &= error_of(syscall(SYS_write, 1, BAD[i], 16)) == EFAULT;
        ok &= error_of(syscall(SYS_getrandom, BAD[i], 16, 0)) == EFAULT;
        ok &= error_of(syscall(SYS_uname, BAD[i])) == EFAULT;
        ok &= error_of(syscall(SYS_clock_gettime, 0, BAD[i])) == EFAULT;
        ok &= error_of(syscall(SYS_open, BAD[i], 0)) == EFAULT;
        ok &= error_of(syscall(SYS_writev, 1, BAD[i], 1)) == EFAULT && error_of(writev(1, &v, 1)) == EFAULT;
        if (BAD[i]) ok &= error_of(syscall(SYS_arch_prctl, 0x1002, BAD[i])) == EFAULT;
    }
    check(ok && g_tls == 42, "gecersiz adres -> EFAULT, TLS yerinde");
    check(error_of(syscall(SYS_mprotect, 0x8000000000 - 4096, 8192, PROT_READ)) == ENOMEM && error_of(syscall(SYS_mprotect, 0xFFFF800000000000, 4096, 7)), "kernel sayfasinin izni degismez");
    check(error_of(syscall(SYS_munmap, 0x100000, 4096)) == EINVAL && error_of(syscall(SYS_mmap, 0x100000, 4096, 3, 0x32, -1, 0)) == EINVAL, "kernel adresine esleme yapilamaz");
    void *brk0 = sbrk(0);
    check(syscall(SYS_brk, 0xFFFF800000000000) == (long)brk0 && syscall(SYS_brk, 0x1000) == (long)brk0, "brk sinir disina cikmaz");

    static const char *const ZX[] = { "/disk/fat0/welcome.txt", "/../disk/fat0/welcome.txt", "../../../../disk/fat0/welcome.txt", "/live/version", "/wire/null" };
    ok = 1;
    for (size_t i = 0; i < sizeof(ZX) / sizeof(ZX[0]); i++) ok &= error_of(open(ZX[i], O_RDONLY)) == ENOENT;
    check(ok && error_of(open("/yeni.txt", O_CREAT | O_WRONLY, 0644)) != 0, "ZeruX dosyalari gorunmez");

    /* int 0x80: ZeruX'un kapısı. 2 numara orada getpid */
    long r = 2;                       /* getpid */
    __asm__ volatile ("int $0x80" : "+a"(r) : : "memory");
    check(r == -ENOSYS, "int 0x80 kapali");
}

static __attribute__((noinline)) void raise_fault(void) { __asm__ volatile ("movl $1, 16"); }

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "exit")) exit(300 + 7);                 /* 8 bite iner: 51 */
    if (argc == 4 && !strcmp(argv[1], "betik arg") && strstr(argv[2], "/betik") && !strcmp(argv[3], "son") && !access(argv[2], F_OK)) return 52;
    if (argc == 2 && !strcmp(argv[1], "abort")) raise_fault();
    struct utsname u;
    g_zerux = !uname(&u) && !strcmp(u.nodename, "zerux");
    test_start(argc, argv);
    test_memory();
    test_mremap();
    test_shifting_map();
    test_gs();
    check(getpriority(PRIO_PROCESS, 0) == 0 && !setpriority(PRIO_PROCESS, 0, 0) && error_of(getpriority(9, 0)) == EINVAL, "getpriority/setpriority");
    struct sched_param sp = { 5 };
    check(!sched_getparam(0, &sp) && sp.sched_priority == 0 && sched_getscheduler(0) == SCHED_OTHER, "sched_getparam");
    test_cpu();
    test_time();
    test_files();
    test_system();
    test_fork();
    test_exec();
    test_signals();
    test_alarm();
    test_groups();
    test_waiting();
    test_folders();
    test_many_files();
    test_links();
    test_locks();
    test_local_sockets();
    test_inet_sockets();
    test_proc();
    test_sound();
    test_threads();
    test_thread_signals();
    if (g_zerux) test_attack();
    printf("linuxtest: %d hata\n", g_fail);
    return g_fail > 100 ? 100 : g_fail;
}
