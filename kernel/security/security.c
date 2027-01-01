/* =============================================================================
 * ZeruX OS — Program yetkileri (bkz. security.h)
 * File: kernel/security/security.c
 * =============================================================================
 */
#include "linux.h"
#include "security.h"
#include "kenv.h"
#include "boot_cfg.h"
#include "cpu.h"
#include "klog.h"
#include "libc.h"
#include "timer.h"
#include "vfs.h"
#include "zerux/abi.h"

#define BIN_DIR "/disk/fat0/bin"
#define CFG_DIR "/disk/fat0/cfg"
#define DATA_DIR "/disk/fat0/data"
#define DISK_DIR "/disk/fat0"
#define DISKS_DIR "/disk"                /* USB bellekler: /disk/usbN */
#define VAR_DIR "/disk/fat0/var"
#define LINUX_DIR "/linux"                /* Linux programlarının kökü: içinde onların kişisel dosyaları da durur */
#define PASS_DIR CFG_DIR "/parola"       /* dosya adı = kullanıcı adı */
#define KEY_DIR CFG_DIR "/anahtar"       /* uzaktan giriş anahtarları; dosya adı = kullanıcı adı */
#define USERS_CFG CFG_DIR "/users.cfg"

#define FILE_ALL (ZX_CAP_FILES | ZX_CAP_USERS)      /* standart hesapta USERS düşer: yalnızca kendi dosyaları */
#define ADMIN_SET (ZX_CAP_NETWORK | ZX_CAP_SOUND | ZX_CAP_ACCOUNT | FILE_ALL)       /* FILES: hesabın ev klasörünü açar */

/* İzni olan programlar. Burada adı olmayan programın hiçbir yetkisi yoktur. */
#define P_SUID 1        /* başlatanın yetkisiyle sınırlanmaz, system kimliğine geçebilir */
#define P_SYS  2        /* yalnızca system çalıştırır */
static const struct { const char *name; uint32_t caps, flags; } g_programs[] = {
    { "init.elf",     ZX_CAP_ALL, P_SYS },          /* servisleri başlatır: onlara verebilmek için hepsi gerekir */
    { "login.elf",    ZX_CAP_ALL, P_SYS },          /* giriş ekranı: oturumu o açar */
    { "desktop.elf",  ZX_CAP_ALL, 0 },              /* terminali ve diğer programları o açar */
    { "terminal.elf", ZX_CAP_ALL, 0 },              /* bilgisayarın başındaki kullanıcı */
    { "telnetd.elf",  ZX_CAP_ALL, 0 },              /* parolayla girilen yönetim oturumu */
    { "systest.elf",  ZX_CAP_ALL, P_SYS },          /* aşağıdaki programları kendi yetkileriyle sınar */
    { "testall.elf",  ZX_CAP_ALL, P_SYS },          /* bütün testleri koşar, kernel testini başlatır */
    { "sudo.elf",     ZX_CAP_ALL, P_SUID },         /* yöneticinin parolasını sorar, komutu system olarak çalıştırır */
    { "conlock.elf",  ZX_CAP_ACCOUNT | ZX_CAP_USERS, P_SYS },    /* seri konsolun parolası */
    { "httpd.elf",    0, P_SYS },
    { "service.elf",  ZX_CAP_CONTROL, 0 },          /* init'e olay kanalından servis komutu yazar */
    { "taskmgr.elf",  ZX_CAP_PROCESS | ZX_CAP_USERS, 0 },
    { "firewall.elf", ZX_CAP_NETWORK, 0 },
    { "netpanel.elf", ZX_CAP_NETWORK, 0 },
    { "soundpanel.elf", ZX_CAP_SOUND, 0 },
    { "settings.elf", ADMIN_SET, 0 },
    { "config.elf",   ADMIN_SET, 0 },               /* aynı ayarlar terminalden */
    { "hostname.elf", ZX_CAP_USERS, 0 },
    { "ftpd.elf",     ZX_CAP_ACCOUNT | FILE_ALL, P_SYS },
    { "explorer.elf", FILE_ALL, 0 },
    { "editor.elf",   FILE_ALL, 0 },
    { "abitest.elf",  FILE_ALL, 0 },
    { "threadtest.elf", FILE_ALL, 0 },
    /* Bunlar yalnızca terminal ve telnetten çalışınca geçerli olur */
    { "cat.elf",      ZX_CAP_SECRETS | ZX_CAP_ACCOUNT | FILE_ALL, 0 },
    { "ls.elf",       FILE_ALL, 0 },
    { "cp.elf",       FILE_ALL, 0 },
    { "eject.elf",    FILE_ALL, 0 },                /* masaüstündeki bildirim menüsü de çağırır */
    { "wget.elf",     FILE_ALL, 0 },
    { "ftp.elf",      FILE_ALL, 0 },
    { "cc.elf",       FILE_ALL, 0 },                /* derlediği program bu listede yoktur: yetkisiz çalışır */
};

static const char *const g_cap_names[] = {
    "system.control", "network.admin", "process.control", "secrets", "system.files", "input.monitor", "ui.system",
    "files.all", "sound.control", "account", "users.admin",
};

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* path, prefix ile başlıyor mu? Kalanı döndürür, yoksa NULL. FAT32 gibi harf büyüklüğüne bakmaz. */
static const char *after(const char *path, const char *prefix) {
    for (; *prefix; path++, prefix++) if (lower(*path) != *prefix) return NULL;
    return path;
}

static int same(const char *path, const char *name) {
    const char *rest = after(path, name);
    return rest && !*rest;
}

/* Dizinin kendisi için "", içindekiler için göreli yol, dışındakiler için NULL */
static const char *inside(const char *path, const char *dir) {
    const char *rest = after(path, dir);
    if (!rest || (*rest && *rest != '/')) return NULL;
    return *rest ? rest + 1 : rest;
}

/* Tablodaki sırası | -1 */
static int program(const char *path) {
    const char *name = inside(path, BIN_DIR);
    for (uint32_t i = 0; name && i < sizeof(g_programs) / sizeof(g_programs[0]); i++)
        if (same(name, g_programs[i].name)) return (int)i;
    return -1;
}

static uint32_t flags(const char *path) {
    int i = program(path);
    return i < 0 ? 0 : g_programs[i].flags;
}

uint32_t sec_image_caps(const char *path) {
    int i = program(path);
    if (i >= 0) return g_programs[i].caps;
    /* boot.cfg ile seçilen başka bir init de servislerini başlatabilmeli */
    const char *init = boot_cfg_get("init", NULL);
    return init && !kstrcmp(path, init) ? ZX_CAP_ALL : 0;
}

/* path içindeki ilk ad name mi? */
static int first_is(const char *path, const char *name) {
    for (; *name; path++, name++) if (lower(*path) != *name) return 0;
    return !*path || *path == '/';
}

/* users/<ad>/data ve içindekiler: o kullanıcının program klasörleri */
static int home_data(const char *path) {
    const char *rest = inside(path, KENV_USERS_DIR);
    while (rest && *rest && *rest != '/') rest++;
    return rest && *rest && first_is(rest + 1, "data");
}

int sec_path_foreign(const char *user, const char *path, int write) {
    int root = !kstrcmp(user, KENV_USER);
    const char *who = inside(path, PASS_DIR);
    /* Kendi özetini yazabilen program parolayı bilmeden sudo'yu geçerdi: oturumun kendisi için de kapalı */
    if (who && *who) return !first_is(who, KENV_USER) ? 1 : root ? 0 : write ? 2 : 1;
    if (!who) who = inside(path, KENV_USERS_DIR);
    if (who && *who) return first_is(who, user) ? 0 : write && first_is(who, KENV_USER) ? 2 : 1;
    if (who) return write || inside(path, PASS_DIR);                       /* klasörlerin kendisi */
    if (inside(path, KEY_DIR)) return !root;
    if (same(path, USERS_CFG)) return write;
    if (same(path, CFG_DIR "/giris.cfg")) return write && !root ? 2 : 0;
    if (inside(path, DATA_DIR) || inside(path, VAR_DIR)) return !root;     /* var: loglar ve system'in geçici dosyaları */
    if (inside(path, CFG_DIR) || inside(path, BIN_DIR)) return 0;
    return write && (inside(path, DISK_DIR) || inside(path, LINUX_DIR));
}

/* cfg içinde herkesin okuyabildikleri. Listede olmayan dosya kapalıdır */
static int cfg_public(const char *name) {
    static const char *const OPEN[] = { "", "users.cfg", "theme.cfg", "sound.cfg", "net.cfg", "uzak.cfg", "giris.cfg", "hostname.cfg", "lang.cfg" };
    for (uint32_t i = 0; i < sizeof(OPEN) / sizeof(OPEN[0]); i++) if (same(name, OPEN[i])) return 1;
    return inside(name, "lang") != NULL;
}

uint32_t sec_path_need(const char *path, int write) {
    if (same(path, "/live/ctl")) return ZX_CAP_CONTROL | ZX_CAP_NETWORK | ZX_CAP_UI_SYSTEM | ZX_CAP_ACCOUNT;   /* komutu procfs ayrıca süzer */
    if (same(path, "/live/pcap") || same(path, "/wire/kbd")) return ZX_CAP_MONITOR;
    if (same(path, "/wire/serial0")) return ZX_CAP_CONTROL;                /* seri konsola sahte satır basılmasın */
    if (same(path, "/live/dmesg") || same(path, "/live/klog")) return ZX_CAP_CONTROL | ZX_CAP_USERS;
    if (inside(path, VAR_DIR "/log")) return ZX_CAP_USERS;
    const char *cfg = inside(path, CFG_DIR);
    if (cfg && after(cfg, "login")) return ZX_CAP_SECRETS;                 /* eski sürümden kalmış düz parola olabilir */
    if (inside(path, PASS_DIR) || inside(path, KEY_DIR) || (write && same(path, USERS_CFG))) return ZX_CAP_ACCOUNT;
    if (write && cfg && same(cfg, "sound.cfg")) return ZX_CAP_SYSFILES | ZX_CAP_SOUND;
    if (write && cfg && (same(cfg, "hostname.cfg") || same(cfg, "console.cfg") || same(cfg, "lang.cfg"))) return ZX_CAP_SYSFILES | ZX_CAP_USERS;
    if (write && cfg && same(cfg, "giris.cfg")) return ZX_CAP_ACCOUNT;
    if (write && cfg && (same(cfg, "net.cfg") || same(cfg, "uzak.cfg"))) return ZX_CAP_SYSFILES | ZX_CAP_NETWORK;
    if (write && (cfg || inside(path, BIN_DIR))) return ZX_CAP_SYSFILES;
    if (cfg && !cfg_public(cfg)) return ZX_CAP_SYSFILES | ZX_CAP_USERS | ZX_CAP_CONTROL;
    if (inside(path, DATA_DIR) || home_data(path) || inside(path, LINUX_DIR) || (write && inside(path, DISKS_DIR))) return ZX_CAP_FILES;
    return 0;
}

/* Veri klasörünün adı: bin içindeki dosyanın ".elf"siz adı. Uzunluğu; programın klasörü olamazsa 0 */
static uint32_t data_name(const char *app, const char **name) {
    *name = inside(app, BIN_DIR);
    if (!*name) return 0;
    uint32_t n = 0;
    while ((*name)[n] && (*name)[n] != '/') n++;
    return !(*name)[n] && n > 4 && same(*name + n - 4, ".elf") ? n - 4 : 0;
}

/* user'ın program klasörlerinin kökü; out en az 48 bayt. Uzunluk */
static uint32_t data_root(const char *user, char *out) {
    const char *parts[] = { KENV_USERS_DIR "/", user, "/data" };
    uint32_t n = 0;
    if (!kstrcmp(user, KENV_USER)) { parts[0] = DATA_DIR; parts[1] = parts[2] = ""; }
    for (int i = 0; i < 3; i++) for (const char *p = parts[i]; *p && n < 47; ) out[n++] = *p++;
    out[n] = '\0';
    return n;
}

int sec_owns_path(const char *user, const char *app, const char *path) {
    char root[48];
    const char *home = inside(path, KENV_USERS_DIR);
    if (home && same(app, BIN_DIR "/aurora.elf") && first_is(home, user)) {            /* tarayıcı: yalnızca indirilenler klasörü */
        while (*home && *home != '/') home++;
        if (*home && first_is(home + 1, "downloads")) return 1;
    }
    data_root(user, root);
    const char *name, *rest = inside(path, root);
    uint32_t n = data_name(app, &name);
    if (!rest || !n) return 0;
    for (uint32_t i = 0; i < n; i++) if (lower(rest[i]) != lower(name[i])) return 0;
    return !rest[n] || rest[n] == '/';
}

int sec_data_dir(const char *user, const char *app, char *out, uint32_t max) {
    char root[48];
    const char *name;
    uint32_t n = data_name(app, &name), d = data_root(user, root);
    if (!n) return -ZX_EPERM;
    if (d + n + 2 > max) return -ZX_ERANGE;
    for (uint32_t i = 0; i < d; i++) out[i] = root[i];
    out[d] = '/';
    for (uint32_t i = 0; i < n; i++) out[d + 1 + i] = lower(name[i]);
    out[d + 1 + n] = '\0';
    return (int)(d + 1 + n);
}

void sec_init(void) {
    static const char *const DIRS[] = { DATA_DIR, KENV_USERS_DIR, KENV_HOME, KENV_HOME "/desktop", CFG_DIR, PASS_DIR, VAR_DIR };
    if (!kstrcmp(boot_cfg_get("security", "enforce"), "log")) kwarn("audit", "security=log: permissions are NOT enforced, for debugging only");
    if (!vfs_lookup(DISK_DIR)) return;
    for (uint32_t i = 0; i < sizeof(DIRS) / sizeof(DIRS[0]); i++)
        if (!vfs_lookup(DIRS[i]) && vfs_mkdir(DIRS[i]) < 0) kwarn("audit", "cannot create %s", DIRS[i]);
}

static void copy_text(char *out, uint32_t cap, const char *in) {
    uint32_t i = 0;
    for (; in[i] && i < cap - 1; i++) out[i] = in[i];
    out[i] = '\0';
}

void sec_set_identity(task_t *t, const char *path, const task_t *launcher) {
    uint32_t caps = sec_image_caps(path);
    /* system'in yetkisiz bir programı sudo ile yetki kazanamasın: SUID yalnızca öteki hesaplar içindir */
    int suid = (flags(path) & P_SUID) && launcher && kstrcmp(launcher->proc->user, KENV_USER);
    if (launcher && launcher->is_user && !suid) caps &= launcher->proc->caps;
    t->proc->caps = caps;
    copy_text(t->proc->app, sizeof(t->proc->app), path);
    t->proc->client[0] = '\0';
    if (launcher != t) copy_text(t->proc->user, sizeof(t->proc->user), launcher && launcher->is_user ? launcher->proc->user : KENV_USER);
}

const char *sec_quota_user(void) {
    const task_t *t = task_get_current();
    return t && t->is_user && kstrcmp(t->proc->user, KENV_USER) ? t->proc->user : "";
}

int sec_quota_take(char owner[ZX_USER_MAX], const char *first, uint32_t stride, uint32_t n, uint32_t mine, uint32_t all) {
    const char *me = sec_quota_user();
    if (*me) {
        uint32_t own = 0, total = 0;
        for (uint32_t i = 0; i < n; i++, first += stride) {
            if (!*first) continue;
            total++;
            if (!kstrcmp(first, me)) own++;
        }
        if (own >= mine || total >= all) return 0;
    }
    copy_text(owner, ZX_USER_MAX, me);
    return 1;
}

int sec_has(uint32_t need) {
    const task_t *t = task_get_current();
    return !t || !t->is_user || (t->proc->caps & need) != 0;
}

/* Saniyede en çok AUDIT_MAX satır: izinsiz isteği döngüde tekrarlayan program logu dolduramaz */
#define AUDIT_MAX 10

/* Programın verdiği metin loga yeni satır ya da denetim karakteri sokamasın */
static void printable(char *out, uint32_t cap, const char *in) {
    uint32_t i = 0;
    for (; in[i] && i < cap - 1; i++) out[i] = (uint8_t)in[i] < ' ' || in[i] == 0x7F ? '?' : in[i];
    out[i] = '\0';
}

static void audit(uint32_t need, const char *object, int denied) {
    static uint32_t s_start, s_count, s_skipped;
    uint32_t now = timer_get_uptime_ms(), skipped = 0;
    uint32_t fl = irq_save();
    if (now - s_start >= 1000) {
        s_start = now;
        s_count = 0;
        skipped = s_skipped;
        s_skipped = 0;
    }
    int print = s_count < AUDIT_MAX;
    if (print) s_count++;
    else       s_skipped++;
    irq_restore(fl);
    if (!print) return;

    const task_t *t = task_get_current();
    char app[64], obj[64];
    printable(app, sizeof(app), t->proc->app);
    printable(obj, sizeof(obj), object);
    uint32_t bit = 0;
    while (bit < sizeof(g_cap_names) / sizeof(g_cap_names[0]) - 1 && !(need & (1u << bit))) bit++;
    if (skipped) kwarn("audit", "%u more refusals not shown", skipped);
    kwarn("audit", "%s pid %u %s: %s needs %s", denied ? "refused" : "allowed (security=log)",
          t->pid, app, obj, g_cap_names[bit]);
}

static int refuse(uint32_t need, const char *object) {
    int denied = kstrcmp(boot_cfg_get("security", "enforce"), "log") != 0;
    audit(need, object, denied);
    return denied ? -ZX_EPERM : 0;
}

int sec_check(uint32_t need, const char *object) { return sec_has(need) ? 0 : refuse(need, object); }

/* Linux programı kendi kökünü okur, yalnızca değişebilen klasörlere yazar: kendi kitaplıklarını değiştiremez */
static int linux_path(const char *rest, int write) {
    static const char *const OPEN[] = { "home", "tmp", "run", "var" };
    for (uint32_t i = 0; write && i < sizeof(OPEN) / sizeof(OPEN[0]); i++) write = !inside(rest, OPEN[i]);
    return write ? -ZX_EACCES : 0;
}

int sec_check_path(const char *path, int write) {
    const task_t *t = task_get_current();
    if (!t || !t->is_user) return 0;
    const char *rest = ARCH_LINUX && t->proc->linux_abi ? inside(path, LINUX_ROOT) : NULL;
    if (rest) return linux_path(rest, write);
    uint32_t need = sec_path_need(path, write);
    if (need == ZX_CAP_FILES && sec_owns_path(t->proc->user, t->proc->app, path)) return 0;
    int r = need ? sec_check(need, path) : 0, foreign = r == 0 ? sec_path_foreign(t->proc->user, path, write) : 0;
    return foreign == 2 ? refuse(ZX_CAP_USERS, path) : foreign ? sec_check(ZX_CAP_USERS, path) : r;
}

int sec_check_visit(const char *path) {
    const char *rest = inside(path, DATA_DIR), *home = inside(path, KENV_USERS_DIR);
    while (home && *home && *home != '/') home++;                          /* klasörün kendisi değil, içi */
    return (rest && *rest) || (home && *home) ? sec_check_path(path, 0) : 0;
}

int sec_login(task_t *t, const char *user, uint32_t keep) {
    uint32_t n = 0;
    for (; user[n]; n++)
        if (n >= ZX_USER_MAX - 1 || !((user[n] >= 'a' && user[n] <= 'z') || (user[n] >= '0' && user[n] <= '9') || user[n] == '_' || user[n] == '-'))
            return -ZX_EINVAL;
    if (!n) return -ZX_EINVAL;
    int r = sec_check(ZX_CAP_USERS, "login");
    if (r < 0) return r;
    if (!kstrcmp(user, KENV_USER) && kstrcmp(t->proc->user, KENV_USER) && !(flags(t->proc->app) & P_SUID)) return refuse(ZX_CAP_USERS, "login system");
    kinfo("audit", "pid %u: user '%s' -> '%s'", t->pid, t->proc->user, user);
    copy_text(t->proc->user, sizeof(t->proc->user), user);
    t->proc->caps &= keep;
    return (int)t->proc->caps;
}

/* ── Port ve pencere ────────────────────────────────────────────────────── */

int sec_check_port(uint32_t port) {
    const task_t *t = task_get_current();
    int service = (port && port < 1024) || port == 2121 || port == 2122;   /* ftp_common.h */
    return !service || !t || !t->is_user || !kstrcmp(t->proc->user, KENV_USER) ? 0 : refuse(ZX_CAP_NETWORK, "service port");
}

int sec_check_window(int32_t owner_pid) {
    const task_t *t = task_get_current();
    if (!t || owner_pid == (int32_t)t->proc->pid) return 0;
    uint32_t fl = irq_save();
    const task_t *head = task_get_list_head(), *o = head;
    while (o && (int32_t)o->pid != owner_pid) if ((o = o->next) == head) o = NULL;
    int own = o && o->is_user && !kstrcmp(o->proc->app, t->proc->app) && !kstrcmp(o->proc->user, t->proc->user);
    irq_restore(fl);
    return own ? 0 : sec_check(ZX_CAP_UI_SYSTEM, "foreign window");
}

/* ── Çalıştırma ─────────────────────────────────────────────────────────── */

int sec_can_exec(const char *user, const char *path) {
    int root = !kstrcmp(user, KENV_USER);
    if (inside(path, BIN_DIR)) return root || !(flags(path) & P_SYS);
    const char *who = inside(path, KENV_USERS_DIR);
    if (who && *who) return first_is(who, user);
    return root && inside(path, DISK_DIR) && !inside(path, VAR_DIR);
}

int sec_check_exec(const char *path) {
    const task_t *t = task_get_current();
    if (ARCH_LINUX && inside(path, LINUX_ROOT)) return 0;                  /* oradan çalışanın hiçbir yetkisi yoktur */
    return !t || !t->is_user || sec_can_exec(t->proc->user, path) ? 0 : refuse(ZX_CAP_SYSFILES, path);
}

/* ── stat() görünümü ────────────────────────────────────────────────────── */

uint32_t sec_mode(const char *path, int dir, char owner[ZX_USER_MAX]) {
    static const char OTHER[] = "-";                                       /* hiçbir hesabın adı olamaz */
    const char *who = inside(path, KENV_USERS_DIR);
    uint32_t n = 0;
    if (!who || !*who) who = KENV_USER;
    for (; who[n] && who[n] != '/' && n < ZX_USER_MAX - 1; n++) owner[n] = lower(who[n]);
    owner[n] = '\0';

    const char *end = path;
    while (*end) end++;
    int elf = !dir && end - path > 4 && same(end - 4, ".elf"), live = inside(path, "/live") != NULL;
    uint32_t mode = live ? 0400 : 0600, other = 0;
    if (!sec_path_need(path, 0) && !sec_path_foreign(OTHER, path, 0)) other |= 4;
    if (!live && !(sec_path_need(path, 1) & ~(uint32_t)ZX_CAP_FILES) && !sec_path_foreign(OTHER, path, 1)) other |= 2;
    if (dir ? other & 4 : elf && sec_can_exec(OTHER, path)) other |= 1;
    if (dir || (elf && sec_can_exec(owner, path))) mode |= 0100;
    return mode | other << 3 | other | (flags(path) & P_SUID ? ZX_S_ISUID : 0);
}

/* ── Parola denemeleri ──────────────────────────────────────────────────── */

#define TRY_FREE   5                     /* beklemesiz deneme */
#define TRY_FORGET (15u * 60 * 1000)

/* Sayaç kernel'dedir: giriş ekranı, telnet, FTP ve sudo aynı hesabı ayrı ayrı deneyemez, program
 * yeniden başlatılınca da sıfırlanmaz. Deneme sonucu beklenmeden sayılır: koşut denemeler kazandırmaz. */
int sec_attempt(const char *user, int ok, uint32_t now) {
    static struct { char user[ZX_USER_MAX]; uint32_t fails, at; } s_try[16];
    uint32_t fl = irq_save(), k = 0;
    for (uint32_t i = 0; i < 16; i++) {
        if (s_try[i].fails && now - s_try[i].at > TRY_FORGET) s_try[i].fails = 0;
        if (s_try[i].fails && !kstrcmp(s_try[i].user, user)) { k = i; break; }
        if (s_try[i].fails < s_try[k].fails) k = i;                        /* yoksa en az denenenin yeri */
    }
    if (!s_try[k].fails || kstrcmp(s_try[k].user, user)) { copy_text(s_try[k].user, ZX_USER_MAX, user); s_try[k].fails = 0; }
    uint32_t n = s_try[k].fails, over = n < TRY_FREE ? 0 : n - TRY_FREE, wait = n < TRY_FREE ? 0 : over > 3 ? 60000 : 5000u << over;
    uint32_t past = now - s_try[k].at, left = past < wait ? wait - past : 0;
    if (ok) s_try[k].fails = 0;
    else if (!left) { s_try[k].fails++; s_try[k].at = now; }
    irq_restore(fl);
    if (!ok && !left && n >= TRY_FREE) kwarn("audit", "%u failed passwords for '%s'", n, user);
    return ok ? 0 : (int)left;
}
