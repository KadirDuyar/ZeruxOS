/* =============================================================================
 * systest — kullanıcı alanı sistem testi ("organlar çalışıyor mu?")
 * =============================================================================
 * Kullanım:  systest        (test modunda kernel kendiliğinden çalıştırır)
 * Çıkış kodu = başarısız test sayısı.
 *
 * Temel ABI (open/stat/pipe/exec/ortam...) abitest'te sınanır; burada onların
 * üstündeki katmanlar denenir: bellek ayırıcı, çok sayıda işlem, hatalı
 * işaretçiler, soketler, UDP, DNS, HTTP istemcisi (wget), httpd, ftpd + ftp istemcisi, telnetd ve bellek sızıntısı.
 * Kendini alt işlem olarak da çalıştırır (child-* kipleri).
 * =============================================================================
 */
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"
#include "ftp_common.h"
#include "hesap.h"
#include "sysinfo.h"
#include "net.h"
#include "zwin.h"
#include "http.h"
#include <poll.h>
#include <sys/stat.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <fcntl.h>

static int g_pass = 0, g_fail = 0;

static int check(int ok, const char *what) {
    if (ok) { g_pass++; printf("[PASS] %s\n", what); }
    else    { g_fail++; printf("[FAIL] %s (errno=%d: %s)\n", what, errno, strerror(errno)); }
    errno = 0;
    return ok;
}

static unsigned char pattern(int i) { return (unsigned char)(i * 31 + (i >> 8) * 7 + 5); }

/* ── Yardımcılar ────────────────────────────────────────────────────────── */

static int read_all(int fd, char *buf, int cap) {
    int n = 0, r;
    while (n < cap - 1 && (r = read(fd, buf + n, cap - 1 - n)) > 0) n += r;
    buf[n] = '\0';
    return n;
}

static int write_all(int fd, const void *buf, int len) {
    int n = 0, w;
    while (n < len && (w = write(fd, (const char *)buf + n, len - n)) > 0) n += w;
    return n;
}

/* 127.0.0.1:port'a bağlan. fd | -1 */
#define LOOPBACK htonl(0x7F000001u)
static int dial(int port) { return net_dial(LOOPBACK, port); }

/* Servis yeni başlatılmış olabilir: birkaç saniye dene */
static int dial_wait(int port) {
    for (int i = 0; i < 30; i++) {
        int s = dial(port);
        if (s >= 0) return s;
        sleep(200);
    }
    return -1;
}

/* /live/meminfo içinde 'key' satırındaki ilk sayı */
static int meminfo(const char *key) {
    static char buf[1024];
    int fd = open("/live/meminfo", O_RDONLY);
    if (fd < 0) return -1;
    read_all(fd, buf, sizeof(buf));
    close(fd);
    char *p = strstr(buf, key);
    if (!p) return -1;
    while (*p && (*p < '0' || *p > '9')) p++;
    return atoi(p);
}

/* Çökertilen programın bildirim sesi (play.elf) ölçüm sürerken bellek sözü alıp verebilir: bitmesi beklenir */
static int owed_back(int owed) {
    for (int i = 0; i < 50 && meminfo("Reserved Pages") != owed; i++) sleep(100);
    return meminfo("Reserved Pages") == owed;
}

/* Bir saniye boyunca değişmeyen söz: başka programın geçici sözü başlangıç değeri sayılmasın */
static int owed_quiet(void) {
    int owed = meminfo("Reserved Pages");
    for (int same = 0, i = 0; same < 10 && i < 100; i++) {
        sleep(100);
        int now = meminfo("Reserved Pages");
        same = now == owed ? same + 1 : 0;
        owed = now;
    }
    return owed;
}

/* ── Alt işlem kipleri ──────────────────────────────────────────────────── */

/* Her katı 16 KB. 8 MB'lık yığının 6 MB'ı kullanılabilmeli, sınırsız özyineleme ise bitirilmeli */
static __attribute__((noinline)) int use_stack(int depth) {
    volatile char part[16 * 1024];
    for (int i = 0; i < (int)sizeof(part); i += 1024) part[i] = (char)(depth + i / 1024);
    int bad = depth ? use_stack(depth - 1) : 0;
    for (int i = 0; i < (int)sizeof(part); i += 1024) if (part[i] != (char)(depth + i / 1024)) bad++;
    return bad;
}

/* Kernel'in ilk dokunduğu yığın: tampon, programın hiç yazmadığı sayfalarda */
static __attribute__((noinline)) int read_to_stack(void) {
    char far[300 * 1024];
    int fd = open("/live/version", O_RDONLY), n = fd < 0 ? -1 : read(fd, far, 64);
    return n > 0 && far[0] != 0;
}

/* Sahte DNS sunucusu (5354): sorulan ada göre doğru, hatalı veya sahte yanıt verir.
 * 15 sn boş kalırsa çıkar; böylece ana test yarıda kalsa da geride süreç kalmaz. */
#define FAKE_DNS_PORT 5354
static int fake_dns(void) {
    struct sockaddr_in a, from;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    net_addr(&a, 0, FAKE_DNS_PORT);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) return 1;
    for (;;) {
        unsigned char m[512];
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 15000) <= 0) return 2;
        int n = recvfrom(s, m, 256, 0, &from, 0);
        if (n < 17) continue;
        const char *name = (const char *)m + 13;           /* ilk etiketin metni */
        m[2] = 0x81; m[3] = 0x80;
        m[7] = 1;                                          /* bir yanıt */
        /* c0 0c: sorudaki ada işaretçi; A, IN, TTL 60, 4 bayt, 1.2.3.4 */
        static const unsigned char rr[16] = { 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 1, 2, 3, 4 };
        memcpy(m + n, rr, 16);
        if (!strncmp(name, "sus", 3)) continue;
        if (!strncmp(name, "yok", 3)) { m[3] = 0x83; m[7] = 0; sendto(s, m, n, 0, &from, sizeof(from)); continue; }
        if (!strncmp(name, "kesik", 5)) { sendto(s, m, n + 9, 0, &from, sizeof(from)); continue; }
        if (!strncmp(name, "sahte", 5)) {                  /* yanlış işlem numarası ve 6.6.6.6 */
            unsigned char bad[512];
            memcpy(bad, m, n + 16);
            bad[0] ^= 0xFF;
            memset(bad + n + 12, 6, 4);
            sendto(s, bad, n + 16, 0, &from, sizeof(from));
        }
        sendto(s, m, n + 16, 0, &from, sizeof(from));
        if (!strncmp(name, "son", 3)) return 0;
    }
}

/* Sahte HTTP sunucusu (8098). /son isteğinde çıkar. */
#define FAKE_HTTP_PORT 8098
static int fake_http(void) {
    static http_reader_t rd;
    struct sockaddr_in a;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    net_addr(&a, 0, FAKE_HTTP_PORT);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 4) < 0) return 1;
    for (;;) {
        char method[8], path[64], h[160];
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, 15000) <= 0) return 2;
        int c = accept(s, 0, 0);
        if (c < 0) continue;
        http_reader_init(&rd, c, 3000);
        if (http_read_request(&rd, method, sizeof(method), path, sizeof(path)) < 0) { close(c); continue; }
        const char *reply = "HTTP/1.1 404 Not Found\r\nContent-Length: 3\r\n\r\nyok";
        if (!strcmp(path, "/parca")) {                     /* 3000 bayt desen, değişen boyda parçalar */
            unsigned char b[700];
            reply = 0;
            const char *hd = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\ntransfer-encoding: chunked\r\n\r\n";
            net_write_all(c, hd, strlen(hd));
            for (int pos = 0, k = 1; pos < 3000; k = k * 3 % 699 + 1) {
                int len = k < 3000 - pos ? k : 3000 - pos;
                for (int i = 0; i < len; i++) b[i] = pattern(pos + i);
                snprintf(h, sizeof(h), "%x\r\n", len);
                net_write_all(c, h, strlen(h));
                net_write_all(c, b, len);
                net_write_all(c, "\r\n", 2);
                pos += len;
            }
            net_write_all(c, "0\r\n\r\n", 5);
        }
        else if (!strcmp(path, "/yon"))   reply = "HTTP/1.1 302 Found\r\nLocation: /parca\r\nContent-Length: 0\r\n\r\n";
        else if (!strcmp(path, "/dongu")) reply = "HTTP/1.1 301 Moved\r\nLocation: /dongu\r\nContent-Length: 0\r\n\r\n";
        else if (!strcmp(path, "/https")) reply = "HTTP/1.1 301 Moved\r\nLocation: https://zerux.test/\r\n\r\n";
        else if (!strcmp(path, "/kesik")) reply = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n0123456789";
        else if (!strcmp(path, "/kotu"))  reply = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nabc";
        else if (!strcmp(path, "/sacma")) reply = "bu bir http yaniti degil\r\n\r\n";
        else if (!strcmp(path, "/uzunsuz")) reply = "HTTP/1.0 200 OK\r\n\r\nkapaninca biter";
        else if (!strcmp(path, "/son"))   reply = "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nson";
        if (reply) net_write_all(c, reply, strlen(reply));
        close(c);
        if (!strcmp(path, "/son")) { close(s); return 0; }
    }
}

static int run_self(const char *mode);
/* Kernel'in adresleri, programa ayrılan alanın sonu ve boyu (kernel/arch/<mimari>/include/arch.h) */
#define KERNEL_ADDR 0x00101000
#if __SIZEOF_POINTER__ == 8
#define KERNEL_HEAP 0xFFFF800000000000ull
#define USER_END    0x80C0000000ll
#define USER_SPAN   0xC0000000ll
#else
#define KERNEL_HEAP 0x40000000
#define USER_END    0x80000000u
#define USER_SPAN   0x30000000
#endif

/* Ondalıklı hesap: aynı girdi, araya başka programlar girse de aynı sonucu vermeli */
static __attribute__((noinline)) double chaos(double x) {
    for (int i = 0; i < 2000000; i++) x = 3.9 * x * (1.0 - x);
    return x;
}

static int child_float(void) {
    int pid = getpid();
#if __SIZEOF_POINTER__ == 8
    char slot[16] __attribute__((aligned(16)));
    unsigned csr, back = 0, high = 0;
    unsigned long long first[2] __attribute__((aligned(16)));
    __asm__ volatile ("movaps %%xmm15, %0; stmxcsr %1" : "=m"(first), "=m"(csr));
    if (first[0] || first[1] || csr != 0x1F80) return 2;                       /* önceki programdan iz kaldı */
    __asm__ volatile ("movaps %%xmm0, %0" : "=m"(slot));                       /* yığın 16 bayt hizalı değilse program ölür */
    for (int i = 0; i < 20; i++) {
        int num = SYS_SLEEP;
        __asm__ volatile ("movd %3, %%xmm15; pshufd $0, %%xmm15, %%xmm15; int $0x80; movd %%xmm15, %1; psrldq $12, %%xmm15; movd %%xmm15, %2"
                          : "+a"(num), "=r"(back), "=r"(high) : "r"(pid + i), "b"((intptr_t)5) : "memory", "cc", "xmm15");
        if ((int)back != pid + i || (int)high != pid + i) return 3;
    }
#endif
    double seed = 1.0 / (pid + 2), a = chaos(seed), b = chaos(seed);
    return a == b && a > 0.0 && a < 1.0 && (int)(seed * (pid + 2) * 1000.0 + 0.5) == 1000 ? 7 : 4;
}

#define ANON (MAP_PRIVATE | MAP_ANONYMOUS)
static char *map_new(size_t len, int prot) {
    char *p = mmap(0, len, prot, ANON, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}

static const unsigned char RETURN_42[] = { 0xB8, 42, 0, 0, 0, 0xC3 };      /* mov eax, 42; ret: iki mimaride aynı */

/* Yasak erişimler: her biri yalnızca bu alt işlemi bitirmeli. 0 döner: hata yakalanmadı */
static int child_map(char what) {
    volatile char *p = map_new(3 * 4096, PROT_READ | PROT_WRITE);
    if (!p) return 1;
    p[4096] = 5;
    switch (what) {
        case 'n': return mprotect((char *)p + 4096, 4096, PROT_NONE) ? 2 : p[4096] * 0;       /* kapatılan dolu sayfa */
        case 'e': p = map_new(4096, PROT_NONE); return p ? p[0] * 0 : 3;                       /* hiç açılmamış sayfa */
        case 'r': if (mprotect((char *)p, 3 * 4096, PROT_READ)) return 4; p[4096] = 6; return 0;
        case 'l': if (mprotect((char *)p, 3 * 4096, PROT_READ)) return 4; if (p[0]) return 5; p[0] = 6; return 0;   /* dokunulmamış */
        case 'u': if (munmap((char *)p + 4096, 4096) || (p[0] = p[8192] = 1) != 1) return 6; return p[4096] * 0;
        case 'x': memcpy((char *)p, RETURN_42, sizeof(RETURN_42)); ((int (*)(void))(uintptr_t)p)(); return 0;      /* veri çalışmaz (NX) */
        case 'k': return 7;                                                                    /* bölgesini bırakmadan biter */
    }
    return 8;
}

/* Paylaşılan bellekte sırayla sayar: çift sayıda ana program, tek sayıda çocuk artırır */
enum { SHM_TURNS = 400 };
/* Çok açık dosya: tablo büyür, sınırda durur, çocuğa geçer, kapanınca boşalır */
static void test_many_fds(void) {
    int fd = open("/wire/null", O_WRONLY), pfd[2], st = -1, d, top = fd, opened = 0;
    int ok = fd >= 0 && fd < 16 && pipe(pfd) == 0 && dup2(pfd[1], 1000) == 1000 && dup2(fd, 1024) < 0 && errno == EBADF;
    const char *av[] = { "systest", "child-fds", 0 };
    char got[4] = "";
    int pid = spawnvp("systest", av);
    check(ok && pid > 0 && wait_pid(pid, &st) == pid && st == 0 && read(pfd[0], got, 2) == 2 && !memcmp(got, "ok", 2), "fd: 1000 numarali fd cocuga gecer");
    struct pollfd pf[40];
    for (int i = 0; i < 40; i++) pf[i] = (struct pollfd){ i < 39 ? 900 + i : 1000, POLLOUT, 0 };
    ok = poll(pf, 40, 0) == 40 && pf[0].revents == POLLNVAL && pf[39].revents == POLLOUT;
    check(ok && close(1000) == 0 && write(1000, "x", 1) < 0 && errno == EBADF, "fd: poll 16'dan cok fd bekler, kapanan fd gecersizdir");
    for (int i = 0; i < 600; i++) {                        /* her biri ayrı açık dosya */
        if ((d = open("/wire/zero", O_RDONLY)) < 0) break;
        top = d;
        opened++;
    }
    while ((d = dup(fd)) >= 0) top = d;
    ok = opened == 600 && errno == EMFILE && top == 1023 && read(500, got, 1) == 1 && got[0] == 0 && write(1023, "x", 1) == 1;
    if (!check(ok, "fd: 1024 dosya acilir, fazlasi EMFILE")) printf("       acilan %d, son %d, errno %d\n", opened, top, errno);
    for (int i = 3; i < 1024; i++) if (i != fd && i != pfd[0] && i != pfd[1] && i > pfd[1]) close(i);
    d = dup(fd);
    check(d >= 0 && d < 16 && close(d) == 0, "fd: kapananlar yeniden kullanilir");
    close(pfd[0]); close(pfd[1]); close(fd);
}

/* pread, pwrite ve ftruncate: dosyanın bellekteki kopyasıyla karşılaştırılır */
static int file_model(int fd, int max, int rounds) {
    static unsigned char want[40000], got[40000], buf[5000];
    unsigned s = 7;
    int size = 0, bad = 0;
    memset(want, 0, sizeof(want));
    lseek(fd, 3, SEEK_SET);
    for (int i = 0; i < rounds && !bad; i++) {
        s = s * 1103515245u + 12345u;
        int at = (int)((s >> 8) % (unsigned)max), n = (int)((s >> 4) % sizeof(buf)) + 1;
        if (n > max - at) n = max - at;
        if (s >> 30 == 0) {
            if (ftruncate(fd, at) != 0) bad = 1;
            if (at < size) memset(want + at, 0, (size_t)(size - at));
            size = at;
        } else {
            memset(buf, i + 1, (size_t)n);
            if (pwrite(fd, buf, n, at) != n) bad = 2;
            memcpy(want + at, buf, (size_t)n);
            if (at + n > size) size = at + n;
        }
        if (!bad && (pread(fd, got, max, 0) != size || memcmp(got, want, (size_t)size))) bad = 3;
        if (!bad && at < size && (pread(fd, got, 100, at) != (size - at < 100 ? size - at : 100) || got[0] != want[at])) bad = 4;
        if (bad) printf("       adim %d: hata %d (yer %d, boy %d, errno %d)\n", i, bad, at, size, errno);
    }
    return !bad && lseek(fd, 0, SEEK_CUR) == 3 && lseek(fd, 0, SEEK_END) == size;
}

static void test_pio(void) {
    static const char NAME[] = "/disk/fat0/pio.tmp";
    int fd = open(NAME, O_RDWR | O_CREAT | O_TRUNC), mem = memfd_create("pio", 0), pfd[2];
    char b[8];
    check(fd >= 0 && file_model(fd, 40000, 150), "pread/pwrite/ftruncate: diskte 150 rastgele islem");
    check(mem >= 0 && file_model(mem, 40000, 400), "pread/pwrite/ftruncate: memfd'de 400 rastgele islem");
    int ok = ftruncate(fd, 12345) == 0 && close(fd) == 0 && (fd = open(NAME, O_RDONLY)) >= 0 && lseek(fd, 0, SEEK_END) == 12345;
    check(ok && ftruncate(fd, 0) < 0 && errno == EINVAL && pwrite(fd, "x", 1, 0) < 0 && errno == EBADF, "ftruncate: boy diskte kalir, salt okunur dosya degismez");
    close(fd);
    fd = open(NAME, O_RDWR);
    ok = ftruncate(fd, 0x7FFFFFFF) < 0 && errno == ENOSPC && lseek(fd, 0, SEEK_END) == 12345 && ftruncate(fd, -1) < 0 && errno == EINVAL;
    check(ok && pread(fd, b, 1, -1) < 0 && errno == EINVAL && pread(fd, b, 8, 12345) == 0 && pread(fd, (void *)(uintptr_t)KERNEL_ADDR, 8, 0) < 0 && errno == EFAULT,
          "ftruncate/pread: sigmayan boy ve bozuk istek reddedilir");
    ok = pipe(pfd) == 0 && pread(pfd[0], b, 1, 0) < 0 && errno == ESPIPE && pwrite(pfd[1], b, 1, 0) < 0 && errno == ESPIPE && pread(1000, b, 1, 0) < 0 && errno == EBADF;
    check(ok && ftruncate(pfd[1], 0) < 0 && errno == EINVAL, "pread/pwrite: boruda yer olmaz");
    close(pfd[0]); close(pfd[1]); close(fd); close(mem);
    check(unlink(NAME) == 0, "pread/pwrite: deneme dosyasi silindi");
}

static void test_random(void) {
    static unsigned char a[1000], b[1000];
    int same = 0, fd = open("/wire/random", O_RDONLY);
    int ok = getrandom_all(a, sizeof(a)) == 0 && read(fd, b, sizeof(b)) == (int)sizeof(b);
    for (int i = 0; i < 1000; i++) same += a[i] == b[i];
    check(ok && same < 40, "rastgele: cagri ve /wire/random farkli bayt verir");      /* beklenen 4 */
    close(fd);
    check(syscall3(ZX_SYS_RANDOM, KERNEL_ADDR, 16, 0) == -EFAULT && syscall3(ZX_SYS_RANDOM, (intptr_t)a, 257, 0) == -EINVAL &&
          syscall3(ZX_SYS_RANDOM, (intptr_t)a, 16, 2) == -EINVAL && syscall3(ZX_SYS_RANDOM, 0, 0, 0) == 0 && syscall3(ZX_SYS_RANDOM, (intptr_t)a, 256, 1) == 256,
          "rastgele: gecersiz adres, boy ve bayrak reddedilir");
}

static void test_clock(void) {
    enum { N = 5000 };
    uint64_t last = uptime_ns(), first;
    int back = 0, steps = 0, off = 0;
    for (int i = 0; i < N; i++) {
        int before = uptime_ms();
        uint64_t now = uptime_ns();
        int after = uptime_ms();
        if (now < last) back++;
        if (now != last) steps++;
        if (now < before * 1000000ull || now >= (after + 10) * 1000000ull) off++;
        last = now;
    }
    if (!check(!back && !off && steps > N / 2, "saat: ns geri gitmez, ms ile uyumlu, 10 ms'den ince")) printf("       geri %d, uyumsuz %d, adim %d/%d\n", back, off, steps, N);
    first = uptime_ns();
    sleep(200);
    uint32_t d = (uint32_t)(uptime_ns() - first) / 1000u;
    if (!check(d >= 190000u && d < 1000000u, "saat: 200 ms uyku ns ile de 200 ms")) printf("       %u us\n", d);
    check(syscall2(ZX_SYS_TIME, ZX_TIME_NS, 8) == -EFAULT, "saat: gecersiz adres EFAULT");
}

static int shm_count(volatile int *turn, int odd) {
    for (int now; (now = *turn) < SHM_TURNS; ) {
        if ((now & 1) != odd) { if (futex_wait(turn, now, 5000) == -ETIMEDOUT) return 0; continue; }
        *turn = now + 1;
        futex_wake(turn, 1);
    }
    return 1;
}

static int child_shm(int fd) {
    char *p = mmap(0, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED || strcmp(p + 4096, "ana") || close(fd)) return 1;
    strcpy(p + 8192, "cocuk");
    return shm_count((volatile int *)(uintptr_t)p, 1) ? 7 : 2;
}

static int child_main(const char *mode) {
    if (!strcmp(mode, "child-float")) return child_float();
    if (!strcmp(mode, "child-fds")) return write(1000, "ok", 2) != 2 || write(1001, "x", 1) >= 0;
    if (!strcmp(mode, "child-ce")) return write(1000, "x", 1) >= 0 || errno != EBADF || write(1001, "x", 1) != 1;
    if (!strcmp(mode, "child-ceexec")) {                   /* 1000 execve'de kapanmalı, 1001 kalmalı */
        const char *av[] = { "systest", "child-ce", 0 };
        if (fcntl(1001, F_DUPFD_CLOEXEC, 1000) != 1000 || write(1000, "x", 1) != 1) return 2;
        execvp("systest", av);
        return 3;
    }
#if __SIZEOF_POINTER__ == 8
    if (!strcmp(mode, "child-exec")) {                     /* yazmacı doldurup yerini başka programa bırakır */
        const char *av[] = { "systest", "child-float", 0 };
        __asm__ volatile ("pcmpeqd %%xmm15, %%xmm15" : : : "xmm15");
        execvp("systest", av);
        return 1;
    }
    if (!strcmp(mode, "child-fpe")) {                      /* sıfıra bölme hatasını açar ve böler */
        unsigned csr = 0x1D80;
        double one = 1.0, zero = 0.0;
        __asm__ volatile ("ldmxcsr %1; divsd %2, %0" : "+x"(one) : "m"(csr), "x"(zero));
        return one > 0.0;
    }
#endif
    if (!strcmp(mode, "child-dns")) return fake_dns();
    if (!strcmp(mode, "child-http")) return fake_http();
    if (!strcmp(mode, "child-exit")) return malloc(16) ? 7 : 8;   /* heap ilk andan itibaren hazır olmalı */
    if (!strcmp(mode, "child-crash")) {
        volatile int *p = (volatile int *)KERNEL_HEAP;
        return *p;
    }
    if (!strcmp(mode, "child-code"))  { *(volatile char *)(uintptr_t)child_main = 0; return 0; }     /* kendi koduna yazar */
    if (!strcmp(mode, "child-const")) { *(volatile char *)(uintptr_t)"sabit" = 'x'; return 0; }
    if (!strcmp(mode, "child-stack")) return use_stack(1 << 30);
    if (!strcmp(mode, "child-deep"))  return read_to_stack() && use_stack(384) == 0 ? 7 : 1;
    if (!strcmp(mode, "child-lazy") || !strcmp(mode, "child-freed")) {      /* 21, 22: VirtualAlloc, VirtualFree */
        intptr_t a = syscall3(21, 0, 1024 * 4096, 0);
        if (a <= 0) return 1;
        if (mode[6] == 'f' && syscall3(22, a, 1024 * 4096, 0) == 0) *(volatile char *)a = 1;
        return 7;
    }
    if (!strncmp(mode, "child-map", 9)) return child_map(mode[9]);
    if (!strncmp(mode, "child-shm", 9)) return child_shm(atoi(mode + 9));
    if (!strcmp(mode, "child-dial")) {                     /* 8099'a bağlanıp kapatır */
        int s = dial(8099);
        if (s < 0) return 1;
        close(s);
        return 0;
    }
    if (!strcmp(mode, "child-write")) {                    /* 12000 bayt desen yazar */
        unsigned char b[500];
        for (int pos = 0; pos < 12000; pos += (int)sizeof(b)) {
            for (int i = 0; i < (int)sizeof(b); i++) b[i] = pattern(pos + i);
            if (write_all(STDOUT, b, sizeof(b)) != (int)sizeof(b)) return 1;
        }
        return 0;
    }
    if (!strcmp(mode, "child-loop")) {                     /* Ctrl+C sınaması: kendiliğinden bitmez */
        printf("dongu-basladi\n");
        for (;;) sleep(100);
    }
    if (!strcmp(mode, "child-stdin")) {                    /* girdiyi büyük harfle geri basar */
        char b[64];
        int n = read(STDIN, b, sizeof(b) - 1);
        for (int i = 0; i < n; i++) b[i] = (char)toupper(b[i]);
        b[n > 0 ? n : 0] = '\0';
        printf("<%s>\n", b);
        return n > 0 ? 0 : 1;
    }
    if (!strcmp(mode, "child-caps")) return sec_caps();     /* sectest de kullanır */
    if (!strcmp(mode, "child-data")) {                      /* veri klasörü olmayan program: 0 */
        char dir[64];
        return syscall3(ZX_SYS_SEC, ZX_SEC_DATA_DIR, (intptr_t)dir, sizeof(dir)) != -EPERM;
    }
    if (!strcmp(mode, "child-drop")) {
        if (sec_drop(ZX_CAP_CONTROL | ZX_CAP_NETWORK) != (ZX_CAP_ALL & ~(ZX_CAP_CONTROL | ZX_CAP_NETWORK))) return 1;
        int fd = open("/live/ctl", O_RDWR);                 /* açılır: zararsız komutlar kalan yetkilerle çalışır */
        if (fd < 0 || write(fd, "klog", 4) >= 0 || errno != EACCES || write(fd, "firewall list", 13) >= 0 || errno != EACCES || write(fd, "date", 4) != 4) return 2;
        close(fd);
        return run_self("child-caps") == sec_caps() ? 0 : 3;   /* bırakılan yetki çocukta da yok */
    }
    return 98;
}

static int run_self(const char *mode) {
    const char *av[] = { "systest", mode, 0 };
    int st = 0, pid = spawnvp("systest", av);
    if (pid < 0 || wait_pid(pid, &st) != pid) return -1000;
    return st;
}

/* ── Testler ────────────────────────────────────────────────────────────── */

/* Her boy ve hizada: komşu baytlar değişmez, örtüşen taşıma iki yönde de doğrudur */
static void test_copy(void) {
    static unsigned char a[96], b[96];
    int copy = 1, move = 1, fill = 1;
    for (int n = 0; n <= 40; n++)
        for (int from = 0; from < 5; from++)
            for (int to = 0; to < 5; to++) {
                for (int i = 0; i < 96; i++) { a[i] = (unsigned char)(i * 7 + 1); b[i] = 0xEE; }
                copy &= memcpy(b + to, a + from, n) == b + to;
                for (int i = 0; i < 96; i++) copy &= b[i] == (i >= to && i < to + n ? a[i - to + from] : 0xEE);
                memmove(a + 20 + to, a + 20 + from, n);
                for (int i = 0; i < 96; i++) move &= a[i] == (unsigned char)((i >= 20 + to && i < 20 + to + n ? i - to + from : i) * 7 + 1);
                fill &= memset(b + to, -3, n) == b + to;
                for (int i = 0; i < 96; i++) fill &= b[i] == (i >= to && i < to + n ? 0xFD : 0xEE);
            }
    check(copy && move && fill, "bellek: memcpy, memmove, memset her boy ve hizada dogru");
}

static void test_malloc(void) {
    static unsigned char *p[64];
    static int len[64];
    unsigned int seed = 12345;
    int ok = 1;
    for (int round = 0; round < 2000; round++) {
        seed = seed * 1103515245u + 12345u;
        int k = (int)((seed >> 16) % 64);
        if (p[k]) {
            for (int i = 0; i < len[k]; i++) if (p[k][i] != (unsigned char)k) ok = 0;
            free(p[k]);
            p[k] = 0;
        } else {
            len[k] = (int)((seed >> 8) % 3000) + 1;
            p[k] = malloc(len[k]);
            if (p[k]) memset(p[k], k, len[k]); else ok = 0;
        }
    }
    for (int k = 0; k < 64; k++) { free(p[k]); p[k] = 0; }
    check(ok, "malloc: 2000 rastgele ayir/birak, veri bozulmuyor");

    char *a = malloc(10);
    if (a) strcpy(a, "zerux");
    a = realloc(a, 5000);
    check(a && !strcmp(a, "zerux"), "malloc: realloc icerigi korur");
    free(a);
    char *z = calloc(100, 7);
    ok = (z != 0);
    for (int i = 0; z && i < 700; i++) if (z[i]) ok = 0;
    check(ok, "malloc: calloc sifirlar");

    /* Üst üste üç büyük blok: hangi sırayla bırakılırsa bırakılsın bellek sisteme döner */
    char *keep = malloc(100);
    int free0 = meminfo("Free Pages");
    char *b1 = malloc(1 << 20), *b2 = malloc(1 << 20), *b3 = malloc(1 << 20);
    if (b1 && b2 && b3) { memset(b1, 1, 1 << 20); memset(b2, 2, 1 << 20); memset(b3, 3, 1 << 20); }
    int used = free0 - meminfo("Free Pages");
    if (keep) strcpy(keep, "kalan");
    free(b1); free(b2); free(b3);
    int lost = free0 - meminfo("Free Pages");
    char *again = malloc(1 << 20);
    if (again) memset(again, 5, 1 << 20);
    check(keep && b1 && b2 && b3 && used >= 3 * 256 && lost <= 32 && again && !strcmp(keep, "kalan"),
          "malloc: birakilan buyuk alan sisteme geri veriliyor");
    free(again);
    free(keep);
    free(z);
}

static void test_bad_pointers(void) {
    char *heap = (char *)KERNEL_HEAP, *low = (char *)0x00100000;
    check(write(STDOUT, heap, 16) < 0 && errno == EFAULT, "syscall: kernel heap adresi -> EFAULT");
    check(write(STDOUT, low, 16) < 0 && errno == EFAULT, "syscall: kernel kodu adresi -> EFAULT");
    check(open((const char *)0xFFFFFFF0u, O_RDONLY) < 0, "syscall: gecersiz yol isaretcisi");
    int fd = open("/wire/zero", O_RDONLY);
    check(fd >= 0 && read(fd, heap, 64) < 0, "syscall: read() kernel heap'ine yazamaz");
    if (fd >= 0) close(fd);
    check(syscall0(ZX_SYS_MAX - 1) < 0 && syscall0(ZX_SYS_MAX) < 0 && syscall0(9999) < 0 && syscall0(-1) < 0, "syscall: tanimsiz numaralar reddedilir");
}

/* Syscall sınırları: her satır, kernel'in kendi belleğine yazdırılabildiği ya da
 * başarı uydurduğu gerçek bir hatanın regresyon testidir. */
enum { X_VALLOC = 21, X_VFREE, X_VPROTECT, X_THREAD = 25, X_SYNC, X_IPC, X_DEVICE, X_GUI, X_TIME, X_INFO };

/* Boş RAM'in çoğunu tek programda kullanır. Her sayfaya kendi numarası yazılır:
 * iki sanal sayfa aynı çerçeveye bağlansaydı numaralar birbirini ezerdi. */
static void test_big_memory(void) {
    int before = meminfo("Free Pages");
    int n = before / 4 * 3;
    if (n > 300 * 256) n = 300 * 256;                       /* en fazla 300 MB */
    intptr_t a = syscall3(X_VALLOC, 0, n * 4096, 0);
    printf("  buyuk bellek: %d MB bos, %d MB isteniyor\n", before / 256, n / 256);
    if (!check(n > 0 && a > 0, "bellek: bos RAM'in dortte ucu tek programa verildi")) return;

    int ok = 1;
    for (int i = 0; i < n; i++) *(volatile int *)(a + (intptr_t)i * 4096) = i + 1;
    for (int i = 0; i < n; i++) if (*(volatile int *)(a + (intptr_t)i * 4096) != i + 1) ok = 0;
    check(ok, "bellek: butun sayfalar ayri ve yazilabilir");

    ok = syscall3(X_VFREE, a, n * 4096, 0) == 0;
    int lost = before - meminfo("Free Pages");              /* sayfa tabloları program bitince döner */
    if (!check(ok && lost <= n / 512 + 8, "bellek: tamami geri verildi")) printf("       %d sayfa eksik\n", lost);
}

/* Ayrılan bellek ilk dokunuşta gelir; kernel de dokunabilir. Sözlerin toplamı boş RAM'i aşamaz */
static void test_lazy_memory(void) {
    enum { MB4 = 1024 };                                     /* sayfa */
    int before = meminfo("Free Pages"), owed = meminfo("Reserved Pages");
    char *a = (char *)syscall3(X_VALLOC, 0, MB4 * 4096, 0);
    int used = before - meminfo("Free Pages");
    if (!check((intptr_t)a > 0 && used <= 16 && meminfo("Reserved Pages") - owed == MB4,
               "bellek: ayirmak RAM harcamaz, dokununca gelir")) printf("       %d sayfa gitti\n", used);
    if ((intptr_t)a <= 0) return;

    int fd = open("/live/version", O_RDONLY), n = fd < 0 ? -1 : read(fd, a + 4096 - 3, 32);   /* iki sayfaya birden */
    check(n > 3 && a[4096 - 3] && a[4096] && !a[0], "bellek: kernel dokunulmamis sayfaya okuyabilir");
    if (fd >= 0) close(fd);
    int p[2], zero = 1;
    char out[64];
    memset(out, 1, sizeof(out));
    check(pipe(p) == 0 && write(p[1], a + 10 * 4096 - 32, 64) == 64 && read(p[0], out, 64) == 64, "bellek: kernel dokunulmamis sayfadan yazabilir");
    for (int i = 0; i < 64; i++) if (out[i]) zero = 0;
    check(zero && open(a + 20 * 4096, O_RDONLY) < 0, "bellek: dokunulmamis sayfa sifir okunur, yol olarak da verilebilir");
    close(p[0]);
    close(p[1]);

    used = before - meminfo("Free Pages");
    check(used <= 5 + 16 && syscall3(X_VFREE, (intptr_t)a, MB4 * 4096, 0) == 0 && meminfo("Reserved Pages") == owed &&
          syscall3(X_VFREE, (intptr_t)a, 4096, 0) < 0, "bellek: yalniz dokunulan sayfalar geldi, birakinca soz de bitti");
    check(run_self("child-lazy") == 7 && owed_back(owed), "bellek: dokunmadan biten program sozunu geri verdi");
    check(run_self("child-freed") == -1, "bellek: birakilan sayfaya dokunan program biter");

    /* Daha çok boş yer varsa iki istek (32 bitte) program alanına sığmaz, sınanan RAM olmazdı.
     * Heap bırakılınca kısalmaz: sonraki 300 MB'lık mmap'e de yer kalmalı */
    int big = before / 4 * 3;
    if (before > 380 * 256) return;
    a = (char *)syscall3(X_VALLOC, 0, big * 4096, 0);
    char *b = (char *)syscall3(X_VALLOC, 0, big * 4096, 0);
    check((intptr_t)a > 0 && (intptr_t)b < 0, "bellek: dokunulmasa da RAM'den cogu soz verilmez");
    if ((intptr_t)a > 0) syscall3(X_VFREE, (intptr_t)a, big * 4096, 0);
}

/* ── mmap / munmap / mprotect ── */

static int page_readable(int null, const char *p) { return write(null, p, 1) == 1; }        /* kernel'in gözünden: programı bitirmeden */

static void test_mmap(void) {
    enum { P = 4096 };
    int before = meminfo("Free Pages"), owed = meminfo("Reserved Pages"), ok;
    int null = open("/wire/null", O_WRONLY), zero = open("/wire/zero", O_RDONLY);
#if __SIZEOF_POINTER__ == 8
    size_t huge = (size_t)19 << 30;                          /* Firefox'un ilk anda ayırdığı kadar */
#else
    size_t huge = (size_t)300 << 20;
#endif
    char *big = map_new(huge, PROT_NONE), *mid = big + (huge / 2 & ~(size_t)4095);
    int used = before - meminfo("Free Pages");
    if (!check(big && used < 256 && meminfo("Reserved Pages") == owed, "mmap: dev bos alan (PROT_NONE) RAM harcamaz")) {
        printf("       %d sayfa gitti\n", used);
        if (!big) return;
    }
    check(!page_readable(null, mid) && read(zero, mid, 1) < 0, "mmap: PROT_NONE alana kernel de yazmaz");
    ok = mprotect(mid, 256 * P, PROT_READ | PROT_WRITE) == 0;
    for (int i = 0; ok && i < 256; i++) { ok = mid[i * P] == 0; mid[i * P] = (char)i; }
    check(ok && !page_readable(null, mid - 1) && !page_readable(null, mid + 256 * P), "mmap: dev alanin ortasindan 1 MB acildi");
    ok = mprotect(mid, 256 * P, PROT_NONE) == 0 && !page_readable(null, mid + P) && mprotect(mid, 256 * P, PROT_READ) == 0;
    for (int i = 0; ok && i < 256; i++) ok = mid[i * P] == (char)i;
    check(ok && read(zero, mid, 1) < 0 && errno == EFAULT, "mprotect: kapatip acinca icerik duruyor, salt okunura kernel yazmaz");
    check(munmap(big, huge) == 0 && !page_readable(null, mid) && mprotect(mid, P, PROT_READ) < 0 && errno == ENOMEM, "munmap: dev alan bir kerede birakildi");
#if __SIZEOF_POINTER__ == 8
    check(!map_new((size_t)1 << 44, PROT_READ | PROT_WRITE) && errno == ENOMEM && (big = map_new((size_t)1 << 44, PROT_NONE)) &&
          munmap(big, (size_t)1 << 44) == 0, "mmap: 16 TB yazilabilir istenemez, bos ayrilir ve hemen birakilir");
#endif

    /* Yerleşim ve hatalar */
    char *a = map_new(8 * P, PROT_READ | PROT_WRITE);
    if (!check(a != 0, "mmap: 8 sayfa")) return;
    memset(a, 'a', 8 * P);
    char *f = mmap(a + 2 * P, 2 * P, PROT_READ | PROT_WRITE, ANON | MAP_FIXED, -1, 0);
    check(f == a + 2 * P && f[0] == 0 && f[2 * P - 1] == 0 && a[2 * P - 1] == 'a' && a[4 * P] == 'a', "mmap: MAP_FIXED yalnizca kendi yerini sifirlar");
    check(mmap(a + P, P, PROT_READ, ANON | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED && errno == EEXIST && a[P] == 'a', "mmap: MAP_FIXED_NOREPLACE dolu yere yazmaz");
    ok = munmap(a + 5 * P, P - 7) == 0 && munmap(a + 5 * P, P) == 0;                           /* uzunluk yuvarlanır, boş yer yine 0 */
    check(ok && a[5 * P - 1] == 'a' && a[6 * P] == 'a' && !page_readable(null, a + 5 * P), "munmap: ortadan bir sayfa");
    check(mprotect(a, 8 * P, PROT_READ) < 0 && errno == ENOMEM && (a[0] = 'b') == 'b', "mprotect: arasi bos araligi reddeder, bir sey degismez");
    check(mmap(a + 5 * P, P, PROT_READ | PROT_WRITE, ANON, -1, 0) == a + 5 * P && !a[5 * P] && mprotect(a, 8 * P, PROT_READ | PROT_WRITE) == 0,
          "mmap: onerilen bos adres kullanilir, bosluk kapaninca bolge birlesir");
    char *c = mmap(a, P, PROT_READ, ANON, -1, 0);
    check(c != MAP_FAILED && c != a && a[0] == 'b' && munmap(c, P) == 0, "mmap: dolu yer onerilirse baska yer verilir");
    ok = mmap(0, 0, PROT_READ, ANON, -1, 0) == MAP_FAILED && mmap(a + 1, P, PROT_READ, ANON | MAP_FIXED, -1, 0) == MAP_FAILED &&
         mmap(0, P, 8, ANON, -1, 0) == MAP_FAILED && mmap(0, (size_t)-1, PROT_NONE, ANON, -1, 0) == MAP_FAILED &&
         mmap((void *)KERNEL_ADDR, P, PROT_READ, ANON | MAP_FIXED, -1, 0) == MAP_FAILED && mmap((void *)KERNEL_HEAP, P, PROT_READ, ANON | MAP_FIXED, -1, 0) == MAP_FAILED &&
         mmap(0, P, PROT_READ, MAP_PRIVATE, null, 0) == MAP_FAILED && errno == ENODEV && mmap(0, P, PROT_READ, MAP_PRIVATE, 15, 0) == MAP_FAILED && errno == EBADF &&
         mmap(0, P, PROT_READ, MAP_SHARED | MAP_ANONYMOUS | MAP_PRIVATE, -1, 0) == MAP_FAILED && errno == EINVAL && syscall1(ZX_SYS_MMAP, KERNEL_ADDR) == -EFAULT;
    check(ok, "mmap: gecersiz istekler reddedilir");
    char *code = (char *)((uintptr_t)&test_mmap & ~(uintptr_t)4095);
    int here = 0;
    check(munmap(code, P) < 0 && munmap((char *)((uintptr_t)&here & ~(uintptr_t)4095), P) < 0 && mprotect(code, P, PROT_READ | PROT_WRITE) < 0 &&
          munmap((void *)KERNEL_HEAP, P) < 0 && munmap(a, (size_t)-1) < 0 && munmap(a + 1, P) < 0 && mprotect(a, (size_t)-4096, PROT_READ) < 0,
          "munmap, mprotect: program kodu, yigin ve kernel disarida");
    check(munmap(a, 8 * P) == 0, "munmap: parcali bolge tek seferde");

    /* JavaScript derleyicisinin yaptığı: yaz, çalıştırılabilir yap, çalıştır */
    ok = (a = map_new(P, PROT_READ | PROT_WRITE)) != 0;
    for (int i = 1; ok && i <= 200; i++) {
        memcpy(a, RETURN_42, sizeof(RETURN_42));
        a[1] = (char)(i % 100);
        ok = mprotect(a, P, PROT_READ | PROT_EXEC) == 0 && ((int (*)(void))(uintptr_t)a)() == i % 100 && mprotect(a, P, PROT_READ | PROT_WRITE) == 0;
    }
    check(ok && munmap(a, P) == 0, "mprotect: 200 kez yaz, calistirilabilir yap, calistir");

    /* Heap ile bölgeler birbirine giremez */
    ok = (a = map_new(4 * P, PROT_READ | PROT_WRITE)) != 0;
    char *top = sbrk(0);
    if (ok && a > top && (uintptr_t)(a - top) < 0x7FFFFFFFu) {
        memset(a, 'k', 4 * P);
        ok = sbrk((int)(a - top) + 1) == (void *)-1 && syscall3(X_VALLOC, (intptr_t)a + 4 * P, P, 0) < 0 && syscall3(X_VALLOC, (intptr_t)a, P, 0) < 0;
    }
    check(ok && sbrk(0) == top && munmap(a, 4 * P) == 0, "mmap: heap buyurken bolgeye girmez");

    static const struct { const char *mode, *what; } BAD[] = {
        { "child-mapn", "mprotect: kapatilan sayfaya dokunan program biter" }, { "child-mape", "mmap: PROT_NONE alana dokunan program biter" },
        { "child-mapr", "mprotect: salt okunur sayfaya yazan program biter" }, { "child-mapl", "mprotect: dokunulmamis salt okunur sayfa okunur, yazan biter" },
        { "child-mapu", "munmap: birakilan sayfaya dokunan program biter" },
#if __SIZEOF_POINTER__ == 8
        { "child-mapx", "mmap: veri sayfasindan kod calismaz" },
#endif
    };
    for (unsigned i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) check(run_self(BAD[i].mode) == -1, BAD[i].what);
    owed = owed_quiet();
    check(run_self("child-mapk") == 7 && owed_back(owed), "mmap: bolgesini birakmadan biten program sozunu geri verdi");
    close(null);
    close(zero);
}

/* Dosyadan özel eşleme */
static void test_mmap_file(void) {
    enum { P = 4096, SIZE = 5 * P + 777 };
    static const char PATH[] = "/disk/fat0/mmap.tst", BIG[] = "/disk/fat0/bin/systest.elf";
    static char want[SIZE], buf[4096];
    int fd = open(PATH, O_CREAT | O_RDWR | O_TRUNC), ok;
    for (int i = 0; i < SIZE; i++) want[i] = (char)(i * 7 + i / P);
    memcpy(want + 2 * P, RETURN_42, sizeof(RETURN_42));
    if (!check(fd >= 0 && write(fd, want, SIZE) == SIZE && lseek(fd, 100, SEEK_SET) == 100, "mmap dosya: deneme dosyasi")) return;

    char *a = mmap(0, SIZE, PROT_READ, MAP_PRIVATE, fd, 0), *b = mmap(0, 100 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 3 * P);
    ok = a != MAP_FAILED && b != MAP_FAILED && !memcmp(a, want, SIZE);
    for (int i = SIZE; ok && i < 6 * P; i++) ok = a[i] == 0;
    check(ok && lseek(fd, 0, SEEK_CUR) == 100, "mmap dosya: icerik ayni, sonrasi sifir, dosyanin yeri degismedi");
    ok = b != MAP_FAILED && !memcmp(b, want + 3 * P, SIZE - 3 * P) && b[3 * P] == 0 && b[100 * P - 1] == 0;
    if (ok) memset(b, 'x', 4 * P);
    check(ok && a[3 * P] == want[3 * P] && lseek(fd, 3 * P, SEEK_SET) == 3 * P && read(fd, buf, P) == P && !memcmp(buf, want + 3 * P, P),
          "mmap dosya: ortasindan esleme; yazilan dosyaya ve oteki eslemeye gecmez");

    char *f = mmap(0, 6 * P, PROT_READ | PROT_WRITE, ANON, -1, 0);
    ok = f != MAP_FAILED && mmap(f + P, P, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, fd, 2 * P) == f + P;
    check(ok && ((int (*)(void))(uintptr_t)(f + P))() == 42 && f[0] == 0 && f[2 * P] == 0 && munmap(f, 6 * P) == 0, "mmap dosya: MAP_FIXED ile kod esleyip calistirma");

    int wr = open(PATH, O_WRONLY), dir = open("/disk/fat0", O_RDONLY);
    ok = mmap(0, P, PROT_READ, MAP_PRIVATE, wr, 0) == MAP_FAILED && errno == EACCES && mmap(0, P, PROT_READ, MAP_PRIVATE, dir, 0) == MAP_FAILED && errno == ENODEV &&
         mmap(0, P, PROT_READ, MAP_PRIVATE, fd, 5) == MAP_FAILED && errno == EINVAL && mmap(0, P, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EOPNOTSUPP;
    close(wr);
    close(dir);
    check(ok, "mmap dosya: salt yazilir, dizin, egri yer ve MAP_SHARED reddedilir");
    close(fd);
    unlink(PATH);
    check(a != MAP_FAILED && !memcmp(a, want, SIZE) && munmap(a, SIZE) == 0 && munmap(b, 100 * P) == 0, "mmap dosya: dosya kapanip silinse de esleme durur");

    /* Büyük dosya: 64 KB'lık parçaların birleştiği yerler */
    fd = open(BIG, O_RDONLY);
    int size = lseek(fd, 0, SEEK_END), n = 0, r;
    a = mmap(0, (size_t)size, PROT_READ, MAP_PRIVATE, fd, 0);
    lseek(fd, 0, SEEK_SET);
    while (a != MAP_FAILED && (r = read(fd, buf, sizeof(buf))) > 0 && !memcmp(a + n, buf, (size_t)r)) n += r;
    check(size > 100000 && n == size && munmap(a, (size_t)size) == 0, "mmap dosya: programin kendi dosyasi, bayt bayt ayni");
    int before = meminfo("Free Pages"), owed = meminfo("Reserved Pages");
    for (n = 0; n < 50 && (a = mmap(0, 40 * P, PROT_READ, MAP_PRIVATE, fd, 0)) != MAP_FAILED && !munmap(a, 40 * P); n++) { }
    close(fd);
    int lost = before - meminfo("Free Pages");
    if (!check(n == 50 && meminfo("Reserved Pages") == owed && lost <= 2, "mmap dosya: 50 kez esle ve birak, sizinti yok")) printf("       %d sayfa eksik\n", lost);
}

/* 100.000 rastgele işlem. Her sayfanın durumu ve içeriği ayrıca tutulur, kernel'in gözünden denenir */
/* Paylaşılan bellek: memfd_create + MAP_SHARED */
static void test_shm(void) {
    enum { P = 4096 };
    static char buf[P];
    int before = meminfo("Free Pages"), owed = meminfo("Reserved Pages"), st = 0, ok;
    int fd = memfd_create("deneme", 0);
    if (!check(fd >= 0 && ftruncate(fd, 2 * P + 100) == 0 && lseek(fd, 0, SEEK_END) == 2 * P + 100, "ortak bellek: dosya")) return;
    char *a = mmap(0, 3 * P, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *b = mmap(0, P, PROT_READ, MAP_SHARED, fd, P);
    if (!check(a != MAP_FAILED && b != MAP_FAILED && !a[0] && !a[3 * P - 1], "ortak bellek: iki esleme, sifirli")) return;
    strcpy(a + P, "ana");
    ok = !strcmp(b, "ana") && lseek(fd, P, SEEK_SET) == P && read(fd, buf, 4) == 4 && !strcmp(buf, "ana") && write(fd, "yaz", 3) == 3 && !memcmp(a + P + 4, "yaz", 3);
    check(ok, "ortak bellek: eslemeler, read ve write ayni sayfayi gorur");
    char *own = mmap(0, 2 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    ok = own != MAP_FAILED && !strcmp(own + P, "ana");
    if (ok) own[P] = 'x';
    check(ok && a[P] == 'a' && munmap(own, 2 * P) == 0, "ortak bellek: MAP_PRIVATE kopyadir");

    char mode[24];
    snprintf(mode, sizeof(mode), "child-shm%d", fd);
    const char *av[] = { "systest", mode, 0 };
    int pid = spawnvp("systest", av);
    ok = pid > 0 && shm_count((volatile int *)(uintptr_t)a, 0);
    ok = pid > 0 && wait_pid(pid, &st) == pid && st == 7 && ok;
    check(ok && !strcmp(a + 2 * P, "cocuk"), "ortak bellek: iki program ayni sayfada, futex ile 400 kez sirayla");

    ok = mprotect(a, P, PROT_READ) == 0 && read(fd, a, 1) == -1 && mprotect(a, P, PROT_NONE) == 0 && mprotect(a, P, PROT_READ | PROT_WRITE) == 0 && *(int *)(uintptr_t)a == SHM_TURNS;
    check(ok, "ortak bellek: mprotect icerigi korur, salt okunura kernel de yazmaz");
    ok = ftruncate(fd, 10) == 0 && !strcmp(a + P, "ana") && ftruncate(fd, 3 * P) == 0 && lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, P) == P && buf[0] == (char)SHM_TURNS;
    for (int i = 10; ok && i < P; i++) ok = buf[i] == 0;
    ok = ok && read(fd, buf, P) == P && buf[0] == 0 && !strcmp(b, "ana");
    check(ok, "ortak bellek: kuculunce eslenmis sayfa yasar, yeniden buyuyen yer sifir");

    int file = open("/disk/fat0/bin/systest.elf", O_RDONLY);
#define FAILS(call, e) ((call) == MAP_FAILED && errno == (e))
    ok = FAILS(mmap(0, 4 * P, PROT_READ, MAP_SHARED, fd, 0), EINVAL) && FAILS(mmap(0, P, PROT_READ, MAP_SHARED, fd, 3 * P), EINVAL) && FAILS(mmap(0, P, PROT_READ, MAP_SHARED, fd, 1), EINVAL) &&
         FAILS(mmap(0, P, 8, MAP_SHARED, fd, 0), EINVAL) && FAILS(mmap(0, 0, PROT_READ, MAP_SHARED, fd, 0), EINVAL) && FAILS(mmap(0, P, PROT_READ, MAP_SHARED, file, 0), EOPNOTSUPP) &&
         FAILS(mmap(0, P, PROT_READ, MAP_SHARED, 1, 0), EOPNOTSUPP) && FAILS(mmap(0, P, PROT_READ, MAP_SHARED, 15, 0), EBADF) &&
         ftruncate(fd, -1) < 0 && ftruncate(fd, 0x40000001) < 0 && ftruncate(file, 0) < 0 && errno == EINVAL && ftruncate(15, 0) < 0 && errno == EBADF && syscall1(ZX_SYS_SHM, 9) == -EINVAL;
#undef FAILS
    close(file);
    check(ok, "ortak bellek: dosya disi, egri ve gecersiz istekler reddedilir");
    ok = close(fd) == 0 && !strcmp(a + P, "ana") && munmap(a, 3 * P) == 0 && !strcmp(b, "ana") && munmap(b, P) == 0;
    check(ok, "ortak bellek: dosya kapansa da son eslemeye dek yasar");

    /* Bütün RAM'i isteyen: ya hepsi ya hiçbiri, sonra hepsi geri */
    fd = memfd_create("dev", 0);
    ok = fd >= 0 && ftruncate(fd, 0x40000000) == 0 && lseek(fd, 0x3FFFFFFE, SEEK_SET) > 0 && write(fd, "son", 3) < 0 && write(fd, "so", 2) == 2 && lseek(fd, 0x20000000, SEEK_SET) > 0 && read(fd, buf, P) == P && !buf[0];
    int used = before - meminfo("Free Pages");
    check(ok && used < 16, "ortak bellek: 1 GB'lik bos dosya RAM harcamaz");
    a = mmap(0, 0x20000000, PROT_READ, MAP_SHARED, fd, 0x20000000);
    int tables = a == MAP_FAILED ? 0 : 0x20000000 / 0x200000 + 1;       /* sayfa tabloları program bitince döner */
    ok = a == MAP_FAILED ? errno == ENOMEM : a[0x1FFFFFFE] == 's' && munmap(a, 0x20000000) == 0;
    check(ok && close(fd) == 0, "ortak bellek: RAM'e sigmayan esleme reddedilir");
    for (int i = 0; i < 50; i++) {
        fd = memfd_create("", 0);
        ftruncate(fd, 20 * P);
        a = mmap(0, 20 * P, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (i & 1) close(fd);
        if (a == MAP_FAILED || munmap(a, 20 * P)) ok = 0;
        if (!(i & 1)) close(fd);
    }
    /* Söz verilmiş sayfaya ilk dokunuş ikisini birlikte azaltır: sızıntı aradaki farktır */
    int now = meminfo("Free Pages"), owes = meminfo("Reserved Pages"), lost = (before - owed) - (now - owes);
    if (!check(ok && lost >= -8 && lost <= 8 + tables, "ortak bellek: sizinti yok")) printf("       ok=%d, bos %d -> %d, soz %d -> %d\n", ok, before, now, owed, owes);
}

static void test_madvise(void) {
    enum { P = 4096, N = 200 };
    int fd = memfd_create("oneri", 0), ok, free0, owed0;
    char *a = map_new(N * P, PROT_READ | PROT_WRITE);
    char *m = ftruncate(fd, 2 * P) ? MAP_FAILED : mmap(0, 2 * P, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (!check(a && m != MAP_FAILED, "madvise: deneme alani")) return;
    close(fd);
    memset(a, 'x', N * P);
    strcpy(m + P, "kalir");
    mprotect(a + 10 * P, P, PROT_READ);
    mprotect(a + 11 * P, P, PROT_NONE);
    free0 = meminfo("Free Pages");
    owed0 = meminfo("Reserved Pages");
    ok = madvise(a, 100 * P, MADV_DONTNEED) == 0;
    int got = meminfo("Free Pages") - free0, owe = meminfo("Reserved Pages") - owed0;      /* erişimi kapalı sayfa söz de istemez: 99 */
    if (!check(ok && got >= 97 && got <= 103 && owe >= 96 && owe <= 102, "madvise: DONTNEED RAM'i hemen geri verir")) printf("       bos +%d, soz +%d\n", got, owe);
    ok = mprotect(a + 11 * P, P, PROT_READ | PROT_WRITE) == 0;
    for (int i = 0; ok && i < 100 * P; i += 512) ok = a[i] == 0;
    check(ok && a[100 * P] == 'x', "madvise: atilan yer sifir okunur, komsusu durur");
    int z = open("/wire/zero", O_RDONLY);
    check(read(z, a + 9 * P, 1) == 1 && read(z, a + 10 * P, 1) < 0, "madvise: izinler korunur");
    close(z);
    ok = madvise(a + 100 * P, 50 * P, MADV_FREE) == 0 && a[149 * P] == 0 && a[150 * P] == 'x' && madvise(a + 150 * P, 50 * P, MADV_WILLNEED) == 0 &&
         madvise(a + 150 * P, P, MADV_NOHUGEPAGE) == 0 && a[150 * P] == 'x';
    check(ok, "madvise: FREE atar, ipuclari dokunmaz");
    check(madvise(m, 2 * P, MADV_DONTNEED) == 0 && !strcmp(m + P, "kalir"), "madvise: paylasilan bellegin icerigi kalir");
    ok = madvise(a + 1, P, MADV_DONTNEED) < 0 && errno == EINVAL && madvise(a, P, 102) < 0 && errno == EINVAL && madvise(a, 0, MADV_DONTNEED) == 0 &&
         munmap(a + 160 * P, P) == 0 && madvise(a + 150 * P, 20 * P, MADV_DONTNEED) < 0 && errno == ENOMEM && a[150 * P] == 'x' &&
         madvise((void *)(uintptr_t)KERNEL_ADDR, P, MADV_DONTNEED) < 0 && errno == ENOMEM && madvise((void *)((uintptr_t)&test_madvise & ~(uintptr_t)(P - 1)), P, MADV_DONTNEED) < 0;
    check(ok && munmap(a, N * P) == 0 && munmap(m, 2 * P) == 0, "madvise: egri, bilinmeyen, delikli, kernel ve program adresi reddedilir");
}

static void test_mmap_random(void) {
    enum { P = 4096, N = 200, OPS = 100000 };
    static unsigned char prot[N], val[N], keep[N];           /* prot 255: boş; keep: MAP_SHARED, madvise atmaz */
    int before, owed = owed_quiet(), bad = 0, t0 = uptime_ms();
    unsigned s = 20261229;
    int null = open("/wire/null", O_WRONLY), zero = open("/wire/zero", O_RDONLY);
    char *w = map_new(N * P, PROT_READ | PROT_WRITE);
    if (!check(w && null >= 0 && zero >= 0, "mmap: rastgele denemenin alani")) return;
    memset(w, 1, N * P);                                     /* sayfa tabloları gelsin, sonra say */
    munmap(w, N * P);
    before = meminfo("Free Pages");
    memset(prot, 255, sizeof(prot));
    for (int op = 0; op < OPS && !bad; op++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        int at = (int)(s % N), n = 1 + (int)(s >> 8) % (N - at < 24 ? N - at : 24), pr = (int)(s >> 16) % 4, full = 1;
        for (int i = at; i < at + n; i++) if (prot[i] == 255) full = 0;
        switch ((s >> 20) % 5) {
            case 0: {
                int shared = (int)(s >> 27) & 1;
                if (mmap(w + at * P, (size_t)n * P, pr, MAP_ANONYMOUS | (shared ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED, -1, 0) != w + at * P) bad = 1;
                memset(keep + at, shared, (size_t)n);
                memset(prot + at, pr, (size_t)n);
                memset(val + at, 0, (size_t)n);
                break;
            }
            case 2:
                if ((madvise(w + at * P, (size_t)n * P, MADV_DONTNEED) == 0) != full) bad = 7;
                for (int i = at; full && i < at + n; i++) if (!keep[i]) val[i] = 0;
                break;
            case 1:
                if (munmap(w + at * P, (size_t)n * P)) bad = 2;
                memset(prot + at, 255, (size_t)n);
                break;
            default:
                if ((mprotect(w + at * P, (size_t)n * P, pr) == 0) != full) bad = 3;
                if (full) memset(prot + at, pr, (size_t)n);
        }
        int k = (int)((s >> 4) % N);
        volatile char *q = w + k * P;
        if (prot[k] != 255 && (prot[k] & PROT_WRITE)) { *q = (char)(val[k] = (unsigned char)(op * 7 + 1)); }
        if (prot[k] != 255 && prot[k] && (unsigned char)*q != val[k]) bad = 4;
        if (op % 8 == 0 && page_readable(null, w + k * P) != (prot[k] != 255 && prot[k])) bad = 5;
        if (op % 8 == 4 && (read(zero, w + k * P + 9, 1) == 1) != (prot[k] != 255 && (prot[k] & PROT_WRITE))) bad = 6;
        if (bad) printf("       islem %d, hata %d (sayfa %d+%d, izin %d)\n", op, bad, at, n, pr);
    }
    printf("  mmap: %d islem, %d ms\n", OPS, uptime_ms() - t0);
    munmap(w, N * P);
    int back = owed_back(owed), lost = before - meminfo("Free Pages");
    check(!bad, "mmap: 100000 rastgele mmap/munmap/mprotect/madvise, izinler ve icerik dogru");
    if (!check(back && lost <= 8, "mmap: rastgele islemlerden sonra sizinti yok")) printf("       %d sayfa eksik\n", lost);

    /* Bölge sınırı: çok parçalanan program hata alır, kernel heap'i dolmaz */
    int n = 0;
    char *row = map_new((size_t)20000 * P, PROT_NONE);
    while (row && n < 10000 && munmap(row + (2 * n + 1) * P, P) == 0) n++;
    int full = row && n > 4000 && n < 10000 && errno == ENOMEM && mmap(row, P, PROT_READ, ANON | MAP_FIXED, -1, 0) == row && munmap(row, P) == 0;
    check(full && munmap(row, (size_t)20000 * P) == 0, "mmap: bolge sayisi sinirli, sonra hepsi birakilir");
    close(null);
    close(zero);
}

static void test_syscall_limits(void) {
    check(syscall3(X_INFO, 0, KERNEL_ADDR, 0) < 0, "sinir: GetSystemInfo kernel adresine yazamaz");
    check(syscall3(X_TIME, 1, KERNEL_ADDR, 0) < 0, "sinir: GetSystemTime kernel adresine yazamaz");
    check(syscall3(X_GUI, 0, KERNEL_ADDR, 0) < 0 && syscall3(X_GUI, 0, KERNEL_HEAP, 0) < 0,
          "sinir: pencere yapisi kernel adresinden okunmaz");
    struct { char ver[32]; unsigned int total, free, up; } info;
    memset(&info, 0, sizeof(info));
    check(syscall3(X_INFO, 0, (intptr_t)&info, 0) == 0 && !strncmp(info.ver, "ZeruX ", 6) &&
          info.total >= info.free && info.free > 0, "bilgi: surum ve bellek gercek degerler");
    unsigned short t[7] = { 0 };
    check(syscall3(X_TIME, 1, (intptr_t)t, 0) == 0 && t[0] >= 2024 && t[1] >= 1 && t[1] <= 12 &&
          t[2] >= 1 && t[2] <= 31 && t[3] < 24 && t[4] < 60, "saat: RTC tarihi");

    /* VirtualAlloc / VirtualFree */
    intptr_t code = (intptr_t)&test_syscall_limits & ~(intptr_t)0xFFF;
    check(syscall3(X_VALLOC, KERNEL_ADDR, 4096, 0) < 0, "bellek: kernel adresinde ayirma reddedilir");
    check(syscall3(X_VALLOC, code, 4096, 0) < 0, "bellek: program kodunun ustune ayirma reddedilir");
    check(syscall3(X_VALLOC, 0, (int)0xFFFFF001u, 0) < 0 && syscall3(X_VALLOC, 0, USER_SPAN, 0) < 0 &&
          syscall3(X_VALLOC, USER_END - 0x211000, 0x7FFFF000, 0) < 0, "bellek: dev boyut reddedilir (tasma yok)");
    check(syscall3(X_VFREE, KERNEL_ADDR, 4096, 0) < 0 && syscall3(X_VFREE, code, 4096, 0) < 0 &&
          syscall3(X_VFREE, USER_END - 0x101000, 4096, 0) < 0, "bellek: kernel/kod/yigin sayfasi birakilamaz");
    int pages = meminfo("Free Pages");
    intptr_t a = syscall3(X_VALLOC, 0, 64 * 4096, 0);
    int ok = a > 0;
    for (int i = 0; ok && i < 64 * 4096; i += 512) {
        if (((char *)(uintptr_t)a)[i]) ok = 0;
        ((char *)(uintptr_t)a)[i] = 1;
    }
    check(ok, "bellek: VirtualAlloc 256 KB, sifirli ve yazilabilir");
    check(a > 0 && syscall3(X_VALLOC, a, 4096, 0) < 0, "bellek: dolu adrese ikinci ayirma reddedilir");
    check(a > 0 && syscall3(X_VFREE, a, 65 * 4096, 0) < 0 && ((char *)(uintptr_t)a)[0] == 1, "bellek: fazla uzun birakma hicbir seye dokunmaz");
    int freed = syscall3(X_VFREE, a, 64 * 4096, 0);
    int back = pages - meminfo("Free Pages");              /* yalnızca sayfa tablosu kalabilir */
    if (!check(freed == 0 && back <= 1, "bellek: VirtualFree sayfalari geri verdi")) printf("       %d sayfa eksik\n", back);
    check(syscall3(X_VFREE, a, 4096, 0) < 0, "bellek: ikinci kez birakma reddedilir");

    /* Eşzamanlama nesneleri */
    enum { MUTEX_NEW, MUTEX_REL, SEM_NEW, SEM_REL, WAIT };
    int h = syscall3(X_SYNC, SEM_NEW, 2, 0), m = syscall3(X_SYNC, MUTEX_NEW, 0, 0);
    int lim = syscall3(X_SYNC, SEM_NEW, 1, 1), e = syscall3(X_IPC, 7, 0, 1);
    check(h > 0 && m > 0 && lim > 0 && e > 0, "sync: semafor, mutex, olay olusturuldu");
    check(syscall3(X_SYNC, WAIT, h, 0) == 0 && syscall3(X_SYNC, WAIT, h, 0) == 0 &&
          syscall3(X_SYNC, WAIT, h, 0) == -1460, "sync: semafor 2 kez alinir, ucuncude zaman asimi");
    check(syscall3(X_SYNC, WAIT, h, 50) == -1460, "sync: 50 ms bekleyip zaman asimi");
    check(syscall3(X_SYNC, SEM_REL, h, 1) == 0 && syscall3(X_SYNC, WAIT, h, 0) == 0, "sync: birakilan semafor alinir");
    check(syscall3(X_SYNC, SEM_REL, lim, 1) == -87 && syscall3(X_SYNC, SEM_REL, h, -5) == -87 &&
          syscall3(X_SYNC, SEM_NEW, -1, 0) == -87, "sync: ust sinir ve negatif adet reddedilir");
    check(syscall3(X_SYNC, SEM_REL, m, 1) == -6 && syscall3(X_SYNC, MUTEX_REL, h, 0) == -6 &&
          syscall3(X_IPC, 8, m, 0) == -6, "sync: baska turden handle reddedilir");
    check(syscall3(X_SYNC, WAIT, m, 0) == 0 && syscall3(X_SYNC, MUTEX_REL, m, 0) == 0 &&
          syscall3(X_SYNC, MUTEX_REL, m, 0) < 0, "sync: mutex al/birak");
    check(syscall3(X_SYNC, WAIT, e, 0) == 0 && syscall3(X_SYNC, WAIT, e, 0) == -1460, "sync: olay tek kez uyandirir");
    int hs[] = { h, m, lim, e };
    for (int i = 0; i < 4; i++) syscall1(20, hs[i]);
    check(syscall3(X_SYNC, WAIT, h, 0) == -6, "sync: kapatilan handle gecersiz");
    check(syscall3(X_THREAD, 0, code, 0) == -50 && syscall3(X_VPROTECT, a, 4096, 1) == -50 &&
          syscall3(X_IPC, 0, 0, 4096) == -50, "sinir: yazilmamis islevler basari uydurmaz");

    /* DF=1 ile girilen syscall: kernel'in dize komutları geriye doğru gitmemeli */
    static char norm[64], df[64];
    int f1 = open("/live/version", O_RDONLY), f2 = open("/live/version", O_RDONLY), n1, n2;
    n1 = read(f1, norm, sizeof(norm));
    __asm__ volatile ("std; int $0x80; cld" : "=a"(n2)
                      : "a"((intptr_t)9), "b"((intptr_t)f2), "c"(df), "d"(sizeof(df)) : "memory", "cc");
    check(n1 > 0 && n1 == n2 && !memcmp(norm, df, sizeof(df)), "sinir: DF biti acikken syscall");
    close(f1);
    close(f2);
}

static int put_file(const char *path, const char *text) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return -1;
    int n = write_all(fd, text, strlen(text));
    close(fd);
    return n == (int)strlen(text) ? 0 : -1;
}

static void test_files(void) {
    char b[64];
    int fd, ok = 1;

    /* RAM dosya sistemi (/user): dosya başına 4096 bayt */
    fd = open("/user/sys.a", O_CREAT | O_RDWR | O_TRUNC);
    check(fd >= 0 && read(fd, b, 4) == 0, "userfs: yeni dosya bos okunur");
    write(fd, "x", 1);
    check(lseek(fd, 8000, SEEK_SET) == 8000 && write(fd, "AAAA", 4) < 0, "userfs: sinir disi ofsete yazma reddedilir");
    check(lseek(fd, 4094, SEEK_SET) == 4094 && write(fd, "AAAA", 4) == 2, "userfs: sinirda yalnizca sigan kisim yazilir");
    close(fd);
    unlink("/user/sys.a");
    for (int i = 0; i < 200 && ok; i++) ok = put_file("/user/sys.n", "veri") == 0;
    check(ok, "userfs: ayni dosyayi 200 kez O_TRUNC ile yaz");
    for (int i = 0; i < 150 && ok; i++) ok = put_file("/user/sys.n", "v") == 0 && unlink("/user/sys.n") == 0;
    check(ok, "userfs: 150 kez olustur/sil (dugumler geri kazanilir)");

    /* Açma kipi */
    put_file("/disk/fat0/sysmode.txt", "0123456789");
    fd = open("/disk/fat0/sysmode.txt", O_RDONLY);
    check(write(fd, "x", 1) < 0 && errno == EBADF, "acma kipi: O_RDONLY dosyaya yazilamaz");
    int wr = open("/disk/fat0/sysmode.txt", O_WRONLY);
    check(read(wr, b, 1) < 0 && errno == EBADF, "acma kipi: O_WRONLY dosya okunamaz");
    close(wr);

    /* O_TRUNC dosyayı yerinde boşaltır: açık duran fd aynı dosyayı görür */
    put_file("/disk/fat0/sysmode.txt", "yeni");
    int n = read(fd, b, sizeof(b));
    check(n == 4 && !memcmp(b, "yeni", 4), "O_TRUNC: acik fd ayni dosyayi gormeye devam eder");
    close(fd);

    /* Silinmiş ama açık dosyaya yazmak, aynı adlı yeni dosyayı bozmamalı */
    fd = open("/disk/fat0/sysmode.txt", O_WRONLY);
    unlink("/disk/fat0/sysmode.txt");
    put_file("/disk/fat0/sysmode.txt", "ikinci");
    write(fd, "BOZUK-VERI", 10);
    close(fd);
    fd = open("/disk/fat0/sysmode.txt", O_RDONLY);
    n = read(fd, b, sizeof(b));
    close(fd);
    check(n == 6 && !memcmp(b, "ikinci", 6), "silinen dosyanin eski fd'si yeni dosyayi bozmaz");
    unlink("/disk/fat0/sysmode.txt");

    /* Vnode önbelleği 256 girdili: diskte daha çok dosya olabilmeli */
    char name[40];
    ok = mkdir("/disk/fat0/sysmany") == 0;
    for (int i = 0; i < 300 && ok; i++) {
        snprintf(name, sizeof(name), "/disk/fat0/sysmany/f%d.txt", i);
        ok = put_file(name, "a") == 0;
    }
    check(ok, "fat32: ayni anda 300 dosya");
    snprintf(name, sizeof(name), "/disk/fat0/sysmany/f0.txt");
    fd = open(name, O_RDONLY);
    check(fd >= 0 && read(fd, b, 4) == 1 && b[0] == 'a', "fat32: onbellekten atilan dosya yeniden aciliyor");
    if (fd >= 0) close(fd);
    for (int i = 0; i < 300; i++) {
        snprintf(name, sizeof(name), "/disk/fat0/sysmany/f%d.txt", i);
        unlink(name);
    }
    check(rmdir("/disk/fat0/sysmany") == 0, "fat32: 300 dosya silindi");
}

static int copy_file(const char *from, const char *to) {
    static char buf[4096];
    int in = open(from, O_RDONLY), out = open(to, O_CREAT | O_WRONLY | O_TRUNC), r = -1;
    while (in >= 0 && out >= 0 && (r = read(in, buf, sizeof(buf))) > 0)
        if (write_all(out, buf, r) != r) { r = -1; break; }
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    return r;
}

/* Yetki programa bağlıdır. Reddedilme testleri sectest'tedir. */
static int same_as(const char *a, const char *b);
static void test_permissions(void) {
    static char log[20000];
    char win[12];
    const char *sv[] = { "sectest", win, 0 }, *cv[] = { "/disk/fat0/systest.elf", "child-caps", 0 };
    int st = -1, pid;
    check(sec_caps() == ZX_CAP_ALL && run_self("child-caps") == ZX_CAP_ALL, "yetki: systest ve cocugu tam yetkili");
    check(run_self("child-drop") == 0, "yetki: birakilan yetki geri gelmez, cocuga da gecmez");
    check(syscall2(ZX_SYS_SEC, 99, ZX_CAP_ALL) == -EINVAL, "yetki: yetki ekleyen bir cagri yok");

    int copied = copy_file("/disk/fat0/bin/systest.elf", cv[0]) == 0;
    pid = spawn(cv[0], cv);
    check(copied && pid > 0 && wait_pid(pid, &st) == pid && st == 0, "yetki: bin disina kopyalanan program yetkisini kaybeder");
    cv[1] = "child-data";
    pid = spawn(cv[0], cv);
    check(pid > 0 && wait_pid(pid, &st) == pid && st == 0 && run_self("child-data") == 1, "yetki: bin disindaki programin veri klasoru olmaz");
    unlink(cv[0]);

    mkdir("/disk/fat0/data/aurora");
    check(copy_file("/disk/fat0/notes.txt", "/disk/fat0/data/aurora/gizli.txt") == 0, "yetki: ZX_CAP_FILES butun veri klasorlerine girer");
    int id = zwin_open("Systest", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL);
    snprintf(win, sizeof(win), "%d", id);
    pid = spawnvp("sectest", sv);
    check(id >= 0 && pid > 0 && wait_pid(pid, &st) == pid && st == 0, "yetki: sectest basarili");
    zwin_destroy(id);
    check(same_as("/disk/fat0/data/aurora/gizli.txt", "/disk/fat0/notes.txt"), "yetki: baskasinin dosyasi bozulmadi");
    unlink("/disk/fat0/data/aurora/gizli.txt");
    int fd = open("/live/dmesg", O_RDONLY);
    read_all(fd, log, sizeof(log));
    if (fd >= 0) close(fd);
    check(strstr(log, "audit") && strstr(log, "refused pid") && strstr(log, "bin/sectest.elf"), "yetki: retler loga yazildi");
}

/* accept() karşı tarafı bildirmeli: httpd yönetici iznini buna göre verir */
static void test_accept_address(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0), st = -1;
    struct sockaddr_in a, peer;
    memset(&a, 0, sizeof(a));
    memset(&peer, 0, sizeof(peer));
    a.sin_family = AF_INET;
    a.sin_port = ftp_htons(8099);
    if (!check(s >= 0 && bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(s, 2) == 0, "accept: 8099 dinleniyor")) return;
    const char *av[] = { "systest", "child-dial", 0 };
    int pid = spawnvp("systest", av);
    unsigned int len = sizeof(peer);
    int c = pid > 0 ? accept(s, (struct sockaddr *)&peer, &len) : -1;
    check(c >= 0 && peer.sin_addr == ftp_htonl(0x7F000001u) && peer.sin_port != 0, "accept: karsi adres 127.0.0.1 ve portu dolu");
    if (c >= 0) close(c);
    close(s);
    if (pid > 0) wait_pid(pid, &st);
    check(st == 0, "accept: istemci baglandi");
}

static void test_processes(void) {
    check(run_self("child-crash") == -1, "islem: kernel bellegini okuyan alt islem oldu, sistem ayakta");
    int zero = open("/disk/fat0/welcome.txt", O_RDONLY);
    check(run_self("child-code") == -1 && run_self("child-const") == -1 && read(zero, (void *)(uintptr_t)child_main, 4) == -1 && errno == EFAULT,
          "islem: kod ve sabitler salt okunur, kernel eliyle de yazilamaz");
    close(zero);
    int room = meminfo("Free Pages");
    if (check(room > 2000, "islem: yigin denemesi icin 8 MB bos")) {
        check(run_self("child-deep") == 7, "islem: yigin dokundukca buyur (6 MB), kernel de dokunabilir");
        check(run_self("child-stack") == -1, "islem: yigini tasan alt islem oldu");
    }

    int fp = 0, fst;
    for (int i = 0; i < 4; i++) {
        const char *av[] = { "systest", "child-float", 0 };
        spawnvp("systest", av);
    }
    while (wait(&fst) > 0) if (fst == 7) fp++;
    check(fp == 4, "islem: yan yana dort programin ondalikli hesabi karismiyor");
#if __SIZEOF_POINTER__ == 8
    check(run_self("child-exec") == 7, "islem: execve sonrasi SSE yazmaclari temiz");
    int hit = run_self("child-fpe");
    if (hit == 1) printf("[SKIP] islem: SSE hatasi denenemedi, islemci uretmedi (QEMU'nun yazilim oykunmesi)\n");
    else check(hit == -1 && run_self("child-float") == 7, "islem: SSE hatasi yalnizca programi kapatir");
#endif

    /* Isınma: ilk çalıştırmada kalıcı önbellekler (vnode vb.) dolabilir */
    run_self("child-exit");
    sleep(200);
    int pages = meminfo("Free Pages"), heap = meminfo("KHEAP Used"), ok = 1;
    for (int i = 0; i < 25; i++) if (run_self("child-exit") != 7) ok = 0;
    check(ok, "islem: 25 kez calistir + bekle, malloc her seferinde calisti");
    int p2 = 0, h2 = 0;
    for (int i = 0; i < 25; i++) {
        p2 = meminfo("Free Pages");
        h2 = meminfo("KHEAP Used");
        if (p2 >= pages && h2 <= heap) break;
        sleep(200);
    }
    if (!check(pages > 0 && p2 >= pages && h2 <= heap, "islem: biten islemler bellegi geri verdi"))
        printf("       sayfa %d -> %d, heap %d -> %d\n", pages, p2, heap, h2);

    /* Aynı anda 6 çocuk, herhangi sırada toplanır */
    int got = 0, st;
    for (int i = 0; i < 6; i++) {
        const char *av[] = { "systest", "child-exit", 0 };
        if (spawnvp("systest", av) < 0) ok = 0;
    }
    while (wait(&st) > 0) if (st == 7) got++;
    check(ok && got == 6, "islem: 6 es zamanli cocuk wait() ile toplandi");
    check(wait(&st) < 0 && errno == ECHILD, "islem: cocuk kalmayinca ECHILD");
}

static void test_pipe_child(void) {
    int p[2], st = -1, pos = 0, ok = 1, r;
    if (!check(pipe(p) == 0, "pipe: olustur")) return;
    int saved = dup(STDOUT);
    dup2(p[1], STDOUT);
    const char *av[] = { "systest", "child-write", 0 };
    int pid = spawnvp("systest", av);
    dup2(saved, STDOUT);
    close(saved);
    close(p[1]);
    unsigned char b[700];
    while ((r = read(p[0], b, sizeof(b))) > 0) {
        for (int i = 0; i < r; i++) if (b[i] != pattern(pos + i)) ok = 0;
        pos += r;
    }
    close(p[0]);
    if (pid > 0) wait_pid(pid, &st);
    check(ok && pos == 12000 && st == 0, "pipe: alt islemden 12000 bayt eksiksiz geldi");
}

static char g_resp[128 * 1024];
static int run_piped(const char **av, const char *input);

/* ── UDP, DNS, HTTP istemcisi ───────────────────────────────────────────── */

static int udp_open(int port) {
    struct sockaddr_in a;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    net_addr(&a, 0, port);
    if (s >= 0 && bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) { int e = errno; close(s); errno = e; return -1; }
    return s;
}

/* s'de ms içinde paket var mı? */
static int udp_ready(int s, int ms) {
    struct pollfd pf = { s, POLLIN, 0 };
    return poll(&pf, 1, ms) == 1 && (pf.revents & POLLIN);
}

static int ep_set(int ep, int op, int fd, uint32_t events) {
    struct epoll_event e = { events, { .u64 = 0x1122334400000000ull + (unsigned)fd } };
    return epoll_ctl(ep, op, fd, &e);
}
/* Tek olay bekler: olay maskesi | 0: yok | -1: hata ya da başka fd */
static int ep_one(int ep, int fd, int ms) {
    struct epoll_event e[4];
    int n = epoll_wait(ep, e, 4, ms);
    return n == 0 ? 0 : n == 1 && e[0].data.u64 == 0x1122334400000000ull + (unsigned)fd ? (int)e[0].events : -1;
}

static void test_eventfd(void) {
    uint64_t v = 0, max = 0xFFFFFFFFFFFFFFFEull, one = 1, bad = ~0ull;
    int e = eventfd(3, EFD_NONBLOCK), s = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    int ok = e >= 0 && write(e, &one, 8) == 8 && read(e, &v, 8) == 8 && v == 4 && read(e, &v, 8) < 0 && errno == EAGAIN;
    check(ok && read(e, &v, 4) < 0 && errno == EINVAL && write(e, &bad, 8) < 0 && errno == EINVAL && eventfd(0, 2) < 0 && errno == EINVAL, "eventfd: toplar, okununca sifirlanir, bozuk istek reddedilir");
    ok = read(s, &v, 8) == 8 && v == 1 && read(s, &v, 8) == 8 && v == 1 && read(s, &v, 8) < 0 && errno == EAGAIN;
    check(ok && write(e, &max, 8) == 8 && write(e, &one, 8) < 0 && errno == EAGAIN && read(e, &v, 8) == 8 && v == max, "eventfd: semafor kipi ve sayacin siniri");
    close(e); close(s);
}

static void test_fcntl(void) {
    int p[2], n = 0, r, d;
    uint64_t v;
    char b[600];
    if (!check(pipe2(p, O_NONBLOCK | O_CLOEXEC) == 0 && pipe2(p + 0, 1) < 0 && errno == EINVAL, "fcntl: pipe2")) return;
    int ok = fcntl(p[0], F_GETFL) == (O_RDONLY | O_NONBLOCK) && fcntl(p[1], F_GETFL) == (O_WRONLY | O_NONBLOCK) && fcntl(p[0], F_GETFD) == FD_CLOEXEC;
    check(ok && read(p[0], b, 1) < 0 && errno == EAGAIN, "fcntl: beklemeyen boru bosken EAGAIN");
    memset(b, 'a', sizeof(b));
    while ((r = write(p[1], b, sizeof(b))) > 0 && n < 1 << 20) n += r;
    ok = r < 0 && errno == EAGAIN && n >= 512;
    while ((r = read(p[0], b, sizeof(b))) > 0) n -= r;
    check(ok && r < 0 && errno == EAGAIN && n == 0, "fcntl: beklemeyen boru dolunca EAGAIN, yazilan eksiksiz okunur");

    d = dup(p[0]);                                         /* O_NONBLOCK açık dosyanın, FD_CLOEXEC numaranındır */
    ok = d >= 0 && fcntl(d, F_GETFD) == 0 && fcntl(d, F_SETFL, 0) == 0 && fcntl(p[0], F_GETFL) == O_RDONLY && fcntl(d, F_SETFL, O_NONBLOCK) == 0;
    check(ok && close(p[1]) == 0 && read(d, b, 1) == 0, "fcntl: kopya ayni bayraklari paylasir, yazan kapaninca EOF");
    close(d); close(p[0]);

    int e = eventfd(0, EFD_CLOEXEC), f = open("/wire/null", O_RDWR | O_CLOEXEC);
    ok = e >= 0 && fcntl(e, F_GETFD) == FD_CLOEXEC && fcntl(e, F_SETFL, O_NONBLOCK) == 0 && read(e, &v, 8) < 0 && errno == EAGAIN;
    check(ok && fcntl(f, F_GETFD) == FD_CLOEXEC && fcntl(f, F_SETFD, 0) == 0 && fcntl(f, F_GETFD) == 0, "fcntl: eventfd ve open bayraklari");
    ok = fcntl(f, F_DUPFD, 1024) < 0 && errno == EINVAL && fcntl(f, 99, 0) < 0 && errno == EINVAL && fcntl(777, F_GETFD) < 0 && errno == EBADF && fcntl(777, F_DUPFD, 0) < 0 && errno == EBADF;
    check(ok, "fcntl: bozuk istekler reddedilir");

    ok = fcntl(f, F_DUPFD_CLOEXEC, 1000) == 1000 && fcntl(f, F_DUPFD, 1000) == 1001;
    check(ok && run_self("child-ce") == 0 && write(1000, "x", 1) == 1, "fcntl: FD_CLOEXEC cocuga gecmez, bizde acik kalir");
    ok = close(1000) == 0 && dup2(f, 1000) == 1000 && fcntl(1000, F_GETFD) == 0 && close(1000) == 0;
    check(ok && run_self("child-ceexec") == 0, "fcntl: execve FD_CLOEXEC olani kapatir, numara yeniden kullanilinca bayrak kalmaz");
    close(1001); close(e); close(f);
}

static void test_epoll(void) {
    int ep = epoll_create1(0), p[2], q[2], ok;
    char b[16];
    if (!check(ep >= 0 && pipe(p) == 0 && ep_set(ep, EPOLL_CTL_ADD, p[0], EPOLLIN) == 0, "epoll: acma ve ekleme")) return;
    int t0 = uptime_ms(), none = epoll_wait(ep, (struct epoll_event[1]){ { 0, { 0 } } }, 1, 50), took = uptime_ms() - t0;
    check(none == 0 && took >= 40 && took < 1000, "epoll: hazir olan yoksa sure dolar");
    ok = write(p[1], "abc", 3) == 3 && ep_one(ep, p[0], 1000) == EPOLLIN && ep_one(ep, p[0], 0) == EPOLLIN && read(p[0], b, 16) == 3 && ep_one(ep, p[0], 0) == 0;
    check(ok, "epoll: okunana dek bildirir, okununca susar");

    ok = ep_set(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLET) == 0 && write(p[1], "a", 1) == 1 && ep_one(ep, p[0], 0) == EPOLLIN && ep_one(ep, p[0], 0) == 0 &&
         write(p[1], "b", 1) == 1 && ep_one(ep, p[0], 0) == EPOLLIN && ep_one(ep, p[0], 0) == 0;
    int gap = read(p[0], b, 16) == 2 && write(p[1], "c", 1) == 1;      /* epoll hiç "boş" görmedi */
    check(ok && gap && ep_one(ep, p[0], 0) == EPOLLIN && read(p[0], b, 16) == 1 && ep_one(ep, p[0], 0) == 0, "epoll: EPOLLET her yeni veride bir kez, bitirip dolani da kacirmaz");

    ok = ep_set(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLONESHOT) == 0 && write(p[1], "a", 1) == 1 && ep_one(ep, p[0], 0) == EPOLLIN && write(p[1], "b", 1) == 1 && ep_one(ep, p[0], 0) == 0 &&
         ep_set(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLONESHOT) == 0 && ep_one(ep, p[0], 0) == EPOLLIN;
    check(ok, "epoll: EPOLLONESHOT bir kez, MOD yeniden acar");

    int file = open("/disk/fat0/bin/systest.elf", O_RDONLY);
    ok = ep_set(ep, EPOLL_CTL_ADD, p[0], EPOLLIN) < 0 && errno == EEXIST && ep_set(ep, EPOLL_CTL_MOD, p[1], EPOLLOUT) < 0 && errno == ENOENT && ep_set(ep, EPOLL_CTL_DEL, p[1], 0) < 0 && errno == ENOENT &&
         ep_set(ep, EPOLL_CTL_ADD, file, EPOLLIN) < 0 && errno == EPERM && ep_set(ep, EPOLL_CTL_ADD, ep, EPOLLIN) < 0 && errno == EINVAL && ep_set(ep, EPOLL_CTL_ADD, 999, EPOLLIN) < 0 && errno == EBADF &&
         ep_set(p[0], EPOLL_CTL_ADD, p[1], EPOLLIN) < 0 && errno == EINVAL && ep_set(ep, 4, p[0], 0) < 0 && errno == EINVAL && epoll_create1(1) < 0 && errno == EINVAL;
    check(ok, "epoll: yinelenen, olmayan, dosya, kendisi ve bozuk istekler reddedilir");
    ok = epoll_wait(ep, (struct epoll_event *)(uintptr_t)KERNEL_ADDR, 1, 0) < 0 && errno == EFAULT && epoll_wait(ep, (struct epoll_event *)b, 0, 0) < 0 && errno == EINVAL &&
         syscall3(ZX_SYS_EPOLL_CTL, ep, 1, KERNEL_ADDR) == -EFAULT && syscall2(ZX_SYS_EPOLL_WAIT, ep, KERNEL_ADDR) == -EFAULT;
    check(ok, "epoll: kernel adresi -> EFAULT");
    close(file);

    /* Kayıt açık dosyaya bağlı: kopyası durdukça yaşar, son kopya kapanınca gider */
    ep_set(ep, EPOLL_CTL_MOD, p[0], EPOLLIN);
    int copy = dup(p[0]), was = p[0];
    close(p[0]);
    ok = ep_one(ep, was, 0) == EPOLLIN && close(copy) == 0 && ep_one(ep, was, 0) == 0;
    close(p[1]);
    ok = ok && pipe(q) == 0 && write(q[1], "x", 1) == 1 && ep_one(ep, was, 0) == 0;
    check(ok, "epoll: son kopya kapaninca kayit silinir, yeni dosyaya gecmez");
    ok = ep_set(ep, EPOLL_CTL_ADD, q[0], 0) == 0 && ep_one(ep, q[0], 0) == 0 && close(q[1]) == 0 && (ep_one(ep, q[0], 0) & EPOLLHUP);
    check(ok && ep_set(ep, EPOLL_CTL_DEL, q[0], 0) == 0 && ep_one(ep, q[0], 0) == 0, "epoll: istenmese de EPOLLHUP, DEL sonrasi sessizlik");
    close(q[0]);

    enum { MANY = 100 };
    int fd[MANY], n = 0, seen = 0;
    char hit[1024] = { 0 };
    while (n < MANY && (fd[n] = eventfd(1, 0)) >= 0 && ep_set(ep, EPOLL_CTL_ADD, fd[n], EPOLLIN) == 0) n++;
    for (int i = 0; i < MANY / 10; i++) {
        struct epoll_event e[10];
        int k = epoll_wait(ep, e, 10, 0);
        while (k-- > 0) { int at = e[k].data.fd & 1023; seen += !hit[at]; hit[at] = 1; }
    }
    struct pollfd pf = { ep, POLLIN, 0 };
    check(n == MANY && seen == MANY && poll(&pf, 1, 0) == 1, "epoll: 100 hazir fd onar onar, hepsine sira gelir; epoll'un kendisi de beklenir");
    while (n > 0) close(fd[--n]);
    check(poll(&pf, 1, 0) == 0 && close(ep) == 0, "epoll: hepsi kapaninca bos");
}

static int sock_error(int s) {
    int e = -1;
    unsigned int len = sizeof(e);
    return getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &len) == 0 ? e : -1;
}
static int poll_fd(int fd, int events, int ms) {
    struct pollfd p = { fd, (short)events, 0 };
    return poll(&p, 1, ms) == 1 ? p.revents : 0;
}

static void test_nonblock_net(void) {
    int l = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), a = -1, r, sent = 0, got = 0, bad = 0;
    struct sockaddr_in to;
    static char b[4096];
    net_addr(&to, 0, 8097);
    int ok = fcntl(l, F_GETFL) == (O_RDWR | O_NONBLOCK) && fcntl(l, F_GETFD) == FD_CLOEXEC && bind(l, (struct sockaddr *)&to, sizeof(to)) == 0 && listen(l, 2) == 0;
    check(ok && accept(l, 0, 0) < 0 && errno == EAGAIN, "beklemeyen soket: gelen yokken accept EAGAIN");
    net_addr(&to, LOOPBACK, 8097);
    r = connect(c, (struct sockaddr *)&to, sizeof(to));
    ok = (r == 0 || errno == EINPROGRESS) && poll_fd(c, POLLOUT, 3000) == POLLOUT && sock_error(c) == 0 && connect(c, (struct sockaddr *)&to, sizeof(to)) < 0 && errno == EISCONN;
    check(ok, "beklemeyen soket: connect hemen doner, baglaninca POLLOUT");
    if (poll_fd(l, POLLIN, 3000) == POLLIN) a = accept4(l, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC);
    check(a >= 0 && fcntl(a, F_GETFD) == FD_CLOEXEC && read(a, b, 1) < 0 && errno == EAGAIN, "beklemeyen soket: accept4, veri yokken okuma EAGAIN");

    /* Karşı taraf okumadan yaz: dolunca EAGAIN, okundukça sürer, hiçbir bayt kaybolmaz */
    for (int full = 0, t0 = uptime_ms(); a >= 0 && got < 100000 && uptime_ms() - t0 < 20000; ) {
        while (sent < 100000) {
            for (int i = 0; i < 1000; i++) b[i] = (char)pattern(sent + i);
            if ((r = write(c, b, 100000 - sent < 1000 ? 100000 - sent : 1000)) <= 0) { bad += errno != EAGAIN; full++; break; }
            sent += r;
        }
        if (full == 1 && got == 0) poll_fd(c, POLLOUT, 100);
        while ((r = read(a, b, sizeof(b))) > 0) {
            for (int i = 0; i < r; i++) bad += b[i] != (char)pattern(got + i);
            got += r;
        }
        bad += r == 0 || errno != EAGAIN || (got == 100000 && !full);
        if (got < 100000) poll_fd(a, POLLIN, 100);
    }
    if (!check(sent == 100000 && got == 100000 && !bad, "beklemeyen soket: 100000 bayt eksiksiz, dolunca EAGAIN")) printf("       giden %d, gelen %d, bozuk %d\n", sent, got, bad);
    if (a >= 0) close(a);
    check(poll_fd(c, POLLIN, 3000) & POLLHUP && read(c, b, 1) == 0, "beklemeyen soket: karsi taraf kapatinca HUP ve EOF");
    close(c); close(l);

    c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    net_addr(&to, LOOPBACK, 7998);
    r = connect(c, (struct sockaddr *)&to, sizeof(to));
    ok = r < 0 && (errno == ECONNREFUSED || (errno == EINPROGRESS && (poll_fd(c, POLLOUT, 3000) & POLLERR) && sock_error(c) == ECONNREFUSED));
    check(ok && sock_error(c) == 0, "beklemeyen soket: reddedilen baglanti POLLERR ve SO_ERROR verir");
    close(c);

    c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    net_addr(&to, htonl(0xC0000201u), 81);                 /* 192.0.2.1: belgelere ayrılmış, kimse yanıtlamaz */
    int t0 = uptime_ms();
    ok = connect(c, (struct sockaddr *)&to, sizeof(to)) < 0 && errno == EINPROGRESS && connect(c, (struct sockaddr *)&to, sizeof(to)) < 0 && errno == EALREADY &&
         write(c, "x", 1) < 0 && errno == EAGAIN && uptime_ms() - t0 < 1000;
    check(ok, "beklemeyen soket: baglanirken EALREADY, yazma EAGAIN");
    r = poll_fd(c, POLLOUT, 15000);                        /* ağ geçidi reddedebilir de; ikisi de sonuçtur */
    r = r & POLLERR ? sock_error(c) : -1;
    if (!check(r == ETIMEDOUT || r == ECONNREFUSED, "beklemeyen soket: yanitsiz baglanti hatayla biter")) printf("       sonuc %d, %d ms\n", r, uptime_ms() - t0);
    close(c);

    c = udp_open(5603);
    ok = c >= 0 && fcntl(c, F_SETFL, O_NONBLOCK) == 0 && read(c, b, 8) < 0 && errno == EAGAIN && recvfrom(c, b, 8, 0, 0, 0) < 0 && errno == EAGAIN;
    ok = ok && getsockopt(c, 1, 99, b, &(unsigned int){ 4 }) < 0 && errno == ENOPROTOOPT && getsockopt(0, SOL_SOCKET, SO_ERROR, b, &(unsigned int){ 4 }) < 0;
    check(ok, "beklemeyen soket: UDP okumasi EAGAIN, bilinmeyen secenek reddedilir");
    close(c);
}

static void test_epoll_net(void) {
    int ep = epoll_create1(0), a = udp_open(5602), c = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to;
    char b[8];
    net_addr(&to, LOOPBACK, 5602);
    int ok = a >= 0 && ep_set(ep, EPOLL_CTL_ADD, a, EPOLLIN | EPOLLET) == 0 && ep_one(ep, a, 0) == 0;
    ok = ok && sendto(c, "1", 1, 0, &to, sizeof(to)) == 1 && ep_one(ep, a, 2000) == EPOLLIN && ep_one(ep, a, 0) == 0 && read(a, b, 8) == 1;
    ok = ok && sendto(c, "2", 1, 0, &to, sizeof(to)) == 1 && ep_one(ep, a, 2000) == EPOLLIN && read(a, b, 8) == 1 && b[0] == '2';
    check(ok, "epoll: UDP soketinde her paket bir kez bildirilir");
    close(a); close(c); close(ep);
}

static void test_udp(void) {
    static unsigned char big[ZX_UDP_MAX + 1], back[ZX_UDP_MAX + 1];
    struct sockaddr_in to, from;
    char b[32];
    int a = udp_open(5601), c = socket(AF_INET, SOCK_DGRAM, 0);
    if (!check(a >= 0 && c >= 0, "udp: soket acma ve porta baglama")) return;
    check(udp_open(5601) < 0 && errno == EADDRINUSE, "udp: dolu port -> EADDRINUSE");
    check(udp_open(68) < 0 && errno == EADDRINUSE, "udp: kernel'in DHCP portu alinamaz");
    check(recvfrom(a, b, sizeof(b), MSG_DONTWAIT, 0, 0) < 0 && errno == EAGAIN, "udp: bos kuyruk -> EAGAIN");
    check(write(c, "x", 1) < 0 && errno == ENOTCONN, "udp: adressiz write -> ENOTCONN");

    net_addr(&to, LOOPBACK, 5601);
    int sent = sendto(c, "bir", 3, 0, &to, sizeof(to)) == 3 && sendto(c, "ikinci", 6, 0, &to, sizeof(to)) == 6;
    int n1 = udp_ready(a, 2000) ? recvfrom(a, b, sizeof(b), 0, &from, 0) : -1;
    check(sent && n1 == 3 && !memcmp(b, "bir", 3), "udp: ilk paket kendi sinirinda geldi");
    check(from.sin_addr == LOOPBACK && ntohs(from.sin_port) >= 49152, "udp: gonderen adresi ve portu dogru");
    int n2 = udp_ready(a, 2000) ? recvfrom(a, b, 2, 0, 0, 0) : -1;
    check(n2 == 2 && !memcmp(b, "ik", 2) && !udp_ready(a, 100), "udp: sigmayan paketin kalani atilir");

    check(connect(c, (struct sockaddr *)&to, sizeof(to)) == 0, "udp: connect");
    for (int i = 0; i < ZX_UDP_MAX; i++) big[i] = pattern(i);
    int n3 = write(c, big, ZX_UDP_MAX) == ZX_UDP_MAX && udp_ready(a, 2000) ? read(a, back, sizeof(back)) : -1;
    check(n3 == ZX_UDP_MAX && !memcmp(big, back, ZX_UDP_MAX), "udp: en buyuk paket (1472 bayt)");
    check(write(c, big, ZX_UDP_MAX + 1) < 0 && errno == EMSGSIZE, "udp: daha buyugu -> EMSGSIZE");

    /* connect() yapılmış soket başkasından gelen paketi almamalı */
    int x = udp_open(0);
    sendto(x, "sahte", 5, 0, &from, sizeof(from));         /* from = c'nin adresi */
    check(x >= 0 && !udp_ready(c, 200), "udp: bagli sokete yabanci paket girmez");
    sendto(a, "gercek", 6, 0, &from, sizeof(from));
    check(udp_ready(c, 2000) && read(c, b, sizeof(b)) == 6, "udp: beklenen adresten yanit gelir");

    for (int i = 0; i < 100; i++) { write(c, "dolu", 4); if (i % 8 == 7) sleep(20); }
    int got = 0;
    while (got < 200 && recvfrom(a, b, sizeof(b), MSG_DONTWAIT, 0, 0) == 4) got++;
    check(got > 0 && got <= 16, "udp: okunmayan paketler sinirli birikir");

    struct zx_msg bad = { 0x40000000u, 16, 0, LOOPBACK, htons(5601), 0 };
    check(syscall2(SYS_SENDTO, c, (intptr_t)&bad) == -EFAULT && syscall2(SYS_RECVFROM, a, (intptr_t)&bad) == -EFAULT &&
          syscall2(SYS_SENDTO, c, 0x40000000) == -EFAULT, "udp: kernel adresi -> EFAULT");
    int t = socket(AF_INET, SOCK_STREAM, 0);
    check(sendto(t, "x", 1, 0, &to, sizeof(to)) < 0 && errno == EOPNOTSUPP, "udp: TCP soketinde sendto -> EOPNOTSUPP");
    close(t);
    close(x);
    close(c);
    close(a);
    int ok = 0;
    for (int i = 0; i < 100; i++) { int s = udp_open(5601); if (s >= 0) { ok++; close(s); } }
    check(ok == 100, "udp: 100 kez ac-kapat (soket sizmaz)");
}

static void test_dns(void) {
    static const struct { const char *text; int ok; } ips[] = {
        { "10.0.2.15", 1 }, { "255.255.255.255", 1 }, { "256.1.1.1", 0 }, { "1.2.3", 0 }, { "1.2.3.4.5", 0 },
        { "", 0 }, { "1..2.3", 0 }, { "1.2.3.4x", 0 }, { "0001.2.3.4", 0 },
    };
    uint32_t ip = 0;
    char text[NET_IP_TEXT];
    int good = 1;
    for (unsigned i = 0; i < sizeof(ips) / sizeof(ips[0]); i++) {
        int r = net_parse_ip(ips[i].text, &ip) == 0;
        if (r != ips[i].ok || (r && strcmp(net_format_ip(ip, text), ips[i].text))) good = 0;
    }
    check(good, "dns: IP metni cozme ve yazma");
    check(dns_server(&ip) == 0, "dns: sistemin sunucusu okunuyor");
    check(net_resolve("localhost", &ip) == 0 && ip == LOOPBACK, "dns: localhost");

    const char *av[] = { "systest", "child-dns", 0 };
    int st = -1, pid = spawnvp("systest", av);
    uint32_t want = htonl(0x01020304u);
#define ASK(name) (ip = 0, dns_query(name, LOOPBACK, FAKE_DNS_PORT, 1000, &ip))
    check(pid > 0 && ASK("iyi.test") == 0 && ip == want, "dns: ad cozuldu");
    check(ASK("sahte.test") == 0 && ip == want, "dns: yanlis numarali sahte yanit atlanir");
    check(ASK("yok.test") < 0 && errno == ENOENT, "dns: olmayan ad -> ENOENT");
    check(dns_query("kesik.test", LOOPBACK, FAKE_DNS_PORT, 200, &ip) < 0 && errno == ETIMEDOUT, "dns: kesik yanit kabul edilmez");
    check(dns_query("sus.test", LOOPBACK, FAKE_DNS_PORT, 200, &ip) < 0 && errno == ETIMEDOUT, "dns: susan sunucu -> ETIMEDOUT");
    char lng[80];
    memset(lng, 'a', 70);
    strcpy(lng + 70, ".test");
    check(ASK(lng) < 0 && errno == EINVAL && ASK("a..b") < 0 && ASK("") < 0 && ASK("bos luk.test") < 0, "dns: gecersiz adlar -> EINVAL");
    check(ASK("son.test.") == 0 && ip == want, "dns: sonu noktali ad");
    check(wait_pid(pid, &st) == pid && st == 0, "dns: sahte sunucu kapandi");
#undef ASK
}

static int g_sink_len, g_sink_bad;
static int sink_check(void *arg, const char *data, int len) {
    (void)arg;
    for (int i = 0; i < len; i++) if ((unsigned char)data[i] != pattern(g_sink_len + i)) g_sink_bad = 1;
    g_sink_len += len;
    return 0;
}
static int sink_stop(void *arg, const char *data, int len) { (void)arg; (void)data; (void)len; errno = ENOSPC; return -1; }

static int same_as(const char *path, const char *other) {
    char a[256], b[256];
    int fa = open(path, O_RDONLY), fb = open(other, O_RDONLY), same = fa >= 0 && fb >= 0, n;
    while (same) {
        n = read(fa, a, sizeof(a));
        if (read(fb, b, sizeof(b)) != n || (n > 0 && memcmp(a, b, (size_t)n))) same = 0;
        if (n <= 0) break;
    }
    if (fa >= 0) close(fa);
    if (fb >= 0) close(fb);
    return same;
}

static void test_http_client(void) {
    char host[HTTP_HOST_MAX], path[HTTP_PATH_MAX];
    static http_info_t info;
    int port = 0, st = -1;
    check(http_url_parse("http://zerux.test:8080/a/b.htm?x=1#y", host, &port, path) == 0 &&
          !strcmp(host, "zerux.test") && port == 8080 && !strcmp(path, "/a/b.htm?x=1"), "http: URL ayristirma");
    check(http_url_parse("zerux.test", host, &port, path) == 0 && port == 80 && !strcmp(path, "/"), "http: yalin sunucu adi");
    check(http_url_parse("https://zerux.test/", host, &port, path) < 0 && errno == EPROTONOSUPPORT, "http: https -> desteklenmiyor");
    check(http_url_parse("http://a:99999/", host, &port, path) < 0 && http_url_parse("http:///x", host, &port, path) < 0 &&
          http_url_parse("http://a/x\r\nCookie: 1", host, &port, path) < 0 && http_url_parse("", host, &port, path) < 0,
          "http: gecersiz URL'ler reddedilir");

    const char *av[] = { "systest", "child-http", 0 };
    int pid = spawnvp("systest", av), s = dial_wait(FAKE_HTTP_PORT);
    if (s >= 0) close(s);
    if (!check(pid > 0 && s >= 0, "http: sahte sunucu acildi")) return;
#define GET(p) (g_sink_len = g_sink_bad = 0, http_get("http://127.0.0.1:8098" p, sink_check, 0, &info))
    check(GET("/parca") == 0 && info.status == 200 && g_sink_len == 3000 && !g_sink_bad, "http: parcali (chunked) govde");
    check(GET("/yon") == 0 && info.redirects == 1 && g_sink_len == 3000 && !g_sink_bad && strstr(info.url, "/parca"), "http: yonlendirme izlenir");
    check(GET("/dongu") < 0 && errno == EPROTO, "http: sonsuz yonlendirme kesilir");
    check(GET("/https") < 0 && errno == EPROTONOSUPPORT, "http: https yonlendirmesi bildirilir");
    check(GET("/kesik") < 0 && errno == EPROTO, "http: yarim kalan govde hatadir");
    check(GET("/kotu") < 0 && errno == EPROTO, "http: bozuk parca boyu hatadir");
    check(GET("/sacma") < 0 && errno == EPROTO, "http: HTTP olmayan yanit hatadir");
    check(GET("/uzunsuz") == 0 && g_sink_len == 15, "http: uzunluk bildirilmeyen govde");
    check(GET("/olmayan") == 0 && info.status == 404 && g_sink_len == 0, "http: 404 govdesi dosyaya yazilmaz");
    check(http_get("http://127.0.0.1:8098/parca", sink_stop, 0, &info) < 0 && errno == ENOSPC, "http: yazma hatasi indirmeyi durdurur");

    /* wget: yarım kalan indirme dosya bırakmamalı */
    const char *cut[] = { "wget", "http://127.0.0.1:8098/kesik", "/user/kesik.tmp", 0 };
    struct stat fs;
    st = run_piped(cut, "");
    check(st == 1 && stat("/user/kesik.tmp", &fs) < 0, "wget: yarim kalan dosya silinir");
    const char *scr[] = { "wget", "127.0.0.1:8098/uzunsuz", "-", 0 };
    st = run_piped(scr, "");
    check(st == 0 && !strcmp(g_resp, "kapaninca biter"), "wget: '-' ile ekrana yazar");
    check(GET("/son") == 0 && wait_pid(pid, &st) == pid && st == 0, "http: sahte sunucu kapandi");
    check(GET("/son") < 0 && errno == ECONNREFUSED, "http: kapali port -> ECONNREFUSED");
#undef GET

    /* wget + httpd: gerçek dosya, FAT'e sığmayan ad kısaltılır */
    const char *sv[] = { "httpd", "8082", "--max", "3", 0 };
    pid = spawnvp("httpd", sv);
    s = dial_wait(8082);
    if (s >= 0) close(s);
    const char *w1[] = { "wget", "http://127.0.0.1:8082/index.html", "/disk/fat0/wgettest.tmp", 0 };
    st = run_piped(w1, "");
    check(st == 0 && same_as("/disk/fat0/wgettest.tmp", "/disk/fat0/index.html"), "wget: httpd'den inen dosya birebir ayni");
    unlink("/disk/fat0/wgettest.tmp");
    const char *w2[] = { "wget", "http://127.0.0.1:8082/yok.htm", "/disk/fat0/wgettest.tmp", 0 };
    st = run_piped(w2, "");
    check(st == 1 && stat("/disk/fat0/wgettest.tmp", &fs) < 0, "wget: 404 dosya olusturmaz, cikis kodu 1");
    check(wait_pid(pid, &st) == pid && st == 0, "wget: httpd kapandi");
}

/* ── httpd ──────────────────────────────────────────────────────────────── */


/* İsteği yollar, bağlantı kapanana kadar okur. Dönüş: toplam bayt | -1 */
static int http_port(int port, const char *req) {
    int s = dial_wait(port);
    if (s < 0) return -1;
    write_all(s, req, strlen(req));
    int n = read_all(s, g_resp, sizeof(g_resp));
    close(s);
    return n;
}

static int http_status(void) { return strncmp(g_resp, "HTTP/1.1 ", 9) ? -1 : atoi(g_resp + 9); }

/* httpd yalnızca web dosyası sunar: yönetim ve web masaüstü yolları kapalı olmalı */
static void test_httpd(void) {
    static const struct { const char *req; int status; const char *what; } t[] = {
        { "GET /notes.txt HTTP/1.1\r\n\r\n", 403, "httpd: web dosyasi olmayan dosya -> 403" },
        { "GET /yok.htm HTTP/1.1\r\n\r\n", 404, "httpd: olmayan sayfa -> 404" },
        { "GET /desktop.js HTTP/1.1\r\n\r\n", 404, "httpd: web masaustu imajda yok -> 404" },
        { "GET /../cfg/login.cfg HTTP/1.1\r\n\r\n", 403, "httpd: .. ile ust dizine cikis -> 403" },
        { "GET /cfg/login.cfg HTTP/1.1\r\n\r\n", 403, "httpd: parola dosyasi -> 403" },
        { "GET /api/dmesg HTTP/1.1\r\n\r\n", 403, "httpd: yonetim arayuzu yok (/api)" },
        { "GET /ws/terminal HTTP/1.1\r\nUpgrade: websocket\r\n\r\n", 403, "httpd: web terminali yok (/ws)" },
        { "POST /api/shell HTTP/1.1\r\nContent-Length: 2\r\n\r\nps", 501, "httpd: GET disindaki yontem -> 501" },
        { "sacma sapan bir istek\r\n\r\n", 501, "httpd: bozuk istek -> 501" },
    };
    enum { N = sizeof(t) / sizeof(t[0]), REPEAT = 20 };
    int s = dial(80), st = -1;
    check(s < 0, "httpd: varsayilan olarak kapali (port 80)");
    if (s >= 0) close(s);

    char max[8];
    snprintf(max, sizeof(max), "%d", 1 + N + REPEAT);
    const char *av[] = { "httpd", "8081", "--max", max, 0 };
    int pid = spawnvp("httpd", av);
    if (!check(pid > 0, "httpd: 8081 portunda baslatildi")) return;

    struct stat fs;
    int have = stat("/disk/fat0/index.html", &fs);
    int n = http_port(8081, "GET / HTTP/1.1\r\nHost: zerux\r\n\r\n");
    char *body = strstr(g_resp, "\r\n\r\n");
    int blen = body ? n - (int)(body + 4 - g_resp) : -1;
    if (!check(http_status() == 200 && have == 0 && blen == (int)fs.st_size, "httpd: GET / dosyanin tamamini yolladi"))
        printf("       durum %d, govde %d, dosya %d bayt\n", http_status(), blen, have == 0 ? (int)fs.st_size : -1);
    for (int i = 0; i < N; i++) {
        g_resp[0] = '\0';
        http_port(8081, t[i].req);
        check(http_status() == t[i].status, t[i].what);
    }
    int ok = 0;
    for (int i = 0; i < REPEAT; i++) if (http_port(8081, "GET / HTTP/1.1\r\n\r\n") > 0 && http_status() == 200) ok++;
    if (!check(ok == REPEAT, "httpd: bozuk isteklerden sonra 20 ardisik istek")) printf("       %d/%d\n", ok, REPEAT);
    check(wait_pid(pid, &st) == pid && st == 0, "httpd: --max sonrasi duzgun kapandi");
}

/* ── ftpd ───────────────────────────────────────────────────────────────── */

#define FTP_LEN 10000

/* Komut yolla (NULL ise yalnızca oku), yanıt kodunu döndür */
static int ftp_cmd(int c, const char *cmd) {
    char line[128];
    if (cmd) ftp_send_line(c, cmd);
    return ftp_recv_line(c, line, sizeof(line)) > 0 ? atoi(line) : -1;
}

/* Ham protokolle veri aktarımı. passive: önce EPSV yollar ve hemen bağlanır
 * (curl/ftplib gibi), değilse "150" yanıtından sonra bağlanır (ftp.elf gibi). */
static int ftp_store(int c, const char *name, const void *data, int len, int passive) {
    char cmd[80];
    snprintf(cmd, sizeof(cmd), "STOR %s", name);
    int d = -1;
    if (passive) { if (ftp_cmd(c, "EPSV") != 229) return -1; d = dial(FTP_DATA_PORT); }
    int code = ftp_cmd(c, cmd);
    if (code != 150) { if (d >= 0) close(d); return code; }
    if (!passive) d = dial(FTP_DATA_PORT);
    if (d < 0) return -1;
    int sent = write_all(d, data, len);
    close(d);
    code = ftp_cmd(c, 0);
    return sent == len ? code : -1;
}

static int ftp_fetch(int c, const char *cmd, void *buf, int cap, int passive, int *got) {
    int d = -1, r;
    *got = 0;
    if (passive) { if (ftp_cmd(c, "EPSV") != 229) return -1; d = dial(FTP_DATA_PORT); }
    int code = ftp_cmd(c, cmd);
    if (code != 150) { if (d >= 0) close(d); return code; }
    if (!passive) d = dial(FTP_DATA_PORT);
    if (d < 0) return -1;
    while (*got < cap && (r = read(d, (char *)buf + *got, cap - *got)) > 0) *got += r;
    close(d);
    return ftp_cmd(c, 0);
}

static const char g_user[] = HESAP_SYSTEM, g_password[] = "sinama parolasi 9";

static int ftp_login(int c) {
    char cmd[HESAP_PASS_MAX + 8];
    if (ftp_cmd(c, 0) != 220) return -1;
    snprintf(cmd, sizeof(cmd), "USER %s", g_user);
    ftp_cmd(c, cmd);
    snprintf(cmd, sizeof(cmd), "PASS %s", g_password);
    return ftp_cmd(c, cmd);
}

static void test_ftpd(void) {
    static unsigned char out[FTP_LEN], in[FTP_LEN + 100];
    struct stat st;
    int got;
    for (int i = 0; i < FTP_LEN; i++) out[i] = pattern(i);
    unlink("/disk/fat0/sysftp.bin");

    int c = dial(FTP_CTRL_PORT);                           /* services.cfg'de açılmış olabilir */
    if (c < 0) {
        const char *av[] = { "ftpd", 0 };
        if (!check(spawnvp("ftpd", av) > 0, "ftpd: baslatildi")) return;
        c = dial_wait(FTP_CTRL_PORT);
    }
    if (!check(c >= 0 && ftp_cmd(c, 0) == 220, "ftpd: karsilama mesaji")) { if (c >= 0) close(c); return; }

    check(ftp_cmd(c, "LIST") == 530 && ftp_cmd(c, "RETR notes.txt") == 530 && ftp_cmd(c, "STOR x.txt") == 530,
          "ftpd: giris yapmadan LIST/RETR/STOR reddedilir");
    char line[ZX_USER_MAX + 8];
    snprintf(line, sizeof(line), "USER %s", g_user);
    ftp_cmd(c, line);
    check(ftp_cmd(c, "PASS yanlis") == 530 && ftp_cmd(c, "LIST") == 530, "ftpd: yanlis sifre reddedilir");
    ftp_cmd(c, line);
    char pass[HESAP_PASS_MAX + 8];
    snprintf(pass, sizeof(pass), "PASS %s", g_password);
    if (!check(ftp_cmd(c, pass) == 230, "ftpd: hesap parolasiyla giris")) { close(c); return; }

    check(ftp_store(c, "sysftp.bin", out, FTP_LEN, 0) == 226, "ftpd: STOR 10000 bayt");
    check(ftp_fetch(c, "RETR sysftp.bin", in, sizeof(in), 0, &got) == 226 && got == FTP_LEN && !memcmp(in, out, FTP_LEN),
          "ftpd: RETR ayni veriyi geri verdi");
    check(ftp_store(c, "sysftp.bin", "kisa", 4, 1) == 226 && stat("/disk/fat0/sysftp.bin", &st) == 0 && st.st_size == 4,
          "ftpd: kisa dosya uzunun uzerine yazilinca eski icerik kalmaz");
    check(ftp_fetch(c, "RETR sysftp.bin", in, sizeof(in), 1, &got) == 226 && got == 4 && !memcmp(in, "kisa", 4),
          "ftpd: EPSV ile RETR (standart istemci yolu)");
    check(ftp_cmd(c, "SIZE sysftp.bin") == 213, "ftpd: SIZE");

    int code = ftp_fetch(c, "NLST", in, sizeof(in) - 1, 1, &got);
    in[got] = '\0';
    check(code == 226 && strstr((char *)in, "sysftp.bin\r\n"), "ftpd: NLST yeni dosyayi listeler");

    /* Hata sonrası kuyrukta kalan veri bağlantısı sonraki aktarımı bozmamalı */
    check(ftp_fetch(c, "RETR yok.bin", in, sizeof(in), 1, &got) == 550, "ftpd: olmayan dosya -> 550");
    check(ftp_fetch(c, "RETR sysftp.bin", in, sizeof(in), 0, &got) == 226 && got == 4, "ftpd: 550'den sonra aktarim calisiyor");
    check(ftp_cmd(c, "RETR cfg/login.cfg") == 553 && ftp_cmd(c, "RETR ../X") == 553 && ftp_cmd(c, "STOR bin/x.elf") == 553,
          "ftpd: alt dizine erisim -> 553");
    check(ftp_cmd(c, "RETR cfg") == 550, "ftpd: dizin indirilemez -> 550");
    check(ftp_cmd(c, "SACMA") == 502 && ftp_cmd(c, "RETR") == 501, "ftpd: bilinmeyen / eksik komut");
    close(c);                                              /* QUIT yollamadan kop */

    c = dial_wait(FTP_CTRL_PORT);
    check(c >= 0 && ftp_login(c) == 230 && ftp_cmd(c, "QUIT") == 221, "ftpd: kopan istemciden sonra yeni oturum + QUIT");
    if (c >= 0) close(c);
    unlink("/disk/fat0/sysftp.bin");
}

/* ── ftp istemcisi (ftp.elf): komutlar borudan verilir ──────────────────── */

/* Programı input'u okuyacak, çıktısı g_resp'e gidecek şekilde çalıştırır. Çıkış kodu | -1000 */
static int run_piped(const char **av, const char *input) {
    int in[2], out[2], st = -1000;
    if (pipe(in) < 0) return st;
    if (pipe(out) < 0) { close(in[0]); close(in[1]); return st; }
    write_all(in[1], input, strlen(input));                /* < 4 KB: boruya sığar */
    int save_in = dup(STDIN), save_out = dup(STDOUT);
    int keep_in = in[1], keep_out = out[0];
    dup2(in[0], STDIN);
    dup2(out[1], STDOUT);
    close(in[0]);
    close(out[1]);
    close(keep_in);                                        /* girdi bitince EOF */
    int pid = spawnvp(av[0], av);
    dup2(save_in, STDIN);
    dup2(save_out, STDOUT);
    close(save_in);
    close(save_out);
    read_all(keep_out, g_resp, sizeof(g_resp));
    close(keep_out);
    if (pid < 0 || wait_pid(pid, &st) != pid) return -1000;
    return st;
}

static int same_file(const char *path, const unsigned char *want, int len) {
    static char b[FTP_LEN + 100];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    int n = read_all(fd, b, sizeof(b));
    close(fd);
    return n == len && !memcmp(b, want, len);
}

static void test_ftp_client(void) {
    static unsigned char data[FTP_LEN];
    char script[400];
    struct stat st;
    const char *av[] = { "ftp", "127.0.0.1", 0 };
    for (int i = 0; i < FTP_LEN; i++) data[i] = (unsigned char)(pattern(i) ^ 0x5A);
    static const char *const files[] = { "/disk/fat0/ftpa.bin", "/disk/fat0/ftpb.bin", "/disk/fat0/ftpc.bin" };
    for (int i = 0; i < 3; i++) unlink(files[i]);
    int fd = open(files[0], O_CREAT | O_WRONLY | O_TRUNC);
    int ok = fd >= 0 && write_all(fd, data, FTP_LEN) == FTP_LEN;
    if (fd >= 0) close(fd);
    if (!check(ok, "ftp: deneme dosyasi yazildi")) return;

    snprintf(script, sizeof(script), "user %s\npass %s\npwd\nput ftpa.bin ftpb.bin\nget ftpb.bin ftpc.bin\nls\nquit\n",
             g_user, g_password);
    int code = run_piped(av, script);
    if (!check(code == 0 && strstr(g_resp, "230 ") && strstr(g_resp, "221 "), "ftp: giris, put, get, ls, quit"))
        printf("       cikis kodu %d, son cikti: %s\n", code, g_resp);
    check(same_file(files[1], data, FTP_LEN), "ftp: put 10000 bayt eksiksiz gitti");
    check(same_file(files[2], data, FTP_LEN), "ftp: get 10000 bayt eksiksiz geldi");
    check(strstr(g_resp, "ftpb.bin") != 0, "ftp: ls yeni dosyayi gosterdi");

    snprintf(script, sizeof(script), "user %s\npass %s\nget yok.bin\n", g_user, g_password);
    code = run_piped(av, script);                          /* quit yok: girdi bitince de çıkmalı */
    check(code == 1 && strstr(g_resp, "550 ") && stat("/disk/fat0/yok.bin", &st) < 0,
          "ftp: olmayan dosyada hata, bos yerel dosya birakmaz, EOF'ta cikar");
    code = run_piped(av, "user system\npass yanlis\nls\nquit\n");
    check(code == 1 && strstr(g_resp, "530 "), "ftp: yanlis sifrede hata kodu");
    for (int i = 0; i < 3; i++) unlink(files[i]);
}

/* ── telnetd ────────────────────────────────────────────────────────────── */

/* Eşleşmeden sonra gelen baytlar bir sonraki tn_expect çağrısına kalır */
static char g_tail[4096];

static int tn_open(void) {
    g_tail[0] = '\0';
    return dial_wait(23);
}

/* needle görünene kadar okur; okunanlar (needle dahil) g_resp'te kalır.
 * 1 | 0 (zaman aşımı / bağlantı kapandı) */
static int tn_expect(int s, const char *needle, int timeout_ms) {
    strcpy(g_resp, g_tail);
    g_tail[0] = '\0';
    int n = strlen(g_resp);
    for (;;) {
        char *hit = strstr(g_resp, needle);
        if (hit) {
            hit += strlen(needle);
            strncpy(g_tail, hit, sizeof(g_tail));
            *hit = '\0';
            return 1;
        }
        struct pollfd pf = { s, POLLIN, 0 };
        if (n >= (int)sizeof(g_resp) - 1 || poll(&pf, 1, timeout_ms) <= 0) return 0;
        int r = read(s, g_resp + n, sizeof(g_resp) - 1 - n);
        if (r <= 0) return 0;
        for (int i = n; i < n + r; i++) if (!g_resp[i]) g_resp[i] = '?';     /* NUL strstr'yi durdurmasın */
        n += r;
        g_resp[n] = '\0';
    }
}

static void tn_send(int s, const char *text) { write_all(s, text, strlen(text)); }

static int tn_login(int s, const char *password) {
    char line[HESAP_PASS_MAX + 4];
    if (!tn_expect(s, "login: ", 5000)) return 0;
    snprintf(line, sizeof(line), "%s\r\n", g_user);
    tn_send(s, line);
    if (!tn_expect(s, "password: ", 5000)) return 0;
    snprintf(line, sizeof(line), "%s\r\n", password);
    tn_send(s, line);
    return tn_expect(s, "zerux:/# ", 5000);
}

static void test_telnet(void) {
    int s = tn_open();
    if (!check(s >= 0, "telnetd: init servisi baslatmis, port 23 acik")) return;
    check(tn_expect(s, "login: ", 5000) && strstr(g_resp, "\xFF\xFB\x01") && strstr(g_resp, "\xFF\xFB\x03"),
          "telnetd: secenek pazarligi (WILL ECHO, WILL SGA)");
    write_all(s, "\xFF\xFD\x63", 3);                       /* DO 99: bilinmeyen seçenek */
    check(tn_expect(s, "\xFF\xFC\x63", 5000), "telnetd: bilinmeyen secenek reddedilir (WONT)");

    int ok = 1;
    for (int i = 0; i < 3; i++) {
        tn_send(s, "system\r\n");
        if (!tn_expect(s, "password: ", 5000)) ok = 0;
        tn_send(s, "yanlis\r\n");
        if (!tn_expect(s, "Login failed", 5000)) ok = 0;
    }
    check(ok, "telnetd: yanlis parola reddedilir");
    check(!tn_expect(s, "login: ", 5000), "telnetd: 3 hatali denemede baglanti kapanir");
    close(s);

    s = tn_open();
    if (!check(s >= 0 && tn_login(s, g_password), "telnetd: hesap parolasiyla giris")) { if (s >= 0) close(s); return; }
    check(!strstr(g_resp, g_password), "telnetd: parola ekrana yansimaz");

    tn_send(s, "version\r\n");
    check(tn_expect(s, "system@zerux:/# ", 5000) && strstr(g_resp, "ZeruX"), "telnetd: kernel komutu (version)");
    tn_send(s, "ecx\x7Fho  merhaba dunya\r");             /* geri silme + yalnızca CR */
    write_all(s, "", 1);                                   /* CR NUL */
    check(tn_expect(s, "\r\nmerhaba dunya\r\n", 5000) && tn_expect(s, "zerux:/# ", 5000),
          "telnetd: satir duzenleme + program calistirma (echo)");
    tn_send(s, "cd /disk/fat0/bin\r\n");
    ok = tn_expect(s, "zerux:/disk/fat0/bin# ", 5000);
    tn_send(s, "ls\r\n");
    check(ok && tn_expect(s, "bin# ", 10000) && strstr(g_resp, "telnetd.elf"), "telnetd: cd + ls gecerli dizinde calisir");
    tn_send(s, "cd /\r\n");
    tn_expect(s, "zerux:/# ", 5000);

    tn_send(s, "systest child-stdin\r\n");
    sleep(300);
    tn_send(s, "girdi\r\n");
    check(tn_expect(s, "<GIRDI", 5000) && tn_expect(s, "zerux:/# ", 5000), "telnetd: programa girdi gonderme");

    tn_send(s, "systest child-loop\r\n");
    ok = tn_expect(s, "dongu-basladi", 5000);
    tn_send(s, "\x03");
    ok = ok && tn_expect(s, "zerux:/# ", 5000);
    tn_send(s, "systest child-loop\r\n");
    ok = ok && tn_expect(s, "dongu-basladi", 5000);
    write_all(s, "\xFF\xF4", 2);                           /* IAC IP: istemcinin "interrupt" komutu */
    check(ok && tn_expect(s, "zerux:/# ", 5000), "telnetd: Ctrl+C ve IAC IP calisan programi durdurur");

    tn_send(s, "boyle-komut-yok\r\n");
    check(tn_expect(s, "command not found", 5000) && tn_expect(s, "zerux:/# ", 5000), "telnetd: bilinmeyen komut mesaji");
    tn_send(s, "kill 1\r\n");
    check(tn_expect(s, "no such user process", 5000) && tn_expect(s, "zerux:/# ", 5000), "telnetd: kernel gorevi oldurulemez");

    int s2 = tn_open();
    ok = s2 >= 0 && tn_login(s2, g_password);
    if (s2 >= 0) {
        tn_send(s2, "systest child-loop\r\n");
        ok = ok && tn_expect(s2, "dongu-basladi", 5000);
        close(s2);                                         /* program çalışırken kop */
        g_tail[0] = '\0';
    }
    tn_send(s, "echo hala-burada\r\n");
    check(ok && tn_expect(s, "\r\nhala-burada\r\n", 5000), "telnetd: ikinci oturum koptu, birincisi etkilenmedi");
    tn_expect(s, "zerux:/# ", 5000);
    tn_send(s, "exit\r\n");
    check(tn_expect(s, "Goodbye", 5000) && !tn_expect(s, "zerux:", 3000), "telnetd: exit baglantiyi kapatir");
    close(s);
}

#ifdef __x86_64__
/* Linux programları: çağrıların kendisini linuxtest sınar (user_apps/linux/linuxtest.c) */
static int run_linux(const char **av, char *const *env) {
    int st = -999, pid = spawnve("/disk/fat0/bin/linuxtest.elf", av, env);
    return pid > 0 && wait_pid(pid, &st) == pid ? st : -999;
}

static void test_linux(void) {
    static char *const ENV[] = { "LINUXTEST=evet", "PATH=/bin", 0 };
    const char *all[] = { "linuxtest", "bir iki", "", 0 }, *code[] = { "linuxtest", "exit", 0 }, *crash[] = { "linuxtest", "abort", 0 };
    check(run_linux(all, ENV) == 0, "linux: glibc'li program basarili");
    check(run_linux(code, ENV) == 51, "linux: cikis kodu");
    check(run_linux(crash, ENV) == -11, "linux: cokerse yalnizca kendisi biter");
    long r = 39;                                     /* Linux'ta getpid */
    __asm__ volatile ("syscall" : "+a"(r) : : "rcx", "r11", "memory");
    check(r == -ENOSYS, "linux: kapi ZeruX programina kapali");
}
#endif

int main(int argc, char **argv) {
    if (argc > 1 && !strncmp(argv[1], "child-", 6)) return child_main(argv[1]);

    printf("\n=== ZeruX sistem testi ===\n");
    test_copy();
    test_malloc();
    test_bad_pointers();
    test_syscall_limits();
    test_lazy_memory();
    test_mmap();
    test_mmap_file();
    test_many_fds();
    test_pio();
    test_eventfd();
    test_fcntl();
    test_epoll();
    test_random();
    test_clock();
    test_shm();
    test_madvise();
    test_mmap_random();
    test_big_memory();
    test_files();
    test_processes();
#ifdef __x86_64__
    test_linux();
#endif
    test_pipe_child();
    test_permissions();

    {
        const char *gav[] = { "guitest", 0 };
        int gst = -1, gpid = spawnvp("guitest", gav);
        check(gpid > 0 && wait_pid(gpid, &gst) == gpid && gst == 0, "gui: guitest basarili");
        const char *zav[] = { "zuidemo", "test", 0 };
        int zst = -1, zpid = spawnvp("zuidemo", zav);
        check(zpid > 0 && wait_pid(zpid, &zst) == zpid && zst == 0, "zui: libzui testleri basarili");

        static const char *const apps[] = { "terminal", "taskmgr", "firewall", "explorer", "viewer", "play", "music", "video", "netpanel", "soundpanel", "settings", "aurora", "init", "login", "desktop", "editor", "config", "events", "service", "testall", "cc", "threadtest", "eject", "malloctest", "linuxekran" };
        /* Aurora diskin köküne yazamaz; httpd'nin de sunacağı deneme sayfasını burada hazırlarız */
        static const char PAGE[] = "<img src=autest.png><img src=\"AUTEST.png\"><img src=yok.png alt=yok>";
        copy_file("/disk/fat0/images/logo.png", "/disk/fat0/autest.png");       /* httpd yalnızca kökteki dosyaları sunar */
        int pfd = creat("/disk/fat0/autest.htm");
        if (pfd >= 0) { write(pfd, PAGE, sizeof(PAGE) - 1); close(pfd); }
        for (int i = 0; i < (int)(sizeof(apps) / sizeof(apps[0])); i++) {
            const char *av[] = { apps[i], "test", 0 };
            char what[48];
            int st = -1, pid = spawnvp(apps[i], av);
            snprintf(what, sizeof(what), "uygulama: '%s test' basarili", apps[i]);
            check(pid > 0 && wait_pid(pid, &st) == pid && st == 0, what);
        }
        unlink("/disk/fat0/autest.htm");
        unlink("/disk/fat0/autest.png");
    }

    /* Uzak bağlantı kapalı gelir; hesaba parola koyup açınca init servisi başlatır */
    int kept = remote_cfg(REMOTE_TELNET) == 1;             /* anahtarlı imaj: testi başlatan oturum telnetten olabilir, açık kalır */
    if (!kept) check(remote_cfg(REMOTE_TELNET) < 0 && !remote_running(REMOTE_TELNET) && dial(23) < 0, "uzak: telnet kendiliginden acik degil");
    if (!kept) check(!hesap_remote_ready(0) && remote_set(REMOTE_TELNET, 1, hesap_remote_ready(0)) && remote_cfg(REMOTE_TELNET) < 0, "uzak: parolali hesap yokken acilmaz");
    int remote = hesap_password(g_user, g_password) == 0 && (kept || !remote_set(REMOTE_TELNET, 1, hesap_remote_ready(1)));
    int port = dial_wait(23);
    if (port >= 0) close(port);
    check(remote && port >= 0, "uzak: acilinca telnetd basladi");

    int fd = open("/live/tasks", O_RDONLY);
    read_all(fd, g_resp, sizeof(g_resp));
    if (fd >= 0) close(fd);
    check(strstr(g_resp, "init.elf") && strstr(g_resp, "telnetd.elf"), "init: init ve telnetd islemleri calisiyor");

    test_accept_address();
    test_udp();
    test_epoll_net();
    test_nonblock_net();
    test_dns();
    test_http_client();
    test_httpd();

    if (remote) {
        test_ftpd();
        test_ftp_client();
        test_telnet();
    }
    if (!kept) {
        int left = tn_open();                              /* girişte bekleyen oturum da kapanmalı */
        remote = !remote_set(REMOTE_TELNET, 0, 0);
        for (int i = 0; i < 50 && remote_running(REMOTE_TELNET); i++) sleep(100);
        check(remote && left >= 0 && !remote_running(REMOTE_TELNET) && dial(23) < 0, "uzak: kapatinca servis ve acik oturumlar biter");
        if (left >= 0) close(left);
        unlink("/disk/fat0/cfg/uzak.cfg");
    }
    check(hesap_password(g_user, "") == 0, "uzak: sinama parolasi kaldirildi");

    printf("=== SONUC: %d/%d sistem testi basarili ===\n", g_pass, g_pass + g_fail);
    return g_fail;
}
