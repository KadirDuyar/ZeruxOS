/* =============================================================================
 * ZeruX OS — Program yetkileri (bkz. security.h)
 * File: kernel/security/security.c
 * =============================================================================
 */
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

/* İzni olan programlar. Burada adı olmayan programın hiçbir yetkisi yoktur. */
static const struct { const char *name; uint32_t caps; } g_programs[] = {
    { "init.elf",     ZX_CAP_ALL },        /* servisleri başlatır: onlara verebilmek için hepsi gerekir */
    { "desktop.elf",  ZX_CAP_ALL },        /* terminali ve diğer programları o açar */
    { "terminal.elf", ZX_CAP_ALL },        /* bilgisayarın başındaki kullanıcı */
    { "telnetd.elf",  ZX_CAP_ALL },        /* parolayla girilen yönetim oturumu */
    { "systest.elf",  ZX_CAP_ALL },        /* aşağıdaki programları kendi yetkileriyle sınar */
    { "taskmgr.elf",  ZX_CAP_PROCESS },
    { "firewall.elf", ZX_CAP_NETWORK },
    { "agpanel.elf",  ZX_CAP_NETWORK },
    { "sespanel.elf", ZX_CAP_SOUND },
    { "settings.elf", ZX_CAP_NETWORK | ZX_CAP_SOUND },
    { "ftpd.elf",     ZX_CAP_SECRETS | ZX_CAP_FILES },
    { "explorer.elf", ZX_CAP_FILES },
    { "editor.elf",   ZX_CAP_FILES },
    { "abitest.elf",  ZX_CAP_FILES },
    /* Bunlar yalnızca terminal ve telnetten çalışınca geçerli olur */
    { "cat.elf",      ZX_CAP_SECRETS | ZX_CAP_FILES },
    { "ls.elf",       ZX_CAP_FILES },
    { "cp.elf",       ZX_CAP_FILES },
    { "wget.elf",     ZX_CAP_FILES },
    { "ftp.elf",      ZX_CAP_FILES },
};

static const char *const g_cap_names[] = {
    "system.control", "network.admin", "process.control", "secrets", "system.files", "input.monitor", "ui.system",
    "files.all", "sound.control",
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

uint32_t sec_image_caps(const char *path) {
    const char *name = inside(path, BIN_DIR);
    if (!name || !*name) return 0;
    for (uint32_t i = 0; i < sizeof(g_programs) / sizeof(g_programs[0]); i++)
        if (same(name, g_programs[i].name)) return g_programs[i].caps;
    /* boot.cfg ile seçilen başka bir init de servislerini başlatabilmeli */
    const char *init = boot_cfg_get("init", NULL);
    return init && !kstrcmp(path, init) ? ZX_CAP_ALL : 0;
}

uint32_t sec_path_need(const char *path, int write) {
    if (same(path, "/live/ctl")) return ZX_CAP_CONTROL | ZX_CAP_NETWORK;   /* komutu procfs ayrıca süzer */
    if (same(path, "/live/pcap") || same(path, "/wire/kbd")) return ZX_CAP_MONITOR;
    const char *cfg = inside(path, CFG_DIR);
    if (cfg && after(cfg, "login")) return ZX_CAP_SECRETS;                 /* LOGIN~1.CFG takma adı dahil */
    if (write && (cfg || inside(path, BIN_DIR))) return ZX_CAP_SYSFILES;
    if (inside(path, DATA_DIR) || (write && inside(path, DISKS_DIR))) return ZX_CAP_FILES;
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

int sec_owns_path(const char *app, const char *path) {
    const char *name, *rest = inside(path, DATA_DIR);
    uint32_t n = data_name(app, &name);
    if (!rest || !n) return 0;
    for (uint32_t i = 0; i < n; i++) if (lower(rest[i]) != lower(name[i])) return 0;
    return !rest[n] || rest[n] == '/';
}

int sec_data_dir(const char *app, char *out, uint32_t max) {
    const char *name;
    uint32_t n = data_name(app, &name), d = sizeof(DATA_DIR) - 1;
    if (!n) return -ZX_EPERM;
    if (d + n + 2 > max) return -ZX_ERANGE;
    for (uint32_t i = 0; i <= d; i++) out[i] = (DATA_DIR "/")[i];
    for (uint32_t i = 0; i < n; i++) out[d + 1 + i] = lower(name[i]);
    out[d + 1 + n] = '\0';
    return (int)(d + 1 + n);
}

void sec_init(void) {
    static const char *const DIRS[] = { DATA_DIR, KENV_USERS_DIR, KENV_HOME, KENV_HOME "/desktop", KENV_HOME "/muzik" };
    if (!vfs_lookup(DISK_DIR)) return;
    for (uint32_t i = 0; i < sizeof(DIRS) / sizeof(DIRS[0]); i++)
        if (!vfs_lookup(DIRS[i]) && vfs_mkdir(DIRS[i]) < 0) kwarn("audit", "cannot create %s", DIRS[i]);
}

void sec_set_identity(task_t *t, const char *path, const task_t *launcher) {
    uint32_t caps = sec_image_caps(path);
    if (launcher && launcher->is_user) caps &= launcher->caps;
    t->caps = caps;
    uint32_t i = 0;
    for (; path[i] && i < sizeof(t->app) - 1; i++) t->app[i] = path[i];
    t->app[i] = '\0';
}

int sec_has(uint32_t need) {
    const task_t *t = task_get_current();
    return !t || !t->is_user || (t->caps & need) != 0;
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
    printable(app, sizeof(app), t->app);
    printable(obj, sizeof(obj), object);
    uint32_t bit = 0;
    while (bit < sizeof(g_cap_names) / sizeof(g_cap_names[0]) - 1 && !(need & (1u << bit))) bit++;
    if (skipped) kwarn("audit", "%u more refusals not shown", skipped);
    kwarn("audit", "%s pid %u %s: %s needs %s", denied ? "refused" : "allowed (security=log)",
          t->pid, app, obj, g_cap_names[bit]);
}

int sec_check(uint32_t need, const char *object) {
    if (sec_has(need)) return 0;
    int denied = kstrcmp(boot_cfg_get("security", "enforce"), "log") != 0;
    audit(need, object, denied);
    return denied ? -ZX_EPERM : 0;
}

int sec_check_path(const char *path, int write) {
    uint32_t need = sec_path_need(path, write);
    if (!need) return 0;
    const task_t *t = task_get_current();
    if (need == ZX_CAP_FILES && t && sec_owns_path(t->app, path)) return 0;
    return sec_check(need, path);
}

int sec_check_visit(const char *path) {
    const char *rest = inside(path, DATA_DIR);
    return rest && *rest ? sec_check_path(path, 0) : 0;
}
