/* =============================================================================
 * ZeruX OS — Dayaniklilik (hata enjeksiyonu) ve verim olcumu
 * File: kernel/tests/faultinject.c
 * =============================================================================
 * cfg/boot.cfg icinde "inject=N" varsa acilistan sonra tek bir senaryo calisir.
 * Her senaryo kernel'e bilerek bir hata yaptirir; ardindan suclu olmayan
 * gorevlerin, zamanlayicinin ve heap'in saglam kaldigi denetlenir.
 * Hepsini kosmak icin: make test-fault
 * =============================================================================
 */
#include "selftest.h"
#include "boot_cfg.h"
#include "cpu.h"
#include "ports.h"
#include "irq.h"
#include "kheap.h"
#include "pmm.h"
#include "pipe.h"
#include "vfs.h"
#include "sync.h"
#include "task.h"
#include "timer.h"
#include "serial.h"
#include "elf.h"
#include <stddef.h>

#define BAD_ADDR 0xDEAD0000u

static volatile uint32_t g_beat, g_victim_stop, g_spin, g_spin_stop, g_after;
static int g_scenario;

static int child(void (*fn)(void), const char *name, void *arg) {
    uint32_t fl = irq_save();
    task_t *t = kthread_create_arg(fn, name, arg);
    int pid = -1;
    if (t) { t->parent_pid = task_get_current()->pid; pid = (int)t->pid; }
    irq_restore(fl);
    return pid;
}

static int reap(int pid, int32_t *st, uint32_t ms) {
    uint32_t t0 = timer_get_uptime_ms();
    while (task_wait(pid, st, 1) != pid) {
        if (timer_get_uptime_ms() - t0 > ms) return 0;
        task_sleep_ms(10);
    }
    return 1;
}

static void victim(void) { while (!g_victim_stop) { g_beat++; task_sleep_ms(10); } }
static void quick(void) { }

/* ── Hatali davranislar ─────────────────────────────────────────────────── */
static void bad_null(void) {
    volatile uint32_t *p = NULL;
    __asm__ volatile ("" : "+r"(p));
    p[2] = 0x12345678u;
    g_after = 1;                                   /* buraya gelindiyse yakalanmadi */
}

__attribute__((noinline, used)) static int scratch_code(int a) {
    __asm__ volatile (".rept 64\n nop\n .endr");
    return a + 1;
}
static void bad_code(void) {
    volatile uint8_t *p = (volatile uint8_t *)scratch_code;
    p[8] = 0x90;                                   /* kernel koduna yazma */
    g_after = 1;
}

__attribute__((noinline)) static uint32_t deep(uint32_t n) {
    volatile uint8_t pad[256];
    for (int i = 0; i < 256; i++) pad[i] = (uint8_t)n;
    if (n == 0) return pad[3];
    return deep(n - 1) + pad[n & 255];
}
static void bad_stack(void) { g_spin = deep(4000); g_after = 1; }

static volatile uint32_t g_irq_hits;
static void bad_irq(registers_t *r) {
    (void)r;
    if (++g_irq_hits == 5) *(volatile uint32_t *)BAD_ADDR = 1;
    outb(0x70, 0x0C); (void)inb(0x71);
}
static void rtc_irq_on(irq_handler_t handler) {
    irq_install_handler(8, handler);
    uint32_t fl = irq_save();
    outb(0x70, 0x8B); uint8_t b = inb(0x71);
    outb(0x70, 0x8B); outb(0x71, b | 0x40);
    outb(0x70, 0x0C); (void)inb(0x71);
    irq_restore(fl);
}

static void rtc_fault(void) { rtc_irq_on(bad_irq); }

/* Kilitlenme: yalnızca ikinci çekirdekteki bekçi kurtarabilir */
static void bad_irq_loop(registers_t *r) { (void)r; for (;;) cpu_relax(); }
static void rtc_lockup(void) { rtc_irq_on(bad_irq_loop); }
static void bad_lockup(void) { cpu_cli(); for (;;) cpu_relax(); }

static void bad_env(void) { task_get_current()->proc->env_block = (char *)BAD_ADDR; }

static vfs_node_ops_t g_bad_ops;
static void bad_nested(void) {
    vfs_node_t *n = kzalloc(sizeof(*n));
    g_bad_ops.close = (void *)BAD_ADDR;
    n->flags = VFS_PIPE;
    n->ops = &g_bad_ops;
    task_get_current()->proc->fds[0] = vfs_alloc_fd(n, 0);
    *(volatile uint32_t *)BAD_ADDR = 1;            /* ilk hata; temizlik sirasinda ikincisi gelir */
}

static void oom_heap(void) {
    void **list = NULL, *p;
    uint32_t n = 0;
    for (uint32_t sz = 65536; sz >= 64; sz /= 4)
        while ((p = kmalloc(sz)) != NULL) { *(void **)p = list; list = p; n++; }
    int pid = child(quick, "oom", NULL);            /* basarisiz olmali, cokmemeli */
    task_sleep_ms(300);
    while (list) { void **nx = *list; kfree(list); list = nx; }
    serial_printf("INJECT not: heap dolu iken gorev=%d, %u blok geri verildi\n", pid, n);
}

static void oom_frames(void) {
    void **list = NULL, **p;
    uint32_t n = 0;
    while ((p = pmm_alloc_block()) != NULL) { *p = list; list = p; n++; }
    int32_t fd = vfs_open("/disk/fat0/bin/hello.elf", 0);
    if (fd >= 0) vfs_close(fd);
    int pid = child(quick, "oomf", NULL);
    task_sleep_ms(300);
    while (list) { void **nx = *list; pmm_free_block(list); list = nx; }
    int32_t st;
    if (pid > 0) reap(pid, &st, 2000);
    serial_printf("INJECT not: %u sayfa tuketilip geri verildi\n", n);
}

/* ── Verim ──────────────────────────────────────────────────────────────── */
static void spinner(void) { while (!g_spin_stop) g_spin++; }

static void pong_sem(void) {
    zx_kernel_object_t **o = task_get_current()->karg;
    for (int i = 0; i < 100; i++) { k_sem_wait(o[0], WAIT_FOREVER); k_sem_release(o[1], 1, NULL); }
}
static int32_t g_p[4];
static void pong_pipe(void) {
    char c;
    for (int i = 0; i < 100; i++) { if (vfs_read(g_p[0], &c, 1) != 1) break; vfs_write(g_p[3], &c, 1); }
}
#define STREAM (1024u * 1024u)
static void stream_tx(void) {
    static uint8_t b[4096];
    for (uint32_t n = 0; n < STREAM; n += sizeof(b)) vfs_write(g_p[1], b, sizeof(b));
}

static void perf(const char *tag) {
    int32_t st;
    int hog = 0;
    if (tag[0] == 'Y') { g_spin_stop = 0; hog = child(spinner, "hog", NULL); }
    zx_kernel_object_t *o[2] = { k_sem_create(0, 0), k_sem_create(0, 0) };
    int k = child(pong_sem, "pong", o);
    uint32_t t0 = timer_get_uptime_ms();
    for (int i = 0; i < 100; i++) { k_sem_release(o[0], 1, NULL); k_sem_wait(o[1], WAIT_FOREVER); }
    serial_printf("VERIM %s semafor 100 gidis-donus: %u ms\n", tag, timer_get_uptime_ms() - t0);
    reap(k, &st, 9000);
    zx_obj_deref(o[0]);
    zx_obj_deref(o[1]);

    pipe_create(&g_p[0], &g_p[1]); pipe_create(&g_p[2], &g_p[3]);
    k = child(pong_pipe, "pongp", NULL);
    char c = 1;
    t0 = timer_get_uptime_ms();
    for (int i = 0; i < 100; i++) { vfs_write(g_p[1], &c, 1); vfs_read(g_p[2], &c, 1); }
    serial_printf("VERIM %s pipe 100 gidis-donus: %u ms\n", tag, timer_get_uptime_ms() - t0);
    reap(k, &st, 9000);

    static uint8_t rb[4096];
    k = child(stream_tx, "tx", NULL);
    t0 = timer_get_uptime_ms();
    for (uint32_t n = 0; n < STREAM; ) { int32_t r = vfs_read(g_p[0], rb, sizeof(rb)); if (r <= 0) break; n += (uint32_t)r; }
    serial_printf("VERIM %s pipe 1 MB: %u ms\n", tag, timer_get_uptime_ms() - t0);
    reap(k, &st, 9000);
    for (int i = 0; i < 4; i++) vfs_close(g_p[i]);

    t0 = timer_get_uptime_ms();
    for (int i = 0; i < 50; i++) { k = child(quick, "q", NULL); if (k > 0) task_wait(k, &st, 0); }
    serial_printf("VERIM %s 50 gorev olustur+bekle: %u ms\n", tag, timer_get_uptime_ms() - t0);
    if (hog) { g_spin_stop = 1; reap(hog, &st, 9000); }
}

static int run_stress(const char *seed, const char *count) {
    const char *av[] = { "stress", seed, count, NULL };
    return elf_spawn("/disk/fat0/bin/stress.elf", av, NULL, 0);
}

static void perf_io(void) {
    int32_t st, r;
    static uint8_t b[16384];
    uint32_t n = 0, t0 = timer_get_uptime_ms();
    for (int k = 0; k < 5; k++) {
        int32_t fd = vfs_open("/disk/fat0/images/wallpaper.png", 0);
        while (fd >= 0 && (r = vfs_read(fd, b, sizeof(b))) > 0) n += (uint32_t)r;
        if (fd >= 0) vfs_close(fd);
    }
    uint32_t ms = timer_get_uptime_ms() - t0;
    serial_printf("VERIM dosya okuma: %u KB, %u ms (%u KB/sn)\n", n / 1024, ms, ms ? n / ms : 0);
    t0 = timer_get_uptime_ms();
    for (int i = 0; i < 20; i++) { int p = run_stress("1", "0"); if (p > 0) task_wait(p, &st, 0); }
    serial_printf("VERIM 20 kullanici islemi baslat+bekle: %u ms\n", timer_get_uptime_ms() - t0);
}

/* Rastgele sistem cagrilari: takilan islem oldurulur (bu da sinanmis olur) */
static void fuzz(void) {
    int32_t st;
    int done = 0, killed = 0, faulted = 0, nostart = 0;
    task_sleep_ms(5000);          /* telnetd soketini acsin: kalici bellegi buyume sayilmasin */
    uint32_t used = kheap_get_used_size();
    for (int i = 1; i <= 60; i++) {
        char s[4] = { (char)('0' + i / 10), (char)('0' + i % 10), 0, 0 };
        int p = run_stress(s, "4000");
        if (p < 0) { nostart++; continue; }
        if (reap(p, &st, 2500)) { if (st == 0) done++; else faulted++; continue; }
        task_kill(p);
        if (reap(p, &st, 3000)) killed++;
    }
    task_sleep_ms(1000);
    serial_printf("FUZZ 60 tohum: bitti=%d beklerken-olduruldu=%d hata-ile-sonlandi=%d baslamadi=%d heap artisi=%d bayt\n",
                  done, killed, faulted, nostart, (int)(kheap_get_used_size() - used));
}

static void perf_all(void) {
    int32_t st;
    g_spin = 0; g_spin_stop = 0;
    int k = child(spinner, "spin", NULL);
    task_sleep_ms(3000);
    g_spin_stop = 1;
    serial_printf("VERIM CPU yogun is (3 sn): %u bin tur\n", g_spin / 1000);
    reap(k, &st, 9000);
    perf("BOS");
    perf("YUKLU");
    perf_io();
}

/* Kurtarma noktası olmayan kritik görev: tek sonucu panik */
static void bad_critical(void) {
    task_get_current()->critical = 1;
    *(volatile int *)0xDEAD0000 = 1;
}

static void inject_main(void) {
    static const struct { const char *name; void (*fn)(void); int thread; } S[] = {
        { "", NULL, 0 },
        { "NULL isaretciye yazma", bad_null, 1 },
        { "kernel koduna yazma", bad_code, 1 },
        { "kernel yigini tasmasi", bad_stack, 1 },
        { "kesme isleyicisinde hata", rtc_fault, 0 },
        { "PID 1 (reaper) icinde hata", bad_env, 1 },
        { "temizlik sirasinda ikinci hata", bad_nested, 1 },
        { "kernel heap'i dolu", oom_heap, 0 },
        { "fiziksel bellek dolu", oom_frames, 0 },
        { "", NULL, 0 }, { "", NULL, 0 },           /* 9 ve 10: verim, rastgele çağrı */
        { "kesmeler kapali sonsuz dongu", bad_lockup, 1 },
        { "kesme isleyicisi takildi", rtc_lockup, 0 },
        { "panik ekrani", bad_critical, 1 },        /* make test-ekran */
    };
    task_sleep_ms(1500);
    if (g_scenario == 9) { perf_all(); serial_printf("INJECT 9 BITTI\n"); outb(0xF4, 0); return; }
    if (g_scenario == 10) { fuzz(); serial_printf("INJECT 10 BITTI\n"); outb(0xF4, 0); return; }
    if (g_scenario < 1 || g_scenario > 13) return;
    int32_t st = 0;
    int v = child(victim, "sucsuz", NULL);
    task_sleep_ms(100);
    serial_printf("\nINJECT %d BASLA: %s\n", g_scenario, S[g_scenario].name);
    if (!S[g_scenario].thread) S[g_scenario].fn();
    else if (g_scenario == 5) kthread_create(S[5].fn, "suclu");      /* PID 1 toplasin */
    else {
        int b = child(S[g_scenario].fn, "suclu", NULL);
        reap(b, &st, 15000);
    }
    task_sleep_ms(2000);
    uint32_t b0 = g_beat;
    task_sleep_ms(1000);
    int alive = g_beat - b0 >= 20;
    int32_t s2 = -1;
    int q = child(quick, "yeni", NULL);
    int spawn_ok = q > 0 && reap(q, &s2, 2000) && s2 == 0;
    kthread_create(quick, "yetim");
    task_sleep_ms(400);                              /* PID 1 hala topluyor mu */
    int orphan = 0;
    uint32_t fl = irq_save();
    task_t *h = task_get_list_head(), *t = h;
    do { if (t->state == TASK_STATE_ZOMBIE && t->parent_pid == 1) orphan++; t = t->next; } while (t != h);
    irq_restore(fl);
    void *m = kmalloc(5000);
    kfree(m);
    int caught = !g_after;
    serial_printf("INJECT %d SONUC: %s | hata yakalandi=%s sucsuz=%s yeni gorev=%s heap=%s zombi=%d\n", g_scenario,
                  (caught && alive && spawn_ok && m && !orphan) ? "SAGLAM" : "ZARAR", caught ? "evet" : "HAYIR",
                  alive ? "yasiyor" : "OLDU", spawn_ok ? "evet" : "HAYIR", m ? "evet" : "HAYIR", orphan);
    g_victim_stop = 1;
    reap(v, &st, 2000);
    outb(0xF4, 0);
}

void faultinject_start(void) {
    g_scenario = boot_cfg_int("inject", 0);
    if (g_scenario) kthread_create(inject_main, "inject");
}
