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
 *     telnetd   always    after=net  /disk/fat0/bin/telnetd.elf 23
 *     httpd     never     /disk/fat0/bin/httpd.elf   80
 *
 *   politika:  always   bittiğinde yeniden başlat (çok sık çöküyorsa bekletilir)
 *              once     bir kez çalıştır, bitince bırak
 *              never    tanımlı ama başlatılmaz (devre dışı)
 *
 *   after=a,b  (isteğe bağlı) önce bunlar hazır olsun. "net": ağ adresi alındı;
 *              servis adı: always ise çalışıyor, once ise başarıyla bitmiş.
 *
 * Çalışırken yönetim bin/servis.c iledir. Komutlar olay kanalından gelir: kanala yazmak
 * ZX_CAP_CONTROL ister, bu yüzden init ayrıca yetki denetlemez.
 *     istek:  app service-request <kimlik> <komut> [ad]
 *     yanıt:  app service-reply <kimlik> <metin>      son satır: "= 0" ya da "= 1" (hata)
 *     duyuru: app servis <ad> basladi | durdu | hata
 *
 * Uzak bağlantı (cfg/uzak.cfg: TELNET=0|1, FTP=0|1) telnetd ve ftpd satırlarının politikasından
 * önce gelir; dosya saniyede bir okunur, elle değiştirmek de yeter.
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
#include "poll.h"

#define CFG_DIR   "/disk/fat0/cfg"
#define CFG_FILE  "/disk/fat0/cfg/services.cfg"
#define MAX_SVC   16
#define MAX_ARGS  8

enum { POL_ALWAYS, POL_ONCE, POL_NEVER };

#define BACKOFF_MAX 60      /* sn: sürekli çöken servisin en uzun beklemesi */

typedef struct {
    char  name[16];
    char  after[48];        /* "net,sound" ya da boş */
    char  path[96];
    char  argbuf[160];
    const char *argv[MAX_ARGS + 2];
    int   policy;
    int   pid;              /* 0 = çalışmıyor */
    int   wanted;           /* çalışması isteniyor (politika ya da "service start") */
    int   done;             /* once: başarıyla bitti */
    int   again;            /* durunca yeniden başlat ("service restart") */
    int   failures;         /* art arda kısa süren çalışma */
    int   started;          /* sn */
    int   not_before;       /* sn: bundan önce başlatma */
    int   listed;           /* yenileme sırasında: dosyada hâlâ var */
} service_t;

static service_t g_svc[MAX_SVC];
static int g_nsvc = 0;
static int g_events = -1;            /* olay kanalı; açılamazsa -1 ve komut alınmaz */
static int g_net_up;
static int g_headless;               /* grafik ekran yok: masaüstü başlatılmaz */
static int g_remote[REMOTE_COUNT] = { -1, -1 };      /* uzak.cfg'nin uygulanan değerleri */

static int now_s(void) { return uptime_ms() / 1000; }

#define LOGIN_ELF "/disk/fat0/bin/login.elf"
#define DESKTOP_LINE "desktop   always    " LOGIN_ELF
#define TELNETD_LINE "telnetd   never     after=net /disk/fat0/bin/telnetd.elf 23"
#define FTPD_LINE    "ftpd      never     after=net /disk/fat0/bin/ftpd.elf"
static const char DEFAULT_CFG[] =
    "# ZeruX service definitions (read by init)\n"
    "# name    policy    program                    arguments\n"
    "# policy: always (restart when it ends) | once | never (disabled)\n"
    "# after=net: start once the network has an address (after=NAME: once that service is ready)\n"
    "# to manage them while running, in a terminal: service\n"
    "# telnetd, ftpd: turned on in Settings > Remote access (cfg/uzak.cfg); accounts with a password can sign in\n"
    "# httpd:   web files only (no management)\n"
    "# desktop: sign-in screen and desktop (starts even if this line is deleted; use never to turn it off)\n"
    "# sound:   startup sound (use never to turn it off)\n"
    DESKTOP_LINE "\n"
    "sound     once      /disk/fat0/bin/play.elf startup\n"
    TELNETD_LINE "\n"
    "httpd     never     /disk/fat0/bin/httpd.elf   80\n"
    FTPD_LINE "\n";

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

static service_t *find_by_name(const char *name) {
    for (int i = 0; i < g_nsvc; i++) if (!strcmp(g_svc[i].name, name)) return &g_svc[i];
    return 0;
}

static void parse_line(char *line) {
    while (is_space(*line)) line++;
    if (!*line || *line == '#') return;

    char *w[4 + MAX_ARGS];
    int n = split(line, w, 4 + MAX_ARGS), p = 2;
    const char *after = "";
    if (n > p && !strncmp(w[p], "after=", 6)) after = w[p++] + 6;
    if (n <= p) { printf("[init] ignoring malformed line (need: name policy program)\n"); return; }

    int policy;
    if (!strcmp(w[1], "always"))     policy = POL_ALWAYS;
    else if (!strcmp(w[1], "once"))  policy = POL_ONCE;
    else if (!strcmp(w[1], "never")) policy = POL_NEVER;
    else { printf("[init] %s: unknown policy '%s'\n", w[0], w[1]); return; }
    if (g_headless && !strcmp(w[0], "desktop")) policy = POL_NEVER;
    if (strlen(w[0]) >= (int)sizeof(g_svc[0].name) || strlen(after) >= (int)sizeof(g_svc[0].after)) {
        printf("[init] %s: name or after= too long\n", w[0]);
        return;
    }

    /* Aynı adlı servis güncellenir: çalışan süreç ve sayaçları korunur */
    service_t *s = find_by_name(w[0]);
    if (!s) {
        if (g_nsvc >= MAX_SVC) { printf("[init] too many services, ignoring %s\n", w[0]); return; }
        s = &g_svc[g_nsvc++];
        memset(s, 0, sizeof(*s));
        strcpy(s->name, w[0]);
        s->policy = -1;
    }
    if (s->policy != policy) { s->wanted = policy != POL_NEVER; s->done = 0; }
    s->policy = policy;
    s->listed = 1;
    strcpy(s->after, after);
    /* Eski services.cfg masaüstünü doğrudan başlatır: giriş ekranı ve parola atlanmasın */
    strncpy(s->path, strcasecmp(w[p], "/disk/fat0/bin/desktop.elf") && strcasecmp(w[p], "/disk/fat0/bin/giris.elf") ? w[p] : LOGIN_ELF, sizeof(s->path) - 1);

    /* argv[0] = servis adı, ardından argümanlar (argbuf içine kopyalanır) */
    int o = 0, a = 0;
    s->argv[a++] = s->name;
    for (int i = p + 1; i < n && a < MAX_ARGS + 1; i++) {
        int l = strlen(w[i]);
        if (o + l + 1 > (int)sizeof(s->argbuf)) break;
        memcpy(s->argbuf + o, w[i], l + 1);
        s->argv[a++] = s->argbuf + o;
        o += l + 1;
    }
    s->argv[a] = 0;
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

/* ── Olay kanalı ────────────────────────────────────────────────────────── */

static void announce(const char *name, const char *what) {
    char line[64];
    int n = snprintf(line, sizeof(line), "service %s %s", name, what);
    if (g_events >= 0) write(g_events, line, n);
}

static void reply(const char *id, const char *text) {
    char line[80];
    int n = snprintf(line, sizeof(line), "service-reply %s %s", id, text);
    if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
    if (g_events >= 0) write(g_events, line, n);
}

/* ── Bağımlılık ─────────────────────────────────────────────────────────── */

/* "a,b" listesindeki sıradaki ad; 0: bitti */
static int next_name(const char **list, char out[16]) {
    const char *p = *list;
    int n = 0;
    while (*p == ',') p++;
    while (*p && *p != ',') { if (n < 15) out[n++] = *p; p++; }
    out[n] = '\0';
    *list = p;
    return n > 0;
}

static int is_ready(const char *name) {
    if (!strcmp(name, "net")) return g_net_up;
    const service_t *d = find_by_name(name);
    if (!d) return 1;                              /* check_deps() açılışta uyardı; sistemi kilitleme */
    return d->policy == POL_ONCE ? d->done : d->pid > 0;
}

/* Beklenen ilk ad out'a yazılır; 0: beklenen yok */
static int waiting_for(const service_t *s, char out[16]) {
    const char *l = s->after;
    while (next_name(&l, out)) if (!is_ready(out)) return 1;
    return 0;
}

static int depends_on(const service_t *s, const char *name, int depth) {
    char d[16];
    const char *l = s->after;
    while (next_name(&l, d)) {
        const service_t *t = find_by_name(d);
        if (!strcmp(d, name) || (t && depth < MAX_SVC && depends_on(t, name, depth + 1))) return 1;
    }
    return 0;
}

/* Tanımsız ada uyarır; birbirini bekleyen servislerin beklemesini kaldırır. Dönüş: bozulan döngü */
static int check_deps(void) {
    int loops = 0;
    for (int i = 0; i < g_nsvc; i++) {
        char d[16];
        const char *l = g_svc[i].after;
        while (next_name(&l, d))
            if (strcmp(d, "net") && !find_by_name(d)) printf("[init] %s: after=%s is not defined, ignored\n", g_svc[i].name, d);
        if (!depends_on(&g_svc[i], g_svc[i].name, 0)) continue;
        printf("[init] %s: circular after=, ignored\n", g_svc[i].name);
        g_svc[i].after[0] = '\0';
        loops++;
    }
    return loops;
}

static const char *read_tasks(void) {
    static char text[ZX_TASKS_TEXT];
    int fd = open("/live/tasks", O_RDONLY), n = 0, r;
    while (fd >= 0 && n < (int)sizeof(text) - 1 && (r = read(fd, text + n, sizeof(text) - 1 - n)) > 0) n += r;
    if (fd >= 0) close(fd);
    text[n] = '\0';
    return text;
}

/* ── Başlatma ve izleme ─────────────────────────────────────────────────── */

/* Art arda n. başarısızlıktan sonra beklenecek süre: 1, 2, 4 ... BACKOFF_MAX sn */
static int backoff(int n) { return n < 1 ? 0 : n > 6 ? BACKOFF_MAX : 1 << (n - 1) < BACKOFF_MAX ? 1 << (n - 1) : BACKOFF_MAX; }

static void start_service(service_t *s) {
    int pid = spawn(s->path, s->argv);
    s->started = now_s();
    if (pid < 0) {
        s->pid = 0;
        s->not_before = s->started + backoff(++s->failures);
        printf("[init] %s: cannot start %s: %s (retry in %d s)\n", s->name, s->path, strerror(errno), backoff(s->failures));
        announce(s->name, "failed");
        return;
    }
    s->pid = pid;
    printf("[init] %s started (pid %d)\n", s->name, pid);
    announce(s->name, "started");
}

static void start_ready(void) {
    char d[16];
    for (int i = 0; i < g_nsvc; i++) {
        service_t *s = &g_svc[i];
        if (s->wanted && !s->pid && now_s() >= s->not_before && !waiting_for(s, d)) start_service(s);
    }
}

static void on_exit(service_t *s, int status) {
    int quick = now_s() - s->started < 60;
    s->pid = 0;
    printf("[init] %s exited (status %d)\n", s->name, status);
    announce(s->name, "stopped");
    if (s->again) { s->again = 0; s->wanted = 1; s->failures = 0; s->not_before = 0; return; }
    if (s->policy == POL_ONCE || s->policy == POL_NEVER) {
        s->wanted = 0;
        s->done = status == 0;
        return;
    }
    if (!s->wanted) return;                        /* "service stop" */
    s->failures = quick ? s->failures + 1 : 0;
    s->not_before = now_s() + backoff(s->failures);
    if (s->failures > 1) printf("[init] %s: restart in %d s\n", s->name, backoff(s->failures));
}

static service_t *find_by_pid(int pid) {
    for (int i = 0; i < g_nsvc; i++) if (g_svc[i].pid == pid) return &g_svc[i];
    return 0;
}

static void check_net(void) {
    static char buf[512];
    int fd = open("/live/netstats", O_RDONLY), n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : 0;
    if (fd >= 0) close(fd);
    buf[n > 0 ? n : 0] = '\0';
    g_net_up = strstr(buf, "\"up\":1") != 0;
}

/* /live/tasks içinde adı name olan bütün işlemleri sonlandırır (telnet oturumları ayrı işlemlerdir) */
static void kill_named(const char *name) {
    char want[40];
    const char *p = read_tasks();
    int n = snprintf(want, sizeof(want), "  Name: %s ", name);
    while ((p = strstr(p, "PID: "))) {
        int pid = atoi(p += 5);
        while (*p >= '0' && *p <= '9') p++;
        if (pid > 1 && !strncmp(p, want, n)) kill_pid(pid);
    }
}

/* uzak.cfg'de değişen satırı uygular; dosyada olmayan services.cfg'ye kalır */
static void apply_remote(void) {
    static const struct { const char *name, *line, *task; } R[REMOTE_COUNT] = { { "telnetd", TELNETD_LINE, "telnetd.elf" }, { "ftpd", FTPD_LINE, "ftpd.elf" } };
    for (int i = 0; i < REMOTE_COUNT; i++) {
        int on = remote_cfg(i);
        if (on < 0 || on == g_remote[i]) continue;
        g_remote[i] = on;
        if (!find_by_name(R[i].name)) { char line[96]; strcpy(line, R[i].line); parse_line(line); }
        service_t *s = find_by_name(R[i].name);
        if (!s) continue;
        s->policy = on ? POL_ALWAYS : POL_NEVER;
        s->wanted = on;
        s->again = s->failures = s->not_before = 0;
        if (on) continue;
        if (s->pid) kill_pid(s->pid);
        kill_named(R[i].task);
    }
}

/* Dosyadan silinen ya da "never" yapılan servis durdurulur; silinen, bitince listeden düşer */
static void reload(void) {
    for (int i = 0; i < g_nsvc; i++) g_svc[i].listed = 0;
    load_config();
    for (int i = 0; i < g_nsvc; i++) {
        service_t *s = &g_svc[i];
        if (s->listed || !strcmp(s->name, "desktop")) continue;
        s->wanted = s->again = 0;
        s->policy = POL_NEVER;
    }
    for (int i = 0; i < REMOTE_COUNT; i++) g_remote[i] = -1;
    apply_remote();
    for (int i = 0; i < g_nsvc; i++)
        if (g_svc[i].pid && !g_svc[i].wanted && strcmp(g_svc[i].name, "desktop")) kill_pid(g_svc[i].pid);
    check_deps();
}

static void describe(const service_t *s, char *out, int size) {
    static const char *const pol[] = { "always", "once", "never" };
    char d[16], state[40];
    if (s->pid)                                  snprintf(state, sizeof(state), "running (pid %d)", s->pid);
    else if (s->wanted && waiting_for(s, d))     snprintf(state, sizeof(state), "waiting: %s", d);
    else if (s->wanted)                          snprintf(state, sizeof(state), "retry in %d s", s->not_before > now_s() ? s->not_before - now_s() : 0);
    else                                         snprintf(state, sizeof(state), "%s", s->done ? "finished" : "stopped");
    snprintf(out, size, "%s %s %s", s->name, pol[s->policy], state);
}

/* Dönüş: 0 | 1; msg her zaman doldurulur ("list" dışında) */
static int command(const char *cmd, const char *name, char *msg, int size) {
    if (!strcmp(cmd, "reload")) { reload(); snprintf(msg, size, "services.cfg read again"); return 0; }
    service_t *s = name ? find_by_name(name) : 0;
    if (!s) { snprintf(msg, size, name ? "no such service" : "service name needed"); return 1; }
    /* Giriş ekranı masaüstünün ebeveynidir: durdurulursa açık oturum sahipsiz kalır */
    if (!strcmp(s->name, "desktop")) { snprintf(msg, size, "the desktop is not managed here"); return 1; }

    int stop = !strcmp(cmd, "stop"), again = !strcmp(cmd, "restart");
    if (!stop && !again && strcmp(cmd, "start")) { snprintf(msg, size, "unknown command"); return 1; }
    if (!stop && !again && s->pid) { snprintf(msg, size, "already running"); return 0; }
    s->failures = s->not_before = 0;
    s->wanted = !stop;
    s->again = again && s->pid;
    if ((stop || again) && s->pid) {
        if (kill_pid(s->pid) < 0) { snprintf(msg, size, "cannot stop: %s", strerror(errno)); return 1; }
    }
    snprintf(msg, size, stop ? "stopping" : again ? "restarting" : "starting");
    return 0;
}

/* "<sira> <ms> app service-request <kimlik> <komut> [ad]": konu kernel'indir, taklit edilemez */
static void on_event(char *line) {
    char *w[7], text[72];
    int n = split(line, w, 7);
    if (n < 3) return;
    if (!strcmp(w[2], "net")) check_net();
    if (n < 6 || strcmp(w[2], "app") || strcmp(w[3], "service-request")) return;
    int r = 0;
    if (!strcmp(w[5], "list")) {
        for (int i = 0; i < g_nsvc; i++) {
            if (!g_svc[i].listed && !g_svc[i].pid) continue;
            describe(&g_svc[i], text, sizeof(text));
            reply(w[4], text);
        }
    } else {
        r = command(w[5], n > 6 ? w[6] : 0, text, sizeof(text));
        reply(w[4], text);
        start_ready();
    }
    reply(w[4], r ? "= 1" : "= 0");
}

/* Olay gelene ya da süre dolana dek bekler ve gelenleri işler */
static void pump(int timeout_ms) {
    static char buf[2048];
    struct pollfd p = { g_events, POLLIN, 0 };
    if (g_events < 0) { sleep(timeout_ms); check_net(); return; }
    if (poll(&p, 1, timeout_ms) <= 0 || !(p.revents & POLLIN)) return;
    int n = read(g_events, buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = '\0';
    for (char *line = buf, *nl; line && *line; line = nl ? nl + 1 : 0) {
        if ((nl = strchr(line, '\n'))) *nl = '\0';
        on_event(line);
    }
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
    char now2[] = DESKTOP_LINE, old[] = "desktop always /disk/fat0/bin/desktop.elf", now[] = DESKTOP_LINE;
    parse_line(old);
    int login = g_nsvc == 1 && !strcmp(g_svc[0].path, LOGIN_ELF);
    parse_line(now);
    app_check(login && g_nsvc == 1 && !strcmp(g_svc[0].path, LOGIN_ELF) && g_svc[0].policy == POL_ALWAYS,
              "init: eski services.cfg giris ekranini atlamaz");
    app_check(g_svc[0].wanted && !g_svc[0].after[0], "init: ayni adli satir servisi gunceller");

    g_nsvc = 0;
    char l1[] = "a always after=net,b /x/a.elf 1 2", l2[] = "b once /x/b.elf", l3[] = "c always after=d /x/c.elf",
         l4[] = "d always after=c /x/d.elf", l5[] = "e always after=net";
    parse_line(l1); parse_line(l2); parse_line(l3); parse_line(l4); parse_line(l5);
    char d[16];
    app_check(g_nsvc == 4 && !strcmp(g_svc[0].path, "/x/a.elf") && !strcmp(g_svc[0].argv[2], "2") && !g_svc[0].argv[3], "init: after= okunuyor, programsiz satir reddedilir");
    app_check(waiting_for(&g_svc[0], d) && !strcmp(d, "net"), "init: ag gelmeden baslamaz");
    g_net_up = 1;
    int b_wait = waiting_for(&g_svc[0], d) && !strcmp(d, "b");
    g_svc[1].done = 1;
    app_check(b_wait && !waiting_for(&g_svc[0], d), "init: once servisi bitince bekleyen hazir");
    app_check(check_deps() == 1 && !g_svc[2].after[0] && g_svc[3].after[0], "init: birbirini bekleyen servisler kilitlenmez");
    g_headless = 1;
    parse_line(now2);
    app_check(find_by_name("desktop") && !find_by_name("desktop")->wanted, "init: ekransiz makinede masaustu yeniden okumada da baslamaz");
    app_check(backoff(0) == 0 && backoff(1) == 1 && backoff(4) == 8 && backoff(6) == 32 && backoff(100) == BACKOFF_MAX, "init: bekleme suresi katlanir ve sinirli");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();

    /* Tek servis yöneticisi: ikincisi aynı servisleri başlatıp portlar için çekişirdi */
    int other = older_init(read_tasks(), getpid());
    if (other) { printf("[init] already running (pid %d)\n", other); return 1; }

    printf("[init] ZeruX service manager (pid %d)\n", getpid());
    struct zx_screen_info scr;
    g_headless = zwin_get_screen(&scr) < 0;
    ensure_default_cfg();
    load_config();
    sound_load();                                                              /* açılış sesinden önce */

    /* Masaüstünü bilmeyen eski services.cfg ekranı boş bırakmasın */
    int listed = 0;
    for (int i = 0; i < g_nsvc; i++) if (!strcmp(g_svc[i].name, "desktop")) listed = 1;
    if (!listed) { char line[] = DESKTOP_LINE; parse_line(line); }
    apply_remote();
    check_deps();
    if ((g_events = event_open(0)) < 0) printf("[init] no event channel: 'service' will not work\n");
    check_net();                                       /* kanal açıldıktan sonra: arada gelen adres kaçmaz */
    start_ready();

    int active = 0;
    for (int i = 0; i < g_nsvc; i++) active += g_svc[i].pid > 0;
    printf("[init] %d service(s) running; config: %s\n", active, CFG_FILE);

    for (;;) {
        int status = 0, pid;
        while ((pid = wait_nohang(-1, &status)) > 0) {
            service_t *s = find_by_pid(pid);
            if (s) on_exit(s, status);                 /* yoksa servis olmayan bir çocuk */
        }
        apply_remote();
        start_ready();
        pump(1000);
    }
}
