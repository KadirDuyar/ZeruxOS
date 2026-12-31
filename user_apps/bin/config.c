/* =============================================================================
 * config — bütün ayarlar terminalden (Ayarlar uygulamasıyla aynı dosyalar, aynı kod)
 * =============================================================================
 *   config                              ayarları, değerlerini ve dosyalarını listeler
 *   config sound.volume                 tek değer
 *   config sound.volume 40               değiştirir, hemen uygular, sonraki açılış için saklar
 *   config user                         hesaplar
 *   config user add AD [admin]
 *   config user del AD
 *   config user type AD user|admin
 *   config user password [AD]           parolayı sorar; boş parola parolayı kaldırır
 *   config test                         denetim (systest çağırır)
 *
 * Yetki programda değil dosyadadır: standart hesap ağ ayarını ve başkasının hesabını değiştiremez; yönetici: sudo config ...
 * Çıkış kodu: 0 oldu, 1 olmadı, 2 yanlış kullanım.
 */
#include "apptest.h"
#include "errno.h"
#include "hesap.h"
#include "lang.h"
#include "redir.h"
#include "sha256.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"
#include <sys/stat.h>

#define VALUE_MAX 32

typedef struct {
    const char *key, *old, *values, *file;                   /* old: 0.2'deki Türkçe adı, hâlâ geçerli */
    int (*get)(char *out);                                   /* 0 | -1 */
    const char *(*set)(const char *value);                   /* NULL: oldu, yoksa neden olmadığı */
} setting_t;

static const char *why(int r) {
    return r == 0 ? 0 : errno == EPERM || errno == EACCES ? tr("no permission; with an administrator account: sudo config ...") :
           errno == HESAP_ENEED ? tr("set a password first: config user password NAME (to add accounts, NAME is system)") :
           errno == HESAP_EKEEP ? tr("this account must have a password") : strerror(errno);
}

/* 1 | 0 | -1; eski Türkçe değerler de geçerli */
static int yes_no(const char *s) {
    return !strcmp(s, "yes") || !strcmp(s, "evet") ? 1 : !strcmp(s, "no") || !strcmp(s, "hayir") ? 0 : -1;
}
static const char *word(int on) { return on ? "yes" : "no"; }

/* ── Ses ────────────────────────────────────────────────────────────────── */

static int get_volume(char *out) {
    sound_info_t v;
    if (sound_info(&v) < 0) return -1;
    snprintf(out, VALUE_MAX, "%d", v.volume);
    return 0;
}

static int get_mute(char *out) {
    sound_info_t v;
    if (sound_info(&v) < 0) return -1;
    strcpy(out, word(v.mute));
    return 0;
}

static const char *keep_sound(int r) {
    sound_info_t v;
    if (r == 0) r = sound_info(&v);
    return why(r == 0 ? sound_save(&v) : r);
}

static const char *set_volume(const char *s) {
    int n = 0;
    while (s[n] >= '0' && s[n] <= '9') n++;
    if (!n || n > 3 || s[n] || atoi(s) > 100) return tr("type a number from 0 to 100");
    return keep_sound(sound_volume(atoi(s)));
}

static const char *set_mute(const char *s) {
    int on = yes_no(s);
    return on >= 0 ? keep_sound(sound_mute(on)) : tr("type yes or no");
}

/* ── Ağ ─────────────────────────────────────────────────────────────────── */

static int get_net(char *out, int which) {
    net_cfg_t c;
    net_cfg_load(&c);
    const char *v = which == 0 ? (c.dhcp ? "auto" : "static") : which == 1 ? c.ip : which == 2 ? c.mask : which == 3 ? c.gateway : c.dns;
    strcpy(out, v[0] ? v : "-");
    return 0;
}
static int get_mode(char *o) { return get_net(o, 0); }
static int get_ip(char *o)   { return get_net(o, 1); }
static int get_mask(char *o) { return get_net(o, 2); }
static int get_gw(char *o)   { return get_net(o, 3); }
static int get_dns(char *o)  { return get_net(o, 4); }

static const char *set_net(int which, const char *s) {
    net_cfg_t c;
    uint32_t addr;
    net_cfg_load(&c);
    if (which == 0) {
        c.dhcp = !strcmp(s, "auto") || !strcmp(s, "otomatik");
        if (!c.dhcp && strcmp(s, "static") && strcmp(s, "sabit")) return tr("type auto or static");
        if (!c.dhcp && !c.mask[0]) strcpy(c.mask, "255.255.255.0");
    } else {
        int none = !strcmp(s, "-");
        if (!none && net_parse_ip(s, &addr) < 0) return tr("the address must look like 192.168.1.50 (- clears it)");
        strcpy(which == 1 ? c.ip : which == 2 ? c.mask : which == 3 ? c.gateway : c.dns, none ? "" : s);
    }
    const char *bad = net_cfg_check(&c);
    return bad ? bad : why(net_cfg_save(&c));
}
static const char *set_mode(const char *s) { return set_net(0, s); }
static const char *set_ip(const char *s)   { return set_net(1, s); }
static const char *set_mask(const char *s) { return set_net(2, s); }
static const char *set_gw(const char *s)   { return set_net(3, s); }
static const char *set_dns(const char *s)  { return set_net(4, s); }

/* ── Uzak bağlantı ve giriş ─────────────────────────────────────────────── */

static int get_telnet(char *o) { strcpy(o, word(remote_on(REMOTE_TELNET))); return 0; }
static int get_ftp(char *o)    { strcpy(o, word(remote_on(REMOTE_FTP))); return 0; }

static const char *set_remote(int which, const char *s) {
    int on = yes_no(s);
    return on >= 0 ? remote_set(which, on, hesap_remote_ready(which == REMOTE_FTP)) : tr("type yes or no");
}
static const char *set_telnet(const char *s) { return set_remote(REMOTE_TELNET, s); }
static const char *set_ftp(const char *s)    { return set_remote(REMOTE_FTP, s); }

static int get_auto(char *o) { if (hesap_auto(o) < 0) strcpy(o, "-"); return 0; }

static const char *set_auto(const char *s) {
    int r = hesap_set_auto(strcmp(s, "-") ? s : "");
    return r < 0 && errno == ENOENT ? tr("no such account") : r < 0 && (errno == EPERM || errno == EACCES) ? tr("only system can change this") : why(r);
}

static int get_host(char *o) { host_name(o); return 0; }
static const char *set_host(const char *s) { return host_set(s); }

static int get_console(char *o) {
    int v = console_lock();
    strcpy(o, v < 0 ? "?" : word(v));
    return 0;
}
static const char *set_console(const char *s) {
    int on = yes_no(s);
    return on >= 0 ? why(console_lock_set(on)) : tr("type yes or no");
}

static int get_lang(char *o) { strcpy(o, lang_code()); return 0; }
static const char *set_lang(const char *s) {
    int r = lang_set(s);
    return r < 0 && errno == EINVAL ? tr("type en or tr") : (lang_refresh(), why(r));
}

/* Yeni ayar: tabloya bir satır */
static const setting_t SETTINGS[] = {
    { "sound.volume",      "ses.duzey",      "0-100",       "cfg/sound.cfg",    get_volume, set_volume },
    { "sound.mute",        "ses.sessiz",     "yes|no",      "cfg/sound.cfg",    get_mute, set_mute },
    { "net.mode",          "ag.adres",       "auto|static", "cfg/net.cfg",      get_mode, set_mode },
    { "net.ip",            "ag.ip",          "ADDRESS",     "cfg/net.cfg",      get_ip, set_ip },
    { "net.mask",          "ag.maske",       "ADDRESS",     "cfg/net.cfg",      get_mask, set_mask },
    { "net.gateway",       "ag.gecit",       "ADDRESS|-",   "cfg/net.cfg",      get_gw, set_gw },
    { "net.dns",           "ag.dns",         "ADDRESS|-",   "cfg/net.cfg",      get_dns, set_dns },
    { "remote.telnet",     "uzak.telnet",    "yes|no",      "cfg/uzak.cfg",     get_telnet, set_telnet },
    { "remote.ftp",        "uzak.ftp",       "yes|no",      "cfg/uzak.cfg",     get_ftp, set_ftp },
    { "hostname",          "makine.ad",      "NAME",        "cfg/hostname.cfg", get_host, set_host },
    { "console.password",  "konsol.parola",  "yes|no",      "cfg/console.cfg",  get_console, set_console },
    { "login.auto",        "giris.otomatik", "ACCOUNT|-",   "cfg/giris.cfg",    get_auto, set_auto },
    { "language",          "dil",            "en|tr",       "cfg/lang.cfg",     get_lang, set_lang },
};
#define COUNT ((int)(sizeof(SETTINGS) / sizeof(SETTINGS[0])))

static const setting_t *find(const char *key) {
    for (int i = 0; i < COUNT; i++) if (!strcmp(SETTINGS[i].key, key) || !strcmp(SETTINGS[i].old, key)) return &SETTINGS[i];
    return 0;
}

static int list_all(void) {
    printf("%-17s %-16s %-12s %s\n", tr("SETTING"), tr("VALUE"), tr("OPTIONS"), tr("FILE (/disk/fat0/)"));
    for (int i = 0; i < COUNT; i++) {
        char v[VALUE_MAX] = "?";
        SETTINGS[i].get(v);
        printf("%-17s %-16s %-12s %s\n", SETTINGS[i].key, v, SETTINGS[i].values, SETTINGS[i].file);
    }
    printf(tr("\nTo change one: config sound.volume 40    Accounts: config user\n"));
    return 0;
}

/* ── Hesaplar ───────────────────────────────────────────────────────────── */

static int change_password(const char *ad) {
    char old[HESAP_PASS_MAX], new1[HESAP_PASS_MAX], new2[HESAP_PASS_MAX];
    hesap_t me, h;
    if (hesap_me(&me) < 0 || hesap_find(ad ? ad : me.ad, &h) < 0) { printf(tr("config: %s: no such account\n"), ad ? ad : "?"); return 1; }
    int mine = !strcmp(me.ad, h.ad), own = mine && !(sec_caps() & ZX_CAP_USERS);
    old[0] = '\0';
    if (mine && hesap_has_password(h.ad)) {
        if (hesap_ask(tr("Current password: "), old) < 0) return 1;
        if (!own && !hesap_check(h.ad, old)) { sleep(1000); printf(tr("Wrong password.\n")); return 1; }
    }
    if (hesap_ask(tr("New password (empty: none): "), new1) < 0 || hesap_ask(tr("Again: "), new2) < 0) return 1;
    if (strcmp(new1, new2)) { printf(tr("The passwords do not match; nothing changed.\n")); return 1; }
    int r = own ? hesap_password_own(old, new1) : hesap_password(h.ad, new1);
    const char *bad = own && r < 0 && errno == EACCES ? tr("the current password is wrong") : own && r < 0 && errno == EAGAIN ? tr("too many wrong passwords; wait a while") : why(r);
    if (bad) printf("config: %s\n", bad);
    else     printf("%s: %s\n", h.ad, new1[0] ? tr("password changed") : tr("password removed"));
    return bad != 0;
}

static int accounts(int argc, char **argv) {
    const char *cmd = argc > 0 ? argv[0] : "", *ad = argc > 1 ? argv[1] : 0;
    if (!argc) {
        hesap_t list[HESAP_MAX], me;
        int n = hesap_list(list, HESAP_MAX), known = hesap_me(&me) == 0;
        printf("  %-16s %-10s %s\n", tr("ACCOUNT"), tr("TYPE"), tr("PASSWORD"));
        for (int i = 0; i < n; i++)
            printf("%c %-16s %-10s %s\n", known && !strcmp(me.ad, list[i].ad) ? '*' : ' ', list[i].ad, hesap_rol_name(list[i].rol),
                   !hesap_can_see(list[i].ad) ? "-" : hesap_has_password(list[i].ad) ? word(1) : word(0));
        printf(tr("\nayar user add NAME [admin] | del NAME | type NAME user|admin | password [NAME]\n"));
        return 0;
    }
    static const char *const OLD[][2] = { { "ekle", "add" }, { "sil", "del" }, { "tur", "type" }, { "parola", "password" } };
    for (int i = 0; i < 4; i++) if (!strcmp(cmd, OLD[i][0])) cmd = OLD[i][1];
    int r = -2;
    if (!strcmp(cmd, "password") && argc <= 2) return change_password(ad);
    if (!strcmp(cmd, "add") && ad && argc <= 3) r = hesap_add(ad, argc > 2 ? hesap_rol_of(argv[2]) : ROL_KULLANICI);
    if (!strcmp(cmd, "del") && argc == 2)        r = hesap_remove(ad);
    if (!strcmp(cmd, "type") && argc == 3)        r = hesap_set_rol(ad, hesap_rol_of(argv[2]));
    if (r == -2) { printf(tr("Usage: config user [add NAME [admin] | del NAME | type NAME user|admin | password [NAME]]\n")); return 2; }
    if (r == 0) {
        printf(tr("%s: done%s\n"), ad, !strcmp(cmd, "del") ? tr("; its files stay in /disk/fat0/users") :
               !strcmp(cmd, "add") ? tr("; to set a password: config user password NAME") : "");
        return 0;
    }
    printf("config: %s: %s\n", ad, errno == EINVAL ? tr("names start with a-z and use a-z 0-9 _ -, 15 letters at most; the type is user or admin") :
           errno == EEXIST ? tr("this account already exists") : errno == ENOENT ? tr("no such account") : errno == EBUSY ? tr("a signed-in account cannot be changed") : why(-1));
    return 1;
}

/* ── Test ───────────────────────────────────────────────────────────────── */

/* sudo'yu parolayla çalıştırır: çıkış kodu */
static int sudo(const char *input, const char *a, const char *b, const char *c, const char *d) {
    const char *av[] = { "sudo", "-n", a, b, c, d, 0 };
    int st = -1, pid = hesap_sudo(input, av);
    return pid > 0 && wait_pid(pid, &st) == pid ? st : -1;
}

static int start(const char *path) {
    const char *av[] = { path, 0 };
    int st = -1, pid = spawn(path, av);
    if (pid < 0) return -1;
    wait_pid(pid, &st);
    return st;
}

static int run_as(const char *ad, const char *mode) {
    const char *av[] = { "config", "--sinama", ad, mode, 0 };
    int st = -1, pid = spawn("/disk/fat0/bin/config.elf", av);
    return pid > 0 && wait_pid(pid, &st) == pid ? st : -1;
}

static int refused(int r) { int ok = r < 0 && errno == EPERM; errno = 0; return ok; }
static int no_open(const char *p, int flags) { int fd = open(p, flags); if (fd >= 0) close(fd); return refused(fd); }

static int try_port(int port) {
    struct sockaddr_in a;
    net_addr(&a, 0, port);
    int s = socket(AF_INET, SOCK_STREAM, 0), r = bind(s, (struct sockaddr *)&a, sizeof(a)), e = errno;
    close(s);
    errno = e;
    return r;
}

/* Test hesabının oturumunda çalışır. Yönetici ile standart hesabın oturumu aynı sınırlara uyar */
static void session_checks(const char *ad) {
    char dir[ZX_PATH_MAX], me[ZX_USER_MAX], mine[64], copy[64];
    const char *oth = strcmp(ad, "sinama-a") ? "sinama-a" : "sinama-b";
    struct stat st;
    app_check(hesap_login(ad) == 0 && sec_user(me, sizeof(me)) == 0 && !strcmp(me, ad) && !strcmp(getenv("USER"), ad) &&
              !(sec_caps() & (ZX_CAP_USERS | ZX_CAP_NETWORK | ZX_CAP_SYSFILES | ZX_CAP_CONTROL)) && (sec_caps() & ZX_CAP_ACCOUNT), "hesap: oturum acildi, yetkiler birakildi");
    app_check(refused(sec_login(HESAP_SYSTEM, ZX_CAP_ALL)) && refused(sec_login("baskasi", ZX_CAP_ALL)) && refused(sec_attempt(HESAP_SYSTEM, 1)),
              "hesap: oturum baska kullaniciya gecemez, deneme sayacini silemez");
    snprintf(mine, sizeof(mine), "/disk/fat0/cfg/parola/%s", ad);
    app_check(no_open("/disk/fat0/cfg/parola/system", O_RDONLY) && no_open("/disk/fat0/cfg/parola/system", O_CREAT | O_WRONLY) &&
              no_open(mine, O_RDONLY) && no_open(mine, O_CREAT | O_WRONLY) && refused(unlink(mine)) && refused(hesap_password(ad, "x")) &&
              no_open("/disk/fat0/cfg/parola", O_RDONLY) && no_open("/disk/fat0/cfg/users.cfg", O_WRONLY) && no_open("/disk/fat0/cfg/net.cfg", O_CREAT | O_WRONLY) &&
              no_open("/disk/fat0/cfg/uzak.cfg", O_CREAT | O_WRONLY) && no_open("/disk/fat0/cfg/giris.cfg", O_CREAT | O_WRONLY) &&
              no_open("/disk/fat0/cfg/console.cfg", O_CREAT | O_WRONLY) && console_lock_set(0) < 0 && refused(start("/disk/fat0/bin/conlock.elf")),
              "hesap: parola ozetleri (kendisininki de), hesap listesi ve ag ayari kapali");
    app_check(no_open("/disk/fat0/cfg/boot.cfg", O_RDONLY) && no_open("/disk/fat0/cfg/services.cfg", O_RDONLY) && no_open("/live/dmesg", O_RDONLY) &&
              no_open("/disk/fat0/var/log/boot.log", O_RDONLY) && no_open("/disk/fat0/var/a.txt", O_CREAT | O_WRONLY) && no_open("/disk/fat0/bin/ls.elf", O_WRONLY),
              "hesap: sistem ayarlari, loglar ve programlar kapali");
    app_check(no_open("/disk/fat0/users/system/desktop", O_RDONLY) && refused(stat("/disk/fat0/users/system/desktop", &st)) &&
              refused(chdir("/disk/fat0/users/system/desktop")) && refused(chdir("/disk/fat0/users/system")) && refused(rename("/disk/fat0/users/system", "/disk/fat0/users/x")),
              "hesap: baskasinin ev klasorune girilemez");
    app_check(refused(try_port(23)) && refused(try_port(80)) && refused(try_port(2121)) && try_port(8095) == 0,
              "hesap: sistem hizmetlerinin portlari dinlenemez");
    app_check(sec_data_dir(dir, sizeof(dir)) == 0 && strstr(dir, ad) && rmdir(dir) == 0, "hesap: programlarin veri klasoru kullaniciya ayri");
    app_check(refused(hesap_set_rol(oth, ROL_KULLANICI)) && refused(hesap_add("sinama-c", ROL_KULLANICI)) && refused(hesap_remove(oth)) &&
              refused(hesap_password(oth, "x")) && refused(hesap_set_auto(ad)), "hesap: oturum hesaplari yonetemez");

    /* Çalıştırma: bin ve kendi klasörü */
    char b[4096];
    snprintf(copy, sizeof(copy), "/disk/fat0/users/%s/sudo.elf", ad);
    int in = open("/disk/fat0/bin/systest.elf", O_RDONLY), out = creat(copy), r = 0;
    while (in >= 0 && out >= 0 && (r = read(in, b, sizeof(b))) > 0 && write(out, b, r) == r) { }
    close(in);
    close(out);
    const char *self[] = { copy, "child-caps", 0 };
    int s = -1, pid = spawn(copy, self);
    if (pid > 0) wait_pid(pid, &s);
    app_check(r == 0 && pid > 0 && s == 0 && unlink(copy) == 0, "hesap: kendi klasorunden calisir ama sudo.elf adi yetki kazandirmaz");
    app_check(refused(start("/disk/fat0/bin/init.elf")) && refused(start("/disk/fat0/bin/login.elf")) && refused(start("/disk/fat0/bin/httpd.elf")) &&
              refused(start("/disk/fat0/users/system/a.elf")) && refused(start("/disk/fat0/var/a.elf")), "hesap: servisler ve kendi yeri disindaki programlar calismaz");
    app_check(stat("/disk/fat0/bin/sudo.elf", &st) == 0 && (st.st_mode & ZX_S_ISUID) && (st.st_mode & 0777) == 0755 && sec_owner("/disk/fat0/bin/sudo.elf", me) == 0 &&
              !strcmp(me, HESAP_SYSTEM), "hesap: sudo.elf SUID ve system'in");
}

static int child_checks(const char *ad) {
    session_checks(ad);
    app_check(sudo("eski\n", "whoami", 0, 0, 0) == 1 && sudo("\n", "config", "--kok", 0, 0) == 1, "sudo: standart hesap kendi parolasiyla bile kullanamaz");
    app_check(hesap_password_own("yanlis", "x") < 0 && errno == EACCES && hesap_password_own("eski", "yeni parola") == 0, "hesap: kendi parolasini eskisini bilerek degistirir");
    return g_apptest_fail;
}

/* Yeni hesabın bütün klasörleri açılmış olmalı; siler */
static int home_gone(const char *ad) {
    static const char *const DIRS[] = { "/desktop", "/documents", "/downloads", "/music", "/pictures", "/videos", "/data", "" };
    char p[64];
    int ok = 1;
    for (int i = 0; i < 8; i++) {
        snprintf(p, sizeof(p), "/disk/fat0/users/%s%s", ad, DIRS[i]);
        ok = rmdir(p) == 0 && ok;
    }
    return ok;
}

/* sudo eliyle, system olarak çalışır */
static int root_checks(void) {
    char me[ZX_USER_MAX];
    app_check(sec_user(me, sizeof(me)) == 0 && !strcmp(me, HESAP_SYSTEM) && !strcmp(getenv("USER"), HESAP_SYSTEM) && !strcmp(getenv("HOME"), "/disk/fat0/users/system") &&
              !strcmp(getenv("PATH"), "/disk/fat0/bin") && !getenv("TUZAK") && (sec_caps() & ZX_CAP_USERS), "sudo: system kimligi, temiz ortam");
    app_check(hesap_add("sinama-c", ROL_KULLANICI) == 0 && hesap_password("sinama-c", "x") == 0 && hesap_remove("sinama-c") == 0 &&
              home_gone("sinama-c"), "sudo: hesap acar ve siler");
    return g_apptest_fail;
}

static int child_admin(const char *ad) {
    session_checks(ad);
    setenv("PATH", "/disk/fat0/users/sinama-b", 1);
    setenv("TUZAK", "1", 1);
    app_check(sudo("yanlis\n", "whoami", 0, 0, 0) == 1 && sudo("", "whoami", 0, 0, 0) == 1, "sudo: yanlis ve bos parola reddedilir");
    app_check(sudo("b parolasi\n", "config", "--kok", 0, 0) == 0, "sudo: yonetici kendi parolasiyla system olarak calistirir");
    app_check(sudo("b parolasi\n", "/disk/fat0/users/sinama-b/x.elf", 0, 0, 0) == 2 && sudo("b parolasi\n", "version", 0, 0, 0) == 0 && sudo("b parolasi\n", "../a", 0, 0, 0) == 2,
              "sudo: yalnizca bin icindeki programlar ve kernel komutlari");
    app_check(hesap_password_own("b parolasi", "") < 0 && errno == HESAP_EKEEP && refused(sec_login(HESAP_SYSTEM, ZX_CAP_ALL)), "sudo: yonetici parolasiz kalamaz, oturum yetkisiz surer");
    return g_apptest_fail;
}

static int self_test(void) {
    static const char HEX[] = "0123456789abcdef";
    uint8_t d[SHA256_LEN];
    char text[SHA256_LEN * 2 + 1], v[VALUE_MAX];
    sha256_t c;
    #define HEXED(want) ({ for (int i = 0; i < SHA256_LEN; i++) { text[i * 2] = HEX[d[i] >> 4]; text[i * 2 + 1] = HEX[d[i] & 15]; } text[64] = '\0'; !strcmp(text, want); })
    sha256_init(&c);
    sha256_add(&c, "abc", 3);
    sha256_end(&c, d);
    int ok = HEXED("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    sha256_init(&c);
    for (int i = 0; i < 1000; i++) sha256_add(&c, "aaaaaaaaaa", 10);
    sha256_end(&c, d);
    ok = ok && HEXED("27dd1f61b867b6a0f6e9d8a41c43231de52107e53ae424de8f847b821db4b711");
    app_check(ok, "config: SHA-256 bilinen ozetler");
    hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d);      /* RFC 4231, 2. örnek */
    ok = ok && d[0] == 0x5b && d[1] == 0xdc && d[2] == 0xc1 && d[31] == 0x43 && d[30] == 0x38;
    pbkdf2_sha256("password", (const uint8_t *)"salt", 4, 2, d);
    ok = HEXED("ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    pbkdf2_sha256("passwordPASSWORDpassword", (const uint8_t *)"saltSALTsaltSALTsaltSALTsaltSALTsalt", 36, 4096, d);
    ok = ok && HEXED("348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1");
    app_check(ok, "config: PBKDF2 bilinen ozetler");

    app_check(hesap_name_ok("ali") && hesap_name_ok("a-1_b") && !hesap_name_ok("") && !hesap_name_ok("1ali") && !hesap_name_ok("Ali") && !hesap_name_ok("a/b") &&
              !hesap_name_ok("..") && !hesap_name_ok("onaltiharfuzunad"), "hesap: ad kurallari");
    hesap_t list[HESAP_MAX], me;
    int before = hesap_list(list, HESAP_MAX);
    app_check(before >= 1 && !strcmp(list[0].ad, HESAP_SYSTEM) && list[0].rol == ROL_SYSTEM && hesap_me(&me) == 0 && !strcmp(me.ad, HESAP_SYSTEM),
              "hesap: system hesabi hep var");
    hesap_remove("sinama-a");                                /* yarıda kalmış önceki sınama */
    hesap_remove("sinama-b");
    int had = hesap_has_password(HESAP_SYSTEM), alone = before == 1, direct = hesap_direct(HESAP_SYSTEM);
    if (!had) app_check(hesap_add("sinama-a", ROL_KULLANICI) < 0 && errno == HESAP_ENEED && hesap_password(HESAP_SYSTEM, "gecici") == 0,
                        "hesap: system parolasizken ikinci hesap acilmaz");
    int lock = console_lock();
    ok = !lock && console_lock_set(1) == 0 && console_lock() == 1 && console_lock_set(0) == 0 && console_lock() == 0;
    app_check(ok, "konsol: kilit varsayilan kapali, acilip kapaniyor");
    unlink("/disk/fat0/cfg/console.cfg");
    app_check(hesap_add("sinama-a", ROL_KULLANICI) == 0 && hesap_add("sinama-b", ROL_YONETICI) == 0 && hesap_add("sinama-a", ROL_KULLANICI) < 0 &&
              errno == EEXIST && hesap_add("kotu ad", ROL_KULLANICI) < 0 && hesap_add("sinama-c", ROL_SYSTEM) < 0 && hesap_list(list, HESAP_MAX) == before + 2 &&
              hesap_find("sinama-b", &me) == 0 && me.rol == ROL_YONETICI, "hesap: ekleme, ayni ad ve gecersiz ad");
    app_check(!hesap_has_password("sinama-a") && hesap_check("sinama-a", "") && !hesap_check("sinama-a", "x") && hesap_password("sinama-a", "eski") == 0 &&
              hesap_has_password("sinama-a") && hesap_check("sinama-a", "eski") && !hesap_check("sinama-a", "Eski") && !hesap_check("sinama-a", "") &&
              !hesap_check("yok", ""), "hesap: parola");
    app_check(hesap_password(HESAP_SYSTEM, "") < 0 && errno == HESAP_EKEEP && hesap_direct(HESAP_SYSTEM) == direct && !hesap_check("sinama-b", "") &&
              hesap_password("sinama-b", "b parolasi") == 0 && !hesap_direct(HESAP_SYSTEM) && !hesap_remote(HESAP_SYSTEM, "gecici"),
              "hesap: system parolasiz kalamaz; parolali yonetici varken dogrudan acilmaz");
    app_check(run_as("sinama-a", "standart") == 0 && hesap_check("sinama-a", "yeni parola"), "hesap: standart hesabin sinirlari");
    app_check(run_as("sinama-b", "yonetici") == 0, "hesap: yonetici yalnizca sudo ile");
    int real = 1 << 30, fake = 1 << 30;                      /* en kısası: araya giren görev ölçümü bozmasın */
    ok = 1;
    for (int i = 0; i < 3; i++) {
        int t0 = uptime_ms(), t1, t2;
        hesap_check("sinama-a", "x");
        t1 = uptime_ms();
        ok = !hesap_remote("olmayan", "x") && !hesap_remote(HESAP_SYSTEM, "x") && ok;
        t2 = uptime_ms();
        if (t1 - t0 < real) real = t1 - t0;
        if (t2 - t1 < fake) fake = t2 - t1;
    }
    app_check(ok && fake >= real, "hesap: olmayan hesabin reddi de parola hesabi kadar surer");
    ok = 1;
    for (int i = 0; i < 5; i++) ok = hesap_try("sinama-a", "x") == 0 && ok;
    ok = ok && hesap_try("sinama-a", "yeni parola") < 0;
    sleep(5100);
    app_check(ok && hesap_try("sinama-a", "yeni parola") == 1, "hesap: bes yanlistan sonra dogru parola da bekletilir");
    int fd = open("/disk/fat0/cfg/parola/sinama-a", O_WRONLY | O_TRUNC);
    ok = fd >= 0 && write(fd, "1 999999999 00 00\n", 18) == 18;
    if (fd >= 0) close(fd);
    app_check(ok && !hesap_check("sinama-a", "") && !hesap_check("sinama-a", "yeni parola"), "hesap: bozuk parola dosyasi hicbir parolayi kabul etmez");
    app_check(hesap_set_rol("sinama-a", ROL_YONETICI) == 0 && hesap_find("sinama-a", &me) == 0 && me.rol == ROL_YONETICI && hesap_set_rol(HESAP_SYSTEM, ROL_KULLANICI) < 0 &&
              hesap_remove(HESAP_SYSTEM) < 0, "hesap: tur degisir, system degistirilemez");
    ok = hesap_remove("sinama-a") == 0 && hesap_remove("sinama-b") == 0 && hesap_list(list, HESAP_MAX) == before && !hesap_has_password("sinama-a");
    ok = home_gone("sinama-a") && home_gone("sinama-b") && ok;
    if (!had) ok = hesap_password(HESAP_SYSTEM, "") == (alone ? 0 : -1) && ok;
    app_check(ok, "hesap: silinince parola da gider, ev klasoru kalir");

    net_cfg_t n = { 0, "192.168.1.50", "255.255.255.0", "192.168.1.1", "" }, saved;
    app_check(!net_cfg_check(&n) && (strcpy(n.gateway, "10.0.0.1"), net_cfg_check(&n)) && (strcpy(n.gateway, ""), !net_cfg_check(&n)) &&
              (strcpy(n.ip, "192.168.1.255"), net_cfg_check(&n)) && (strcpy(n.ip, ""), net_cfg_check(&n)) && (n.dhcp = 1, !net_cfg_check(&n)), "config: sabit adres denetimi");
    app_check(net_cfg_load(&saved) == 0 && find("ses.duzey") && !find("yok") && set_volume("101") && set_volume("5x") && set_volume("") && set_mute("belki") &&
              set_mode("hicbiri") && set_ip("1.2.3") && set_telnet("belki") && set_auto("olmayan") && get_auto(v) == 0 && get_volume(v) == 0, "config: gecersiz deger reddedilir");
    int was = atoi(v);
    ok = !set_volume("35") && get_volume(v) == 0 && !strcmp(v, "35");
    snprintf(v, sizeof(v), "%d", was);
    app_check(ok && !set_volume(v) && get_volume(text) == 0 && !strcmp(v, text), "config: deger degisiyor ve geri okunuyor");

    char first[VALUE_MAX], line[PATH_MAX + 64], cwd[PATH_MAX];
    get_host(first);
    ok = set_host("Kotu Ad") && set_host("a-") && !set_host("sinama-pc") && get_host(v) == 0 && !strcmp(v, "sinama-pc");
    getcwd(cwd, sizeof(cwd));
    if (getenv("HOME")) chdir(getenv("HOME"));
    shell_prompt(line, sizeof(line));
    app_check(ok && !strcmp(line, "system@sinama-pc:~# ") && !set_host(first), "config: makine adi ve istem");
    chdir(cwd);
    get_auto(first);
    ok = !set_auto(HESAP_SYSTEM) && get_auto(v) == 0 && !strcmp(v, HESAP_SYSTEM) && !set_auto("-") && get_auto(v) == 0 && !strcmp(v, "-");
    app_check(ok && !set_auto(first), "config: otomatik giris hesabi degisiyor ve kaldiriliyor");

    char *w[] = { "echo", "a", ">", "/disk/fat0/var/ayar.txt" }, *w2[] = { "echo", "a" }, arg[REDIR_ARG];
    int cnt = 4, two = 2;
    fd = redir_open(w, &cnt);
    ok = fd >= 0 && cnt == 2 && write(fd, "bir", 3) == 3;
    close(fd);
    w[2] = ">>"; cnt = 4;
    fd = redir_open(w, &cnt);
    ok = ok && fd >= 0 && write(fd, "iki", 3) == 3;
    close(fd);
    fd = open(w[3], O_RDONLY);
    ok = ok && read(fd, text, 16) == 6 && !strncmp(text, "biriki", 6);
    close(fd);
    unlink(w[3]);
    redir_arg(arg, 7, 9);
    app_check(ok && redir_open(w2, &two) == REDIR_NONE && !strcmp(arg, "7:9"), "config: > ve >> ile dosyaya yazma");
    static const char *const KEYS[] = { "Settings", "%s deleted.", "no such text here" };
    static const char *const LANG_TR[] = { "Ayarlar", "%s silindi.", "no such text here" };
    lang_code();
    setenv("LANG", "tr", 1);
    lang_refresh();
    ok = 1;
    errno = EBUSY;
    for (int i = 0; i < 3; i++) ok &= !strcmp(tr(KEYS[i]), LANG_TR[i]);
    app_check(ok && errno == EBUSY, "config: Turkce metinler dosyadan, olmayan metin Ingilizce kalir");
    setenv("LANG", "../en", 1);
    int safe = !strcmp(lang_code(), "tr");
    lang_refresh();
    setenv("LANG", "en", 1);
    lang_refresh();
    app_check(safe && !strcmp(lang_code(), "en") && tr(KEYS[0]) == KEYS[0], "config: Ingilizceye donus");
    unsetenv("LANG");
    app_check(lang_pair_ok("%s: %-5d%%", "%% %s, %d") && !lang_pair_ok("%s", "%d") && !lang_pair_ok("a", "%s") && !lang_pair_ok("%s %s", "%s") && lang_pair_ok("a", "b"),
              "config: bicimi uymayan ceviri kullanilmaz");
    char now[4];
    strcpy(now, lang_code());
    app_check(lang_set("xx") < 0 && errno == EINVAL && lang_set("tr") == 0 && (lang_refresh(), !strcmp(tr("Settings"), "Ayarlar")) &&
              lang_set(now) == 0 && (lang_refresh(), !strcmp(lang_code(), now)), "config: sistemin dili dosyada saklanir");
    app_check(redir_hidden("Parola: \033[8m", 12, 0) && redir_hidden("abc", 3, 1) && !redir_hidden("\033[28m\n", 6, 1) && !redir_hidden("\033[31m", 5, 0),
              "config: parola sorulurken girdi gizlenir");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "test")) return self_test();
    if (argc == 2 && !strcmp(argv[1], "--kok"))    return root_checks();
    if (argc == 4 && !strcmp(argv[1], "--sinama")) return !strcmp(argv[3], "standart") ? child_checks(argv[2]) : child_admin(argv[2]);
    if (argc < 2) return list_all();
    if (!strcmp(argv[1], "user") || !strcmp(argv[1], "kullanici")) return accounts(argc - 2, argv + 2);

    const setting_t *s = find(argv[1]);
    char v[VALUE_MAX];
    if (!s || argc > 3) { printf(tr("config: %s: no such setting. List: config\n"), argv[1]); return 2; }
    if (argc == 3) {
        const char *bad = s->set(argv[2]);
        if (bad) { printf("config: %s: %s\n", s->key, bad); return 1; }
    }
    if (s->get(v) < 0) return 1;
    printf("%s = %s\n", s->key, v);
    return 0;
}
