/* =============================================================================
 * testall — bütün testleri çalışan makinede koşar, çıktının tamamını diske yazar
 * =============================================================================
 *   testall            /disk/fat0/var/log/test.log (önceki koşu: test-old.log)
 *   testall test       denetim (systest çağırır)
 *
 * Seri portu olmayan gerçek donanım içindir. Dosyaya programların çıktısı ile kernel logu birlikte gider;
 * makine yarıda kilitlense de son saniyeye kadarki satırlar diskte kalır (flushd saniyede bir yazar).
 * Ekrana yalnızca aşamalar ve kalan testler basılır. Çıkış kodu = kalan test sayısı.
 */
#include "apptest.h"
#include "hesap.h"
#include "kctl.h"
#include "lang.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"
#include <poll.h>
#include <sys/stat.h>

#define LOG     "/disk/fat0/var/log/test.log"
#define LOG_OLD "/disk/fat0/var/log/test-old.log"
#define SCRATCH "/disk/fat0/var/testall.tmp"
#define SILENCE_MS 600000                /* bu kadar süre hiç satır gelmezse aşama takılmıştır (yavaş USB bellekte tek test dakikalar sürebilir) */
#define LINE_MAX  256
#define FAILS_MAX 64

typedef struct { char text[LINE_MAX]; int n; } line_t;

static int    g_log = -1, g_klog = -1, g_pass, g_fail, g_skip, g_lost, g_nfails;
static line_t g_kernel, g_program;
static char   g_fails[FAILS_MAX][LINE_MAX], g_buf[16384], g_kernel_end[LINE_MAX];

/* Satırlar bellekte toplanır, saniyede bir tek parça yazılır: yavaş bir USB bellek sürekli meşgul kalırsa disk testleri sıra bulamaz */
static char g_out[65536];
static int  g_out_len, g_out_ms;

static void log_flush(int force) {
    if (g_log < 0 || !g_out_len || (!force && uptime_ms() - g_out_ms < 1000)) return;
    write(g_log, g_out, g_out_len);
    g_out_len = 0;
    g_out_ms = uptime_ms();                                          /* yazma bittikten sonra bir saniye ara */
}

static void log_text(const char *s, int n) {
    if (g_log < 0) return;
    if (n > (int)sizeof(g_out) - g_out_len) log_flush(1);
    memcpy(g_out + g_out_len, s, n);
    g_out_len += n;
}

static void log_line(const char *s) {
    log_text(s, (int)strlen(s));
    log_text("\n", 1);
    if (!strncmp(s, "[PASS]", 6)) g_pass++;
    else if (!strncmp(s, "[SKIP]", 6)) g_skip++;
    else if (!strncmp(s, "[FAIL]", 6)) {
        g_fail++;
        if (g_nfails < FAILS_MAX) strcpy(g_fails[g_nfails++], s);
        if (g_log >= 0) printf("  %s\n", s);
    } else if (!strncmp(s, "=== SONUC:", 10) && strstr(s, "kernel testi")) strcpy(g_kernel_end, s);
}

/* Parça parça gelen metni satırlara böler. '\0': kernel logunun okunamadan silinen baytı */
static void feed(line_t *l, const char *s, int n) {
    for (int i = 0; i < n; i++) {
        if (!s[i]) {
            int from = i;
            while (i + 1 < n && !s[i + 1]) i++;
            g_lost += i + 1 - from;
            log_line("[NOT ] burada kernel logunun bir parcasi okunamadan silindi");
            continue;
        }
        if (s[i] == '\r') continue;
        if (s[i] != '\n') l->text[l->n++] = s[i];
        if (s[i] != '\n' && l->n < LINE_MAX - 1) continue;
        l->text[l->n] = '\0';
        l->n = 0;
        log_line(l->text);
    }
}

static void result(int ok, const char *what) {
    char s[LINE_MAX];
    snprintf(s, sizeof(s), "[%s] %s", ok ? "PASS" : "FAIL", what);
    log_line(s);
}

static void skip(const char *what) {
    char s[LINE_MAX];
    snprintf(s, sizeof(s), "[SKIP] %s", what);
    log_line(s);
    printf("  %s\n", s);
}

/* Yeni kernel satırları; okunan bayt */
static int kernel_lines(void) {
    int all = 0, n;
    while (g_klog >= 0 && (n = read(g_klog, g_buf, sizeof(g_buf))) > 0) { feed(&g_kernel, g_buf, n); all += n; }
    log_flush(0);
    return all;
}

/* Araya giren kopya: testall'un açık dosyaları çocuğa geçmesin (açık dosya sınırını ölçen testler var) */
static int exec_clean(char **argv) {
    for (int fd = 3; fd < ZX_OPEN_MAX; fd++) close(fd);
    execvp(argv[0], (const char **)argv);
    return 127;
}

/* Programı koşar, çıktısını ve kernel logunu dosyaya aktarır. Çıkış kodu; -1000: başlamadı, -1001: takıldı */
static int run(const char *const *av, int silence) {
    int p[2], st = -1001;
    if (pipe(p) < 0) return -1000;
    int out = dup(STDOUT), err = dup(STDERR);
    dup2(p[1], STDOUT);
    dup2(p[1], STDERR);
    const char *full[8] = { "testall", "--exec" };
    for (int i = 0; i < 5 && av[i]; i++) full[i + 2] = av[i];
    int pid = spawnvp("testall", full);
    dup2(out, STDOUT);
    dup2(err, STDERR);
    close(out);
    close(err);
    close(p[1]);
    int last = uptime_ms(), over = pid <= 0;
    while (!over) {
        /* Önce "bitti mi", sonra okuma: son satırlar kaçmaz. Servisler boruyu açık tutabilir, sonu beklenmez */
        over = wait_nohang(pid, &st) != 0;
        struct pollfd f = { p[0], POLLIN, 0 };
        int n;
        while (poll(&f, 1, over ? 0 : 50) > 0 && (f.revents & POLLIN) && (n = read(p[0], g_buf, sizeof(g_buf))) > 0) {
            feed(&g_program, g_buf, n);
            last = uptime_ms();
            kernel_lines();
        }
        if (!over && (f.revents & POLLHUP)) sleep(20);
        kernel_lines();
        if (!over && uptime_ms() - last > silence) {
            kill_pid(pid);
            wait_pid(pid, &st);
            st = -1001;
            over = 1;
        }
    }
    close(p[0]);
    if (g_program.n) feed(&g_program, "\n", 1);
    kernel_lines();
    return pid <= 0 ? -1000 : st;
}

/* ── Aşamalar ───────────────────────────────────────────────────────────── */

static void stage_info(void) {
    static const char *const cmds[] = { "version", "date", "meminfo", "lspci", "lsblk", "lsusb", "mount", "ifconfig", "ps", "sound all", "dmesg boot" };
    for (int i = 0; i < (int)(sizeof(cmds) / sizeof(cmds[0])); i++) {
        log_text("--- ", 4);
        log_line(cmds[i]);
        int n = kctl(cmds[i], g_buf, sizeof(g_buf));
        if (n > 0) log_text(g_buf, n);
        if (n <= 0) { snprintf(g_buf, sizeof(g_buf), "bilgi: '%s' yanit verdi", cmds[i]); result(0, g_buf); }
    }
    log_text("\n", 1);
}

static void stage_disk(void) {
    enum { CHUNK = 16384, CHUNKS = 256 };                            /* 4 MB */
    int fd = open(SCRATCH, O_CREAT | O_RDWR | O_TRUNC), ok = fd >= 0, t = uptime_ms(), wr, rd;
    for (int c = 0; c < CHUNKS && ok; c++) {
        for (int i = 0; i < CHUNK; i++) g_buf[i] = (char)(i * 31 + c * 7 + (i >> 8));
        ok = write(fd, g_buf, CHUNK) == CHUNK;
    }
    if (fd >= 0) ok = close(fd) == 0 && ok;
    wr = uptime_ms() - t;
    t = uptime_ms();
    fd = open(SCRATCH, O_RDONLY);
    for (int c = 0; c < CHUNKS && ok; c++) {
        ok = read(fd, g_buf, CHUNK) == CHUNK;
        for (int i = 0; i < CHUNK && ok; i++) ok = g_buf[i] == (char)(i * 31 + c * 7 + (i >> 8));
    }
    if (fd >= 0) close(fd);
    rd = uptime_ms() - t;
    unlink(SCRATCH);
    result(ok, "donanim: diske 4 MB yazildi, ayni okundu");
    snprintf(g_buf, sizeof(g_buf), "       yazma %d KB/sn, okuma %d KB/sn", 4096 * 1000 / (wr + 1), 4096 * 1000 / (rd + 1));
    log_line(g_buf);
}

static void stage_net(void) {
    net_info_t v;
    char cmd[40];
    uint32_t addr;
    if (net_info(&v) < 0 || !v.nic[0] || !v.link) { skip("donanim: ag karti ya da kablo yok"); return; }
    if (!v.up || !v.gateway[0]) { result(0, "donanim: kablo takili ama adres alinamadi"); return; }
    snprintf(cmd, sizeof(cmd), "ping %s 4", v.gateway);
    int n = kctl(cmd, g_buf, sizeof(g_buf));
    if (n > 0) log_text(g_buf, n);
    result(n > 0 && strstr(g_buf, "4 received") != 0, "donanim: ag gecidi dort ping'e de yanit verdi");
    if (net_resolve("example.com", &addr) == 0) result(1, "donanim: internetteki ad cozuldu");
    else skip("donanim: ad cozulemedi (internet yoksa olagan)");
}

static void stage_sound(void) {
    sound_info_t v;
    if (sound_info(&v) < 0 || !v.ready) { skip("donanim: ses karti yok ya da calismiyor"); return; }
    const char *av[] = { "play", "startup", 0 };
    int st = -1, pid = spawnvp("play", av);
    sleep(700);
    int n = kctl("sound all", g_buf, sizeof(g_buf));                 /* tam çalarken: sessizliğin nedeni burada görünür */
    log_line("--- sound all (acilis sesi calarken)");
    if (n > 0) log_text(g_buf, n);
    result(pid > 0 && wait_pid(pid, &st) == pid && st == 0, "donanim: acilis sesi calindi (duyuldu mu, kullanici bilir)");
}

/* Hız satırı günlüğe düşer: "needs 20, can do N frames per second" */
static void stage_video(void) {
    static const char FILM[] = "/disk/fat0/users/system/videos/zerux.avi";
    const char *av[] = { "video", "speed", FILM, 0 };
    struct stat st;
    if (stat(FILM, &st) < 0) { skip("donanim: tanitim videosu yok"); return; }
    result(run(av, 60000) == 0, "donanim: tanitim videosunun butun kareleri acildi");
}

static void stage_hardware(void) {
    stage_disk();
    kernel_lines();
    stage_net();
    kernel_lines();
    stage_sound();
    kernel_lines();
    stage_video();
}

static void stage_kernel(void) {
    g_kernel_end[0] = '\0';
    if (kctl("selftest", g_buf, sizeof(g_buf)) < 0) { result(0, "kernel testi baslatilamadi"); return; }
    int last = uptime_ms();
    while (!g_kernel_end[0] && uptime_ms() - last < SILENCE_MS) {
        if (kernel_lines()) last = uptime_ms();
        sleep(20);
    }
    if (!g_kernel_end[0]) result(0, "kernel testi yarida kaldi");
}

static void program(const char *name) {
    const char *av[] = { name, 0 };
    int before = g_fail, st = run(av, SILENCE_MS);
    if (st == 0 || (st > 0 && g_fail > before)) return;              /* kalan testler zaten sayıldı */
    snprintf(g_buf, sizeof(g_buf), "%s: %s (%d)", name, st == -1000 ? "baslamadi" : st == -1001 ? "takildi" : "yarida bitti", st);
    result(0, g_buf);
}

static void stage_abi(void) { program("abitest"); }

/* systest system'in parolasını, uzak bağlantı ve konsol ayarlarını değiştirip siler: yalnızca yeni kurulumda koşar */
static void stage_system(void) {
    hesap_t list[HESAP_MAX];
    struct { const char *path; } cfg[] = { { "/disk/fat0/cfg/uzak.cfg" }, { "/disk/fat0/cfg/console.cfg" } };
    int own = hesap_list(list, HESAP_MAX) > 1 || hesap_has_password(HESAP_SYSTEM);
    for (int i = 0; i < 2; i++) {
        int fd = open(cfg[i].path, O_RDONLY);
        if (fd >= 0) { own = 1; close(fd); }
    }
    if (own) { skip("sistem testi: bu diskte hesap ya da uzak baglanti ayari var, bozulmasin diye kosulmadi (yeni yazilmis imajda deneyin)"); return; }
    program("systest");
}

static void stage_stress(void) {
    int bad = 0;
    for (int i = 1; i <= 4; i++) {
        char seed[8];
        snprintf(seed, sizeof(seed), "%d", i * 17);
        const char *av[] = { "stress", seed, "4000", 0 };
        if (run(av, 4000) == -1000) bad++;                           /* takılması ve ölmesi olağan: çağrıları rastgele */
    }
    result(!bad && kctl("version", g_buf, sizeof(g_buf)) > 0, "zorlama: 16000 rastgele sistem cagrisi, kernel ayakta");
}

static const struct { const char *name; void (*fn)(void); } g_stages[] = {
    { "System information", stage_info }, { "Hardware", stage_hardware }, { "Kernel", stage_kernel }, { "System calls", stage_abi },
    { "Programs and network", stage_system }, { "Random system calls", stage_stress },
};
#define STAGES ((int)(sizeof(g_stages) / sizeof(g_stages[0])))

static const char *stage_name(int i) {
    const char *const names[] = { tr("System information"), tr("Hardware"), tr("Kernel"), tr("System calls"), tr("Programs and network"), tr("Random system calls") };
    return names[i];
}

/* ── Test ───────────────────────────────────────────────────────────────── */

static int self_test(void) {
    line_t l = { .n = 0 };
    char all[4096];
    feed(&l, "[PASS] a\r\n[FA", 13);
    feed(&l, "IL] b\n\0\0[SKIP] c\nyarim", 22);
    app_check(g_pass == 1 && g_fail == 1 && g_skip == 1 && g_lost == 2 && g_nfails == 1 && !strcmp(g_fails[0], "[FAIL] b") && l.n == 5,
              "testall: satirlar bolunse de sayilir");
    int fd = open("/live/klog", O_RDONLY), n, len = 0, st = -1;
    while (fd >= 0 && read(fd, all, sizeof(all)) > 0) { }
    const char *av[] = { "whoami", 0 };
    int out = dup(STDOUT), null = open("/wire/null", O_WRONLY), pid;
    dup2(null, STDOUT);
    pid = spawnvp("whoami", av);
    dup2(out, STDOUT);
    close(out);
    close(null);
    wait_pid(pid, &st);
    while (len < (int)sizeof(all) - 1 && (n = read(fd, all + len, sizeof(all) - 1 - len)) > 0) len += n;
    all[len] = '\0';
    if (fd >= 0) close(fd);
    app_check(st == 0 && (int)strlen(all) == len && strstr(all, "whoami"), "testall: /live/klog yalnizca yeni satirlari verir");
    return g_apptest_fail;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (argc > 2 && !strcmp(argv[1], "--exec")) return exec_clean(argv + 2);
    char me[ZX_USER_MAX];
    if (sec_user(me, sizeof(me)) < 0 || strcmp(me, HESAP_SYSTEM)) { printf(tr("testall: only system can run this (sudo testall)\n")); return 1; }

    mkdir("/disk/fat0/var");                                         /* ilk açılışta henüz yok; varsa hata verir, önemsiz */
    mkdir("/disk/fat0/var/log");
    unlink(LOG_OLD);
    rename(LOG, LOG_OLD);
    g_log = open(LOG, O_CREAT | O_WRONLY | O_TRUNC);
    if (g_log < 0) { printf("testall: %s: %s\n", LOG, strerror(errno)); return 1; }
    memset(g_buf, 1, sizeof(g_buf));                                 /* bellek ölçen testler sürerken yeni sayfa istemesin */
    memset(g_fails, 0, sizeof(g_fails));
    memset(g_out, 1, sizeof(g_out));
    g_klog = open("/live/klog", O_RDONLY);
    while (g_klog >= 0 && read(g_klog, g_buf, sizeof(g_buf)) > 0) { }        /* açılışın satırları "dmesg boot" ile gelir */

    printf(tr("Running every test; this takes a few minutes. Do not use the computer meanwhile, windows will open and close.\n"));
    int start = uptime_ms();
    for (int i = 0; i < STAGES; i++) {
        int pass = g_pass, fail = g_fail, t = uptime_ms();
        printf("[%d/%d] %s...\n", i + 1, STAGES, stage_name(i));
        snprintf(g_buf, sizeof(g_buf), "\n##### %d/%d %s (%d ms)", i + 1, STAGES, g_stages[i].name, t);
        log_line(g_buf);
        log_flush(1);
        sleep(1100);                                                 /* aşamanın adı diske insin: kilitlenirse nerede olduğu görünür */
        g_stages[i].fn();
        kernel_lines();
        snprintf(g_buf, sizeof(g_buf), "##### %s: %d gecti, %d kaldi, %d sn", g_stages[i].name, g_pass - pass, g_fail - fail, (uptime_ms() - t) / 1000);
        log_line(g_buf);
        printf(tr("      %d passed, %d failed, %d s\n"), g_pass - pass, g_fail - fail, (uptime_ms() - t) / 1000);
    }

    log_line("\n##### Kalanlar");
    for (int i = 0; i < g_nfails; i++) { log_text(g_fails[i], (int)strlen(g_fails[i])); log_text("\n", 1); }
    if (g_lost) { snprintf(g_buf, sizeof(g_buf), "Kernel logunun %d bayti okunamadan silindi", g_lost); log_line(g_buf); }
    snprintf(g_buf, sizeof(g_buf), "=== TESTALL BITTI: %d gecti, %d kaldi, %d atlandi, %d sn ===", g_pass, g_fail, g_skip, (uptime_ms() - start) / 1000);
    log_line(g_buf);
    log_flush(1);
    close(g_log);
    sleep(2200);                                                     /* geciktirilen yazma insin: makine hemen kapatılabilir */
    printf(tr("\nDone: %d passed, %d failed, %d skipped. Saved: %s\n"), g_pass, g_fail, g_skip, LOG);
    return g_fail > 100 ? 100 : g_fail;
}
