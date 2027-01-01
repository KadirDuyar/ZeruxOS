/* =============================================================================
 * ZeruX OS — Yerel (AF_UNIX) soket testleri
 * File: kernel/tests/selftest_unix.c
 * =============================================================================
 */
#include "unix.h"
#include "cpu.h"
#include "epoll.h"
#include "events.h"
#include "kheap.h"
#include "libc.h"
#include "pipe.h"
#include "poll.h"
#include "serial.h"
#include "task.h"
#include "timer.h"
#include "vfs.h"
#include <stdbool.h>

typedef bool (*chk_t)(bool cond, const char *what);

#define BIG    (256u * 1024)
#define DONT   UNIX_MSG_DONTWAIT
#define ABS    "\0zx-test"
#define NAME   "/tmp/zx-test"
#define LEN(s) ((uint32_t)sizeof(s) - 1)

static uint8_t g_buf[4096];
static unix_msg_t g_m;                       /* son recv()'in sonucu */

static uint8_t pat(uint32_t i) { return (uint8_t)(i * 31u + (i >> 8) * 7u + 5u); }

static int32_t send(int32_t fd, const void *p, uint32_t len, int32_t *fds, uint32_t nfds) {
    unix_iov_t v = { (void *)(uintptr_t)p, len };
    unix_msg_t m = { .iov = &v, .iovcnt = 1, .fds = fds, .nfds = nfds };
    return unix_sendmsg(fd, &m, DONT);
}

static int32_t recv(int32_t fd, uint32_t len, int32_t *fds, uint32_t cap, uint32_t flags) {
    unix_iov_t v = { g_buf, len };
    g_m = (unix_msg_t){ .iov = &v, .iovcnt = 1, .fds = fds, .nfds = cap };
    return unix_recvmsg(fd, &g_m, flags);
}

/* Sıradaki okuma tam olarak text mi? */
static bool got(int32_t fd, const char *text) {
    uint32_t n = (uint32_t)kstrlen(text);
    return recv(fd, sizeof(g_buf), NULL, 0, DONT) == (int32_t)n && !kstrncmp((const char *)g_buf, text, n);
}

static int ready(int32_t fd, short ev) { vfs_node_t *n = vfs_get_node(fd); return n->ops->poll(n, ev); }
static void shut(const int32_t p[2]) { vfs_close(p[0]); vfs_close(p[1]); }

static uint32_t open_files(void) {
    uint32_t n = 0;
    for (int32_t i = 0; i < VFS_MAX_FDS; i++) n += vfs_get_node(i) != NULL;
    return n;
}

/* Arka plandaki servisler de kısa süre dosya açabilir: inmesi için biraz tanınır */
static bool files_back(uint32_t n) {
    for (int i = 0; i < 40 && open_files() > n; i++) task_sleep_ms(50);
    return open_files() <= n;
}

/* ── Ayrı thread'ler ────────────────────────────────────────────────────── */

static volatile int g_done, g_result;

static bool run(void (*fn)(void), int32_t fd) {
    g_done = g_result = 0;
    return kthread_create_arg(fn, "t-unix", (void *)(uintptr_t)fd) != NULL;
}
static int32_t arg(void) { return (int32_t)(uintptr_t)task_get_current()->karg; }
static bool finished(void) {
    for (int i = 0; i < 300 && !g_done; i++) task_sleep_ms(10);
    return g_done;
}

/* BIG baytı değişen boylarda yazar; SEQPACKET'te her yazma bir mesajdır */
static void writer(void) {
    static uint8_t b[20000];
    int32_t fd = arg();
    uint32_t pos = 0;
    while (pos < BIG) {
        uint32_t n = 1 + pos * 7 % sizeof(b);
        if (n > BIG - pos) n = BIG - pos;
        for (uint32_t i = 0; i < n; i++) b[i] = pat(pos + i);
        if (vfs_write(fd, b, n) != (int32_t)n) break;
        pos += n;
    }
    g_result = pos == BIG;
    vfs_close(fd);
    g_done = 1;
}

static void late_write(void)  { task_sleep_ms(50); vfs_write(arg(), "gec", 3); g_done = 1; }
static void late_close(void)  { task_sleep_ms(50); vfs_close(arg()); g_done = 1; }
static void late_accept(void) { task_sleep_ms(50); g_result = unix_accept(arg(), 0); g_done = 1; }
static void blocked_send(void) {
    static uint8_t b[BIG];
    g_result = vfs_write(arg(), b, sizeof(b));
    g_done = 1;
}

/* ── Gruplar ────────────────────────────────────────────────────────────── */

static void stream(chk_t check) {
    int32_t p[2];
    if (!check(unix_socketpair(SOCK_STREAM, p) == 0, "socketpair: stream")) return;
    check(unix_type(p[0]) == SOCK_STREAM && send(p[0], "bir", 3, NULL, 0) == 3 && send(p[0], "iki", 3, NULL, 0) == 3 && got(p[1], "biriki"), "stream: mesaj siniri yok, sira korunur");
    vfs_write(p[1], "abcdef", 6);
    bool ok = recv(p[0], 2, NULL, 0, UNIX_MSG_PEEK) == 2 && g_buf[0] == 'a' && recv(p[0], 2, NULL, 0, 0) == 2 && g_buf[0] == 'a';
    check(ok && recv(p[0], 9, NULL, 0, UNIX_MSG_PEEK) == 4 && got(p[0], "cdef"), "stream: MSG_PEEK tuketmez, kalan sonraki okumada");
    check(recv(p[0], 1, NULL, 0, DONT) == -ZX_EAGAIN, "MSG_DONTWAIT: veri yoksa EAGAIN");

    unix_iov_t v[3] = { { "xy", 2 }, { NULL, 0 }, { "z", 1 } };
    unix_msg_t m = { .iov = v, .iovcnt = 3 };
    check(unix_sendmsg(p[0], &m, 0) == 3 && got(p[1], "xyz"), "parcali tampon birlesir");

    static uint8_t big[BIG];
    int32_t n = send(p[0], big, BIG, NULL, 0);
    check(n > 0 && n < (int32_t)UNIX_BUF && send(p[0], big, 1, NULL, 0) == -ZX_EAGAIN && !(ready(p[0], POLLOUT) & POLLOUT), "dolunca kismi yazar, sonra EAGAIN");
    int32_t sum = 0, r;
    while ((r = recv(p[1], sizeof(g_buf), NULL, 0, DONT)) > 0) sum += r;
    check(sum == n && ready(p[0], POLLOUT) == POLLOUT, "bosalinca yeniden yazilir");

    vfs_write(p[0], "son", 3);
    vfs_close(p[0]);
    check(got(p[1], "son") && recv(p[1], 9, NULL, 0, 0) == 0 && vfs_write(p[1], "x", 1) == -ZX_EPIPE, "karsi uc kapaninca once veri, sonra EOF; yazma EPIPE");
    vfs_close(p[1]);

    unix_socketpair(SOCK_STREAM, p);
    vfs_write(p[0], "x", 1);
    vfs_close(p[1]);
    ok = (ready(p[0], POLLIN) & (POLLERR | POLLHUP)) == (POLLERR | POLLHUP);
    check(ok && recv(p[0], 1, NULL, 0, 0) == -ZX_ECONNRESET && recv(p[0], 1, NULL, 0, 0) == 0, "okunmamis veriyle kapanma: bir kez ECONNRESET");
    vfs_close(p[0]);

    unix_socketpair(SOCK_STREAM, p);
    vfs_write(p[0], "a", 1);
    ok = unix_shutdown(p[0], 1) == 0 && vfs_write(p[0], "b", 1) == -ZX_EPIPE && got(p[1], "a") && recv(p[1], 1, NULL, 0, 0) == 0;
    check(ok && vfs_write(p[1], "c", 1) == 1 && got(p[0], "c"), "shutdown: yazma yonu kapanir, oteki calisir");
    ok = unix_shutdown(p[0], 0) == 0 && vfs_write(p[1], "d", 1) == -ZX_EPIPE && recv(p[0], 1, NULL, 0, 0) == 0;
    check(ok && unix_shutdown(p[0], 3) == -ZX_EINVAL && (ready(p[0], 0) & POLLHUP), "shutdown: okuma yonu; iki yon kapaninca HUP");
    shut(p);

    unix_cred_t c = { 0 };
    unix_socketpair(SOCK_STREAM, p);
    check(unix_peer_cred(p[0], &c) == 0 && c.pid == task_get_current()->proc->pid && !kstrcmp(c.user, task_get_current()->proc->user), "karsi ucun kimligi: islem ve kullanici");
    shut(p);
}

static void packets(chk_t check) {
    int32_t p[2];
    if (!check(unix_socketpair(SOCK_SEQPACKET, p) == 0, "socketpair: seqpacket")) return;
    vfs_write(p[0], "bir", 3);
    vfs_write(p[0], "ikinci", 6);
    vfs_write(p[0], "uc", 2);
    check(got(p[1], "bir"), "seqpacket: her okuma bir mesaj");
    bool ok = recv(p[1], 3, NULL, 0, UNIX_MSG_PEEK | UNIX_MSG_TRUNC) == 6 && (g_m.flags & UNIX_MSG_TRUNC);
    check(ok && recv(p[1], 3, NULL, 0, 0) == 3 && (g_m.flags & UNIX_MSG_TRUNC) && got(p[1], "uc") && !g_m.flags, "seqpacket: kisa tampon keser, kalani atilir, MSG_TRUNC gercek boyu verir");
    check(send(p[0], "", 0, NULL, 0) == 0 && (ready(p[1], POLLIN) & POLLIN) && recv(p[1], 9, NULL, 0, DONT) == 0 && recv(p[1], 9, NULL, 0, DONT) == -ZX_EAGAIN, "seqpacket: bos mesaj");
    static uint8_t big[UNIX_MSG_MAX + 1];
    check(send(p[0], big, UNIX_MSG_MAX + 1, NULL, 0) == -ZX_EMSGSIZE && send(p[0], big, UNIX_MSG_MAX, NULL, 0) == (int32_t)UNIX_MSG_MAX, "seqpacket: en buyuk mesaj");
    check(send(p[0], big, 8192, NULL, 0) == -ZX_EAGAIN && recv(p[1], 16, NULL, 0, UNIX_MSG_TRUNC) == (int32_t)UNIX_MSG_MAX, "seqpacket: mesaj bolunmez, sigmazsa EAGAIN");
    vfs_close(p[0]);
    check(recv(p[1], 1, NULL, 0, 0) == 0 && vfs_write(p[1], "x", 1) == -ZX_EPIPE, "seqpacket: EOF ve EPIPE");
    vfs_close(p[1]);

    int32_t a = unix_socket(SOCK_DGRAM), b = unix_socket(SOCK_DGRAM), c = unix_socket(SOCK_DGRAM);
    unix_bind(a, ABS, LEN(ABS));
    unix_bind(b, NAME, LEN(NAME));
    unix_iov_t v = { "selam", 5 };
    unix_msg_t m = { .iov = &v, .iovcnt = 1, .name_len = LEN(ABS) };
    for (uint32_t i = 0; i < LEN(ABS); i++) m.name[i] = ABS[i];
    check(unix_sendmsg(b, &m, 0) == 5 && got(a, "selam") && g_m.name_len == LEN(NAME) && !kstrncmp(g_m.name, NAME, LEN(NAME)), "dgram: ada gonderme, gonderenin adi");
    check(vfs_write(c, "x", 1) == -ZX_ENOTCONN && unix_connect(c, ABS, LEN(ABS)) == 0 && vfs_write(c, "1", 1) == 1 && vfs_write(c, "22", 2) == 2 && got(a, "1") && got(a, "22"), "dgram: connect, mesaj sinirlari");
    unix_connect(a, NAME, LEN(NAME));
    check(vfs_write(c, "x", 1) == -ZX_EPERM && unix_connect(a, NULL, 0) == 0 && vfs_write(c, "x", 1) == 1, "dgram: baskasina bagli sokete gonderilemez");
    vfs_close(a);
    check(vfs_write(c, "x", 1) == -ZX_ECONNREFUSED && vfs_write(c, "x", 1) == -ZX_ENOTCONN, "dgram: hedef kapaninca ECONNREFUSED");
    vfs_close(b);
    vfs_close(c);
}

static void names(chk_t check) {
    int32_t l = unix_socket(SOCK_STREAM), c[4], s, d = unix_socket(SOCK_DGRAM);
    char out[UNIX_NAME_MAX];
    check(unix_connect(d, NAME, LEN(NAME)) == -ZX_ENOENT && unix_connect(d, ABS, LEN(ABS)) == -ZX_ECONNREFUSED, "baglanma: ad yok");
    check(unix_listen(l, 1) == -ZX_EINVAL && unix_bind(l, "goreli", 6) == -ZX_EINVAL && unix_bind(l, NAME, 0) == -ZX_EINVAL && unix_bind(l, NAME, UNIX_NAME_MAX + 1) == -ZX_EINVAL, "gecersiz adlar reddedilir");
    check(unix_bind(l, NAME, sizeof(NAME)) == 0 && unix_bind(l, ABS, LEN(ABS)) == -ZX_EINVAL && unix_bind(d, NAME, LEN(NAME)) == -ZX_EADDRINUSE, "bind: bir kez, ad tek");
    for (int i = 0; i < 4; i++) c[i] = unix_socket(SOCK_STREAM | ZX_O_NONBLOCK);
    check(unix_connect(c[0], NAME, LEN(NAME)) == -ZX_ECONNREFUSED && unix_listen(l, 1) == 0 && unix_connect(d, NAME, LEN(NAME)) == -ZX_EPROTOTYPE, "dinlemeyene baglanilmaz, tur ayni olmali");
    check(!(ready(l, POLLIN) & POLLIN) && unix_connect(c[0], NAME, LEN(NAME)) == 0 && ready(l, POLLIN) == POLLIN && unix_connect(c[1], NAME, LEN(NAME)) == 0 && unix_connect(c[2], NAME, LEN(NAME)) == -ZX_EAGAIN, "backlog dolunca EAGAIN");
    check(unix_connect(c[0], NAME, LEN(NAME)) == -ZX_EISCONN && vfs_write(c[2], "x", 1) == -ZX_ENOTCONN, "bagli soket yeniden baglanamaz");

    vfs_write(c[0], "erken", 5);
    s = unix_accept(l, 0);
    unix_cred_t who = { 0 };
    check(s >= 0 && got(s, "erken") && vfs_write(s, "cevap", 5) == 5 && got(c[0], "cevap"), "accept: sirayla; once yazilan veri durur");
    check(unix_name(c[0], 1, out) == (int)LEN(NAME) && !kstrncmp(out, NAME, LEN(NAME)) && unix_name(s, 1, out) == 0 && unix_peer_cred(c[0], &who) == 0 && who.pid, "karsi ucun adi ve kimligi");
    vfs_close(s);

    if (check(run(late_accept, l), "accept thread'i") && unix_connect(c[2], NAME, LEN(NAME)) == 0) {
        vfs_fd_set_flags(c[3], 0);
        uint32_t t0 = timer_get_uptime_ms();
        int r = unix_connect(c[3], NAME, LEN(NAME));
        check(r == 0 && timer_get_uptime_ms() - t0 >= 30 && finished() && g_result >= 0, "dolu kuyrukta bekleyen connect accept ile uyanir");
        if (g_result >= 0) vfs_close(g_result);
    }
    vfs_close(l);
    check(recv(c[3], 1, NULL, 0, 0) == -ZX_ECONNRESET && unix_bind(d, NAME, LEN(NAME)) == 0, "dinleyen kapaninca bekleyenler kopar, ad bosalir");
    check(unix_unlink(NAME) == 0 && unix_unlink(NAME) == -ZX_ENOENT && unix_unlink("/yok") == -ZX_ENOENT, "unlink adi bosaltir");
    l = unix_socket(SOCK_SEQPACKET | ZX_O_NONBLOCK);
    check(unix_bind(l, ABS, LEN(ABS)) == 0 && unix_listen(l, 5) == 0 && unix_accept(l, 0) == -ZX_EAGAIN && unix_accept(d, 0) == -ZX_EINVAL && unix_listen(d, 1) == -ZX_EOPNOTSUPP, "soyut ad; bos kuyrukta accept EAGAIN");
    vfs_close(l);
    vfs_close(d);
    for (int i = 0; i < 4; i++) vfs_close(c[i]);
    check(unix_shutdown(-1, 0) == -ZX_EBADF && unix_sendmsg(VFS_MAX_FDS, &g_m, 0) == -ZX_EBADF && unix_socket(9) == -ZX_EINVAL, "gecersiz fd ve tur");
}

static void polling(chk_t check) {
    int32_t p[2], ep = epoll_open();
    struct zx_epoll_event e;
    unix_socketpair(SOCK_STREAM, p);
    vfs_node_t *n = vfs_get_node(ep);
    uint32_t fl = irq_save();
    bool ok = epoll_ctl(n, ZX_EPOLL_CTL_ADD, 1, p[0], ZX_EPOLLIN | ZX_EPOLLET, 7) == 0 && epoll_collect(n, &e, 1) == 0;
    vfs_write(p[1], "a", 1);
    ok = ok && epoll_collect(n, &e, 1) == 1 && e.events == ZX_EPOLLIN && e.data == 7 && epoll_collect(n, &e, 1) == 0;
    vfs_write(p[1], "b", 1);
    check(ok && epoll_collect(n, &e, 1) == 1 && epoll_collect(n, &e, 1) == 0, "epoll: kenar tetikleme her yeni veride");

    static uint8_t big[UNIX_BUF];
    epoll_ctl(n, ZX_EPOLL_CTL_MOD, 1, p[0], ZX_EPOLLOUT | ZX_EPOLLET, 7);
    ok = epoll_collect(n, &e, 1) == 1 && send(p[0], big, sizeof(big), NULL, 0) > 0 && epoll_collect(n, &e, 1) == 0;
    while (recv(p[1], sizeof(g_buf), NULL, 0, DONT) > 0) { }
    check(ok && epoll_collect(n, &e, 1) == 1 && e.events == ZX_EPOLLOUT, "epoll: yer acilinca yazilabilir");

    epoll_ctl(n, ZX_EPOLL_CTL_MOD, 1, p[0], ZX_EPOLLIN | ZX_EPOLLRDHUP, 7);
    while (recv(p[0], sizeof(g_buf), NULL, 0, DONT) > 0) { }
    ok = epoll_collect(n, &e, 1) == 0 && unix_shutdown(p[1], 1) == 0 && epoll_collect(n, &e, 1) == 1 && e.events == (ZX_EPOLLIN | ZX_EPOLLRDHUP);
    vfs_close(p[1]);
    check(ok && epoll_collect(n, &e, 1) == 1 && (e.events & ZX_EPOLLHUP), "epoll: yarim kapanma RDHUP, kapanma HUP");
    irq_restore(fl);
    vfs_close(p[0]);
    vfs_close(ep);

    unix_socketpair(SOCK_STREAM, p);
    uint32_t t0 = timer_get_uptime_ms();
    if (check(run(late_write, p[1]), "yazan thread")) {
        fl = irq_save();
        while (!(ready(p[0], POLLIN) & POLLIN) && timer_get_uptime_ms() - t0 < 1000) poll_wait(1000);
        irq_restore(fl);
        uint32_t ms = timer_get_uptime_ms() - t0;
        check(ms >= 40 && ms <= 90 && finished() && got(p[0], "gec"), "poll: veri gelince hemen uyanir");
    }
    shut(p);
}

static void passing(chk_t check) {
    int32_t p[2], q[2], r, w, in[4];
    uint32_t files = open_files();
    unix_socketpair(SOCK_STREAM, p);
    pipe_create(&r, &w);
    check(send(p[0], "fd", 2, &w, 1) == 2, "acik dosya gonderildi");
    vfs_close(w);
    check(recv(p[1], 9, in, 4, 0) == 2 && g_m.nfds == 1 && vfs_write(in[0], "boru", 4) == 4 && vfs_read(r, g_buf, 9) == 4 && g_buf[0] == 'b', "gonderen kapatsa da gelen dosya calisir");
    vfs_close(in[0]);
    check(vfs_read(r, g_buf, 9) == 0, "son kopya kapaninca boru EOF verir");

    vfs_write(p[0], "1", 1);
    send(p[0], "2", 1, &r, 1);
    vfs_write(p[0], "3", 1);
    bool ok = recv(p[1], 9, in, 4, UNIX_MSG_PEEK) == 2 && g_m.nfds == 1 && vfs_fd_refs(r) == 3;
    vfs_close(in[0]);
    ok = ok && recv(p[1], 9, in, 4, 0) == 2 && g_m.nfds == 1 && vfs_fd_refs(r) == 2;
    vfs_close(in[0]);
    check(ok && got(p[1], "3") && !g_m.nfds, "stream: dosya kendi verisiyle gelir, PEEK kopya verir");

    int32_t two[2] = { r, r }, bad[2] = { r, -1 };
    send(p[0], "x", 1, two, 2);
    ok = recv(p[1], 9, in, 1, 0) == 1 && g_m.nfds == 1 && g_m.flags == UNIX_MSG_CTRUNC && vfs_fd_refs(r) == 2;
    vfs_close(in[0]);
    send(p[0], "x", 1, two, 2);
    check(ok && vfs_read(p[1], g_buf, 9) == 1 && vfs_fd_refs(r) == 1, "sigmayan dosyalar kapatilir: MSG_CTRUNC");
    static int32_t many[UNIX_MSG_FDS + 1];
    for (uint32_t i = 0; i <= UNIX_MSG_FDS; i++) many[i] = r;
    check(send(p[0], "x", 1, bad, 2) == -ZX_EBADF && send(p[0], "x", 1, many, UNIX_MSG_FDS + 1) == -ZX_EINVAL && vfs_fd_refs(r) == 1, "gecersiz dosya: hicbiri gitmez");
    send(p[0], "x", 1, many, UNIX_MSG_FDS);
    ok = vfs_fd_refs(r) == UNIX_MSG_FDS + 1;
    vfs_close(p[1]);
    check(ok && vfs_fd_refs(r) == 1, "okunmamis mesaj atilinca dosyalari birakilir");
    vfs_close(p[0]);
    vfs_close(r);
    check(files_back(files), "acik dosya kalmadi");

    for (int i = 0; i < 50; i++) {
        unix_socketpair(SOCK_SEQPACKET, p);          /* kendi icinde ve birbirinde duran soketler */
        unix_socketpair(SOCK_STREAM, q);
        send(p[0], "a", 1, p, 2);
        send(p[0], "b", 1, q, 2);
        send(q[1], "c", 1, p, 2);
        shut(p);
        shut(q);
    }
    int32_t l = unix_socket(SOCK_STREAM), c = unix_socket(SOCK_STREAM);
    unix_bind(l, ABS, LEN(ABS));
    unix_listen(l, 1);
    unix_connect(c, ABS, LEN(ABS));
    send(c, "l", 1, &l, 1);                          /* dinleyen, kabul edilmemis baglantinin icinde */
    vfs_close(l);
    ok = recv(c, 1, NULL, 0, DONT) == -ZX_EAGAIN;
    vfs_close(c);
    vfs_close(unix_socket(SOCK_STREAM));
    if (!check(ok && files_back(files), "halka: kendi icinde duran soketler toplanir")) serial_printf("       %d dosya fazla\n", (int)(open_files() - files));

    unix_socketpair(SOCK_STREAM, p);
    unix_socketpair(SOCK_STREAM, q);
    vfs_write(q[0], "sag", 3);
    send(p[0], "x", 1, &q[1], 1);
    vfs_close(q[1]);
    vfs_close(unix_socket(SOCK_STREAM));
    check(recv(p[1], 1, in, 1, 0) == 1 && g_m.nfds == 1 && got(in[0], "sag"), "halka arayan, yoldaki saglam sokete dokunmaz");
    vfs_close(in[0]);
    vfs_close(q[0]);
    shut(p);

    /* Her soket bir oncekini tasir: kapatma ic ice girseydi yigin tasardi */
    int32_t prev = unix_socket(SOCK_STREAM);
    for (int i = 0; i < 600 && unix_socketpair(SOCK_STREAM, p) == 0; i++) {
        send(p[0], "z", 1, &prev, 1);
        vfs_close(p[0]);
        vfs_close(prev);
        prev = p[1];
    }
    ok = open_files() >= files + 600;
    vfs_close(prev);
    check(ok && files_back(files), "600 halkali zincir tek kapatmayla cozulur");
}

static void threads(chk_t check) {
    for (int k = 0; k < 2; k++) {
        int32_t p[2], n;
        uint32_t pos = 0, msg = 0;
        bool ok = true;
        static uint8_t b[20000];
        unix_socketpair(k ? SOCK_SEQPACKET : SOCK_STREAM, p);
        if (!run(writer, p[0])) { shut(p); check(false, "yazan thread"); return; }
        while ((n = vfs_read(p[1], b, sizeof(b))) > 0) {
            if (k && n != (int32_t)(1 + pos * 7 % sizeof(b)) && pos + (uint32_t)n != BIG) ok = false;
            for (int32_t i = 0; i < n; i++) if (b[i] != pat(pos + (uint32_t)i)) ok = false;
            pos += (uint32_t)n;
            if (++msg % 4 == 0) task_sleep_ms(1);
        }
        check(ok && n == 0 && pos == BIG && finished() && g_result, k ? "iki thread: seqpacket mesajlari tam ve sirali" : "iki thread: stream 256 KB sirali ve eksiksiz");
        vfs_close(p[1]);
    }
    int32_t p[2];
    unix_socketpair(SOCK_STREAM, p);
    run(late_close, p[1]);
    check(vfs_read(p[0], g_buf, 1) == 0 && finished(), "okurken bekleyen, karsi uc kapaninca uyanir");
    vfs_close(p[0]);

    unix_socketpair(SOCK_STREAM, p);
    run(blocked_send, p[0]);
    task_sleep_ms(50);
    bool waits = !g_done;
    vfs_close(p[1]);
    check(waits && finished() && g_result > 0 && g_result < (int)BIG, "yazarken bekleyen, karsi uc kapaninca uyanir");
    vfs_close(p[0]);

    unix_socketpair(SOCK_STREAM, p);
    vfs_write(p[1], "on ", 3);
    run(late_write, p[1]);
    check(recv(p[0], 6, NULL, 0, UNIX_MSG_WAITALL) == 6 && !kstrncmp((char *)g_buf, "on gec", 6) && finished(), "MSG_WAITALL tampon dolana dek bekler");
    shut(p);
}

static void limits(chk_t check) {
    static uint8_t big[65536];
    static int32_t fds[2 * 80];
    task_t *t = task_get_current();
    uint32_t fl = irq_save(), sum = 0;
    int n = 0;
    int32_t r = 0;
    char old[ZX_USER_MAX];
    for (int i = 0; i < ZX_USER_MAX; i++) old[i] = t->proc->user[i];
    kstrcpy(t->proc->user, "t-ali");
    t->is_user = 1;
    while (n < 80 && r != -ZX_ENOMEM && unix_socketpair(SOCK_STREAM, &fds[2 * n]) == 0) {
        while ((r = send(fds[2 * n], big, sizeof(big), NULL, 0)) > 0) sum += (uint32_t)r;
        n++;
    }
    t->is_user = 0;
    for (int i = 0; i < ZX_USER_MAX; i++) t->proc->user[i] = old[i];
    int32_t p[2];
    bool sys = unix_socketpair(SOCK_STREAM, p) == 0 && send(p[0], big, sizeof(big), NULL, 0) > 0;
    shut(p);
    while (n > 0) shut(&fds[2 * --n]);
    irq_restore(fl);
    if (!check(r == -ZX_ENOMEM && sum > 7u * 1024 * 1024 && sum <= 8u * 1024 * 1024 && sys, "bir kullanicinin bekleyen verisi sinirli, sistemin yeri kalir"))
        serial_printf("       %u bayt, son %d\n", sum, r);

    uint32_t files = open_files(), used = 0;
    bool ok = true;
    for (int i = 0; i < 1001; i++) {                 /* ilk tur olcuye girmez */
        int32_t q[2], l = unix_socket(SOCK_STREAM), c = unix_socket(SOCK_STREAM), a = -1;
        ok = ok && unix_bind(l, ABS, LEN(ABS)) == 0 && unix_listen(l, 4) == 0 && unix_connect(c, ABS, LEN(ABS)) == 0 && (a = unix_accept(l, 0)) >= 0;
        ok = ok && unix_socketpair(SOCK_SEQPACKET, q) == 0 && send(c, "x", 1, q, 2) == 1 && send(q[0], "y", 1, &c, 1) == 1;
        if (!ok) break;
        shut(q);
        vfs_close(c);
        vfs_close(a);
        vfs_close(l);
        if (!i) used = kheap_get_used_size();
    }
    for (int i = 0; i < 40 && kheap_get_used_size() > used; i++) task_sleep_ms(50);
    if (!check(ok && files_back(files) && kheap_get_used_size() <= used, "1000 kez ac kapa: bellek ve dosya sizmaz"))
        serial_printf("       %d dosya, %d bayt fazla\n", (int)(open_files() - files), (int)(kheap_get_used_size() - used));
}

void selftest_unix(chk_t check) {
    stream(check);
    packets(check);
    names(check);
    polling(check);
    passing(check);
    threads(check);
    limits(check);
}
