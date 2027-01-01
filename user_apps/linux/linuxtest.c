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
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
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
static int status_of(pid_t pid) { int st = -1; return pid > 0 && waitpid(pid, &st, 0) == pid ? st : -1; }
static int exited(int st, int code) { return WIFEXITED(st) && WEXITSTATUS(st) == code; }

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
    test_cpu();
    test_time();
    test_files();
    test_system();
    test_fork();
    test_exec();
    test_signals();
    test_waiting();
    test_folders();
    test_threads();
    test_thread_signals();
    if (g_zerux) test_attack();
    printf("linuxtest: %d hata\n", g_fail);
    return g_fail > 100 ? 100 : g_fail;
}
