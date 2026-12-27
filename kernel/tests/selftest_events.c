/* =============================================================================
 * ZeruX OS — Olay kanalı testleri
 * File: kernel/tests/selftest_events.c
 * =============================================================================
 */
#include "events.h"
#include "cpu.h"
#include "libc.h"
#include "pipe.h"
#include "poll.h"
#include "task.h"
#include "timer.h"
#include "vfs.h"
#include <stdbool.h>

typedef bool (*chk_t)(bool cond, const char *what);

static bool has(const char *text, const char *word) {
    size_t n = kstrlen(word);
    for (; *text; text++) if (!kstrncmp(text, word, n)) return true;
    return false;
}

static int32_t g_wfd;
static void late_event(void) { task_sleep_ms(50); kevent("test", "gec", NULL); }
static void late_pipe(void)  { task_sleep_ms(50); vfs_write(g_wfd, "x", 1); }

/* fn 50 ms sonra bir şey yapar; fd hazır olana dek geçen süre, 1000: olmadı */
static uint32_t ready_after(void (*fn)(void), int32_t fd) {
    vfs_node_t *n = vfs_get_node(fd);
    uint32_t t0 = timer_get_uptime_ms();
    if (!kthread_create(fn, "t-olay")) return 1000;
    uint32_t fl = irq_save();
    while (!n->ops->poll(n, POLLIN) && timer_get_uptime_ms() - t0 < 1000) poll_wait(1000);
    irq_restore(fl);
    return timer_get_uptime_ms() - t0;
}

void selftest_events(chk_t check) {
    static char buf[2048];
    int32_t fd = event_open(0), n;
    vfs_node_t *node = vfs_get_node(fd);
    if (!check(fd >= 0 && node, "kanal acildi")) return;

    while (node->ops->poll(node, POLLIN)) vfs_read(fd, buf, sizeof(buf));
    kevent("test", "bir", "ayrinti");
    kevent_num("test", "iki", "sayi", 42);
    check(node->ops->poll(node, POLLIN) == POLLIN, "olay gelince okunabilir");
    n = vfs_read(fd, buf, sizeof(buf) - 1);
    buf[n > 0 ? n : 0] = '\0';
    check(n > 0 && buf[n - 1] == '\n' && has(buf, " test bir ayrinti\n") && has(buf, " test iki sayi 42\n"), "satirlar sirali ve tam");
    check(vfs_read(fd, buf, EVENT_LINE - 1) < 0, "kucuk tampon reddedilir");

    static char big[300];
    for (uint32_t i = 0; i < sizeof(big) - 1; i++) big[i] = i % 7 ? 'a' : '\n';
    kevent("test", "uzun", big);
    n = vfs_read(fd, buf, sizeof(buf));
    int lines = 0;
    for (int32_t i = 0; i < n; i++) lines += buf[i] == '\n';
    check(n > 0 && n <= (int32_t)EVENT_LINE && lines == 1, "uzun ve satir sonlu ayrinti tek satira kirpilir");

    for (int i = 0; i < EVENT_RING + 10; i++) kevent("test", "sel", NULL);
    n = vfs_read(fd, buf, sizeof(buf) - 1);
    buf[n > 0 ? n : 0] = '\0';
    check(has(buf, "event lost 1"), "geride kalan dinleyici kac olay kacirdigini ogrenir");
    while (node->ops->poll(node, POLLIN)) vfs_read(fd, buf, sizeof(buf));

    uint32_t ms = ready_after(late_event, fd);
    check(ms >= 40 && ms <= 90, "bekleyen, olay gelince hemen uyanir");
    vfs_close(fd);

    int32_t r;
    if (check(pipe_create(&r, &g_wfd) == 0, "pipe")) {
        ms = ready_after(late_pipe, r);
        check(ms >= 40 && ms <= 90, "poll: pipe'a yazinca hemen uyanir");
        vfs_close(r);
        vfs_close(g_wfd);
    }

    int32_t more[EVENT_SUBS + 1];
    int k = 0;
    while (k <= EVENT_SUBS && (more[k] = event_open(1)) >= 0) k++;
    check(k > 0 && k <= EVENT_SUBS, "dinleyici sayisi sinirli");
    while (k > 0) vfs_close(more[--k]);
    fd = event_open(1);
    check(fd >= 0, "kapaninca yeri bosalir");
    if (fd >= 0) vfs_close(fd);
}
