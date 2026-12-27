/* =============================================================================
 * init — ZeruX servis yöneticisi (kullanıcı alanı)
 * =============================================================================
 * Kernel açılışın sonunda /disk/fat0/bin/init.elf'i başlatır. init,
 * /disk/fat0/cfg/services.cfg dosyasındaki servisleri çalıştırır ve izler:
 * bir servis biterse yeniden başlatma politikasına göre tekrar başlatır.
 * (Windows'taki Servis Denetim Yöneticisi + Unix init fikri.)
 *
 * services.cfg biçimi — satır başına bir servis, '#' ile başlayan satırlar yorum:
 *
 *     # ad      politika  program                    argümanlar
 *     telnetd   always    /disk/fat0/bin/telnetd.elf 23
 *     httpd     never     /disk/fat0/bin/httpd.elf   80
 *
 *   politika:  always   bittiğinde yeniden başlat (çok sık çöküyorsa bekletilir)
 *              once     bir kez çalıştır, bitince bırak
 *              never    tanımlı ama başlatılmaz (devre dışı)
 *
 * Dosya yoksa init varsayılan bir dosya oluşturur.
 * =============================================================================
 */
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"
#include "apptest.h"
#include "sysinfo.h"
#include "zwin.h"

#define CFG_DIR   "/disk/fat0/cfg"
#define CFG_FILE  "/disk/fat0/cfg/services.cfg"
#define MAX_SVC   16
#define MAX_ARGS  8

enum { POL_ALWAYS, POL_ONCE, POL_NEVER };

typedef struct {
    char  name[16];
    char  path[96];
    char  argbuf[160];
    const char *argv[MAX_ARGS + 2];
    int   policy;
    int   pid;              /* 0 = çalışmıyor */
    int   restarts;         /* son penceredeki yeniden başlatma sayısı */
    int   window_start;     /* GetTickCount benzeri: init döngü sayacı (saniye) */
} service_t;

static service_t g_svc[MAX_SVC];
static int g_nsvc = 0;
static int g_uptime_s = 0;

#define LOGIN_ELF "/disk/fat0/bin/giris.elf"
#define DESKTOP_LINE "desktop   always    " LOGIN_ELF
static const char DEFAULT_CFG[] =
    "# ZeruX servis tanimlari (init tarafindan okunur)\n"
    "# ad      politika  program                    argumanlar\n"
    "# politika: always (bitince yeniden baslat) | once | never (devre disi)\n"
    "# telnetd: tek uzaktan yonetim yolu; kullanici/parola cfg/login.cfg dosyasinda\n"
    "# httpd:   yalnizca web dosyalari (yonetim yok);  ftpd: login.cfg ile giris\n"
    "# desktop: giris ekrani ve masaustu (satir silinse de baslar; kapatmak icin never)\n"
    "# ses:     acilis sesi (istemiyorsaniz never)\n"
    DESKTOP_LINE "\n"
    "ses       once      /disk/fat0/bin/ses.elf acilis\n"
    "telnetd   always    /disk/fat0/bin/telnetd.elf 23\n"
    "httpd     never     /disk/fat0/bin/httpd.elf   80\n"
    "ftpd      never     /disk/fat0/bin/ftpd.elf\n";

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

static void ensure_default_cfg(void) {
    int fd = open(CFG_FILE, O_RDONLY);
    if (fd >= 0) { close(fd); return; }
    mkdir(CFG_DIR);
    fd = open(CFG_FILE, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) { printf("[init] cannot create %s: %s\n", CFG_FILE, strerror(errno)); return; }
    write(fd, DEFAULT_CFG, sizeof(DEFAULT_CFG) - 1);
    close(fd);
    printf("[init] created default %s\n", CFG_FILE);
}

/* Satırı boşluklara göre böler; dönüş: kelime sayısı */
static int split(char *line, char **words, int max) {
    int n = 0;
    char *p = line;
    while (*p && n < max) {
        while (is_space(*p)) p++;
        if (!*p) break;
        words[n++] = p;
        while (*p && !is_space(*p)) p++;
        if (*p) *p++ = '\0';
    }
    return n;
}

static void parse_line(char *line) {
    while (is_space(*line)) line++;
    if (!*line || *line == '#') return;
    if (g_nsvc >= MAX_SVC) return;

    char *w[3 + MAX_ARGS];
    int n = split(line, w, 3 + MAX_ARGS);
    if (n < 3) { printf("[init] ignoring malformed line (need: name policy program)\n"); return; }

    service_t *s = &g_svc[g_nsvc];
    memset(s, 0, sizeof(*s));
    strncpy(s->name, w[0], sizeof(s->name));
    /* Eski services.cfg masaüstünü doğrudan başlatır: giriş ekranı ve parola atlanmasın */
    strncpy(s->path, strcasecmp(w[2], "/disk/fat0/bin/desktop.elf") ? w[2] : LOGIN_ELF, sizeof(s->path));
    if (!strcmp(w[1], "always"))     s->policy = POL_ALWAYS;
    else if (!strcmp(w[1], "once"))  s->policy = POL_ONCE;
    else if (!strcmp(w[1], "never")) s->policy = POL_NEVER;
    else { printf("[init] %s: unknown policy '%s'\n", s->name, w[1]); return; }

    /* argv[0] = servis adı, ardından argümanlar (argbuf içine kopyalanır) */
    int o = 0, a = 0;
    s->argv[a++] = s->name;
    for (int i = 3; i < n && a < MAX_ARGS + 1; i++) {
        int l = strlen(w[i]);
        if (o + l + 1 > (int)sizeof(s->argbuf)) break;
        memcpy(s->argbuf + o, w[i], l + 1);
        s->argv[a++] = s->argbuf + o;
        o += l + 1;
    }
    s->argv[a] = 0;
    g_nsvc++;
}

static void load_config(void) {
    static char buf[4096];
    int fd = open(CFG_FILE, O_RDONLY);
    if (fd < 0) { printf("[init] no %s\n", CFG_FILE); return; }
    int n = 0, r;
    while (n < (int)sizeof(buf) - 1 && (r = read(fd, buf + n, sizeof(buf) - 1 - n)) > 0) n += r;
    close(fd);
    buf[n] = '\0';

    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        parse_line(line);
        line = nl ? nl + 1 : 0;
    }
}

static void start_service(service_t *s) {
    int pid = spawn(s->path, s->argv);
    if (pid < 0) {
        printf("[init] %s: cannot start %s: %s (retry in 10 s)\n", s->name, s->path, strerror(errno));
        s->pid = 0;
        s->window_start = g_uptime_s + 10;   /* her saniye denemeyi önle */
        return;
    }
    s->pid = pid;
    printf("[init] %s started (pid %d)\n", s->name, pid);
}

static service_t *find_by_pid(int pid) {
    for (int i = 0; i < g_nsvc; i++) if (g_svc[i].pid == pid) return &g_svc[i];
    return 0;
}

/* /live/tasks metninde bizden önce başlamış, yaşayan bir init var mı? */
static int older_init(const char *tasks, int self) {
    for (const char *p = strstr(tasks, "PID: "); p; p = strstr(p + 1, "PID: ")) {
        char line[128], *name, *end;
        strncpy(line, p, sizeof(line) - 1);
        line[sizeof(line) - 1] = '\0';
        if ((end = strchr(line, '\n'))) *end = '\0';
        name = strstr(line, "Name: ");
        if (!name || strstr(line, "ZOMBIE") || atoi(line + 5) >= self) continue;
        name += 6;
        if ((end = strchr(name, ' '))) *end = '\0';
        if (!strcasecmp(name, "init.elf")) return atoi(line + 5);
    }
    return 0;
}

static int self_test(void) {
    static const char T[] = "[PCB] PID: 0  Name: idle  State: READY\n[PCB] PID: 5  Name: init.elf  State: SLEEPING\n"
                            "[PCB] PID: 9  Name: init.elf  State: RUNNING\n";
    app_check(older_init(T, 9) == 5 && older_init(T, 5) == 0, "init: ikinci servis yoneticisi birinciyi goruyor");
    app_check(older_init("[PCB] PID: 5  Name: init.elf  State: ZOMBIE\n[PCB] PID: 6  Name: x  State: READY\n", 9) == 0 &&
              older_init("", 9) == 0, "init: bitmis init engel degil");
    char old[] = "desktop always /disk/fat0/bin/desktop.elf", now[] = DESKTOP_LINE;
    parse_line(old);
    parse_line(now);
    app_check(g_nsvc == 2 && !strcmp(g_svc[0].path, LOGIN_ELF) && !strcmp(g_svc[1].path, LOGIN_ELF) && g_svc[0].policy == POL_ALWAYS,
              "init: eski services.cfg giris ekranini atlamaz");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();

    /* Tek servis yöneticisi: ikincisi aynı servisleri başlatıp portlar için çekişirdi */
    static char tasks[4200];
    int fd = open("/live/tasks", O_RDONLY), n = 0, r;
    while (fd >= 0 && n < (int)sizeof(tasks) - 1 && (r = read(fd, tasks + n, sizeof(tasks) - 1 - n)) > 0) n += r;
    if (fd >= 0) close(fd);
    int other = older_init(tasks, getpid());
    if (other) { printf("[init] already running (pid %d)\n", other); return 1; }

    printf("[init] ZeruX service manager (pid %d)\n", getpid());
    ensure_default_cfg();
    load_config();
    sound_load();                                                              /* açılış sesinden önce */

    /* Masaüstünü bilmeyen eski services.cfg ekranı boş bırakmasın */
    int listed = 0;
    struct zx_screen_info scr;
    for (int i = 0; i < g_nsvc; i++) if (!strcmp(g_svc[i].name, "desktop")) listed = 1;
    if (!listed) { char line[] = DESKTOP_LINE; parse_line(line); }
    if (zwin_get_screen(&scr) < 0)                                             /* grafik ekran yok */
        for (int i = 0; i < g_nsvc; i++) if (!strcmp(g_svc[i].name, "desktop")) g_svc[i].policy = POL_NEVER;

    int active = 0;
    for (int i = 0; i < g_nsvc; i++) {
        if (g_svc[i].policy == POL_NEVER) continue;
        start_service(&g_svc[i]);
        if (g_svc[i].pid) active++;
    }
    printf("[init] %d service(s) running; config: %s\n", active, CFG_FILE);

    for (;;) {
        int status = 0;
        int pid = wait_nohang(-1, &status);
        if (pid > 0) {
            service_t *s = find_by_pid(pid);
            if (!s) continue;                       /* servis olmayan bir çocuk */
            s->pid = 0;
            printf("[init] %s exited (status %d)\n", s->name, status);
            if (s->policy == POL_ALWAYS) {
                /* Çökme döngüsü koruması: 60 sn içinde 5'ten fazla ise 30 sn bekle */
                if (g_uptime_s - s->window_start > 60) { s->window_start = g_uptime_s; s->restarts = 0; }
                if (++s->restarts > 5) {
                    printf("[init] %s restarting too often; pausing 30 s\n", s->name);
                    s->window_start = g_uptime_s + 30;
                    s->restarts = 0;
                    continue;
                }
                start_service(s);
            }
            continue;
        }

        /* Bekletilen (çökme döngüsündeki) servisleri zamanı gelince başlat */
        for (int i = 0; i < g_nsvc; i++) {
            service_t *s = &g_svc[i];
            if (s->policy == POL_ALWAYS && s->pid == 0 && g_uptime_s >= s->window_start) {
                start_service(s);
            }
        }
        sleep(1000);
        g_uptime_s++;
    }
}
