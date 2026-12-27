/* =============================================================================
 * ayar — bütün ayarlar terminalden (Ayarlar uygulamasıyla aynı dosyalar, aynı kod)
 * =============================================================================
 *   ayar                              ayarları, değerlerini ve dosyalarını listeler
 *   ayar ses.duzey                    tek değer
 *   ayar ses.duzey 40                 değiştirir, hemen uygular, sonraki açılış için saklar
 *   ayar kullanici                    hesaplar
 *   ayar kullanici ekle AD [yonetici]
 *   ayar kullanici sil AD
 *   ayar kullanici tur AD kullanici|yonetici
 *   ayar kullanici parola [AD]        parolayı sorar; boş parola parolayı kaldırır
 *   ayar test                         denetim (systest çağırır)
 *
 * Yetki programda değil dosyadadır: standart hesap ağ ayarını ve başkasının hesabını değiştiremez.
 * Çıkış kodu: 0 oldu, 1 olmadı, 2 yanlış kullanım.
 */
#include "apptest.h"
#include "errno.h"
#include "hesap.h"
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
    const char *key, *values, *file;
    int (*get)(char *out);                                   /* 0 | -1 */
    const char *(*set)(const char *value);                   /* NULL: oldu, yoksa neden olmadığı */
} setting_t;

static const char *why(int r) { return r == 0 ? 0 : errno == EPERM || errno == EACCES ? "yetkiniz yok; yonetici hesabi gerekir" : strerror(errno); }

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
    strcpy(out, v.mute ? "evet" : "hayir");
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
    if (!n || n > 3 || s[n] || atoi(s) > 100) return "0-100 arasi bir sayi yazin";
    return keep_sound(sound_volume(atoi(s)));
}

static const char *set_mute(const char *s) {
    int on = !strcmp(s, "evet");
    return on || !strcmp(s, "hayir") ? keep_sound(sound_mute(on)) : "evet ya da hayir yazin";
}

/* ── Ağ ─────────────────────────────────────────────────────────────────── */

static int get_net(char *out, int which) {
    net_cfg_t c;
    net_cfg_load(&c);
    const char *v = which == 0 ? (c.dhcp ? "otomatik" : "sabit") : which == 1 ? c.ip : which == 2 ? c.mask : which == 3 ? c.gateway : c.dns;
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
        c.dhcp = !strcmp(s, "otomatik");
        if (!c.dhcp && strcmp(s, "sabit")) return "otomatik ya da sabit yazin";
        if (!c.dhcp && !c.mask[0]) strcpy(c.mask, "255.255.255.0");
    } else {
        int none = !strcmp(s, "-");
        if (!none && net_parse_ip(s, &addr) < 0) return "adres 192.168.1.50 biciminde olmali (- siler)";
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

/* Yeni ayar: tabloya bir satır */
static const setting_t SETTINGS[] = {
    { "ses.duzey",   "0-100",          "cfg/sound.cfg", get_volume, set_volume },
    { "ses.sessiz",  "evet|hayir",     "cfg/sound.cfg", get_mute,   set_mute },
    { "ag.adres",    "otomatik|sabit", "cfg/net.cfg",   get_mode,   set_mode },
    { "ag.ip",       "adres",          "cfg/net.cfg",   get_ip,     set_ip },
    { "ag.maske",    "adres",          "cfg/net.cfg",   get_mask,   set_mask },
    { "ag.gecit",    "adres|-",        "cfg/net.cfg",   get_gw,     set_gw },
    { "ag.dns",      "adres|-",        "cfg/net.cfg",   get_dns,    set_dns },
};
#define COUNT ((int)(sizeof(SETTINGS) / sizeof(SETTINGS[0])))

static const setting_t *find(const char *key) {
    for (int i = 0; i < COUNT; i++) if (!strcmp(SETTINGS[i].key, key)) return &SETTINGS[i];
    return 0;
}

static int list_all(void) {
    printf("%-12s %-16s %-16s %s\n", "AYAR", "DEGER", "SECENEKLER", "DOSYA (/disk/fat0/)");
    for (int i = 0; i < COUNT; i++) {
        char v[VALUE_MAX] = "?";
        SETTINGS[i].get(v);
        printf("%-12s %-16s %-16s %s\n", SETTINGS[i].key, v, SETTINGS[i].values, SETTINGS[i].file);
    }
    printf("\nDegistirmek icin: ayar ses.duzey 40    Hesaplar: ayar kullanici\n");
    return 0;
}

/* ── Hesaplar ───────────────────────────────────────────────────────────── */

/* Ekranda göstermeden bir satır okur. Uzunluk | -1 */
static int ask_password(const char *prompt, char *out) {
    char c;
    int n = 0, r;
    printf("%s\033[8m", prompt);
    while ((r = read(STDIN, &c, 1)) == 1 && c != '\n') if (n < HESAP_PASS_MAX) out[n++] = c;
    printf("\033[28m\n");
    if (r != 1 || n >= HESAP_PASS_MAX) { if (n >= HESAP_PASS_MAX) printf("Parola en cok %d karakter olabilir.\n", HESAP_PASS_MAX - 1); return -1; }
    out[n] = '\0';
    return n;
}

static int change_password(const char *ad) {
    char old[HESAP_PASS_MAX], new1[HESAP_PASS_MAX], new2[HESAP_PASS_MAX];
    hesap_t me, h;
    if (hesap_me(&me) < 0 || hesap_find(ad ? ad : me.ad, &h) < 0) { printf("ayar: %s: boyle bir hesap yok\n", ad ? ad : "?"); return 1; }
    if (!strcmp(me.ad, h.ad) && hesap_has_password(h.ad)) {
        if (ask_password("Su anki parola: ", old) < 0) return 1;
        if (!hesap_check(h.ad, old)) { sleep(1000); printf("Parola yanlis.\n"); return 1; }
    }
    if (ask_password("Yeni parola (bos: parolasiz): ", new1) < 0 || ask_password("Yeniden: ", new2) < 0) return 1;
    if (strcmp(new1, new2)) { printf("Parolalar ayni degil, degistirilmedi.\n"); return 1; }
    const char *bad = why(hesap_password(h.ad, new1));
    if (bad) printf("ayar: %s\n", bad);
    else     printf("%s: %s\n", h.ad, new1[0] ? "parola degistirildi" : "parola kaldirildi");
    return bad != 0;
}

static int accounts(int argc, char **argv) {
    const char *cmd = argc > 0 ? argv[0] : "", *ad = argc > 1 ? argv[1] : 0;
    if (!argc) {
        hesap_t list[HESAP_MAX], me;
        int n = hesap_list(list, HESAP_MAX), known = hesap_me(&me) == 0;
        printf("  %-16s %-10s %s\n", "HESAP", "TUR", "PAROLA");
        for (int i = 0; i < n; i++)
            printf("%c %-16s %-10s %s\n", known && !strcmp(me.ad, list[i].ad) ? '*' : ' ', list[i].ad, hesap_rol_text(list[i].rol),
                   !hesap_can_see(list[i].ad) ? "-" : hesap_has_password(list[i].ad) ? "var" : "yok");
        printf("\nayar kullanici ekle AD [yonetici] | sil AD | tur AD kullanici|yonetici | parola [AD]\n");
        return 0;
    }
    int r = -2;
    if (!strcmp(cmd, "parola") && argc <= 2) return change_password(ad);
    if (!strcmp(cmd, "ekle") && ad && argc <= 3) r = hesap_add(ad, argc > 2 ? hesap_rol_of(argv[2]) : ROL_KULLANICI);
    if (!strcmp(cmd, "sil") && argc == 2)        r = hesap_remove(ad);
    if (!strcmp(cmd, "tur") && argc == 3)        r = hesap_set_rol(ad, hesap_rol_of(argv[2]));
    if (r == -2) { printf("Kullanim: ayar kullanici [ekle AD [yonetici] | sil AD | tur AD kullanici|yonetici | parola [AD]]\n"); return 2; }
    if (r == 0) {
        printf("%s: tamam%s\n", ad, !strcmp(cmd, "sil") ? "; dosyalari /disk/fat0/users icinde kaldi" :
               !strcmp(cmd, "ekle") ? "; parola icin: ayar kullanici parola AD" : "");
        return 0;
    }
    printf("ayar: %s: %s\n", ad, errno == EINVAL ? "ad a-z ile baslar, a-z 0-9 _ - icerir, en cok 15 harf; tur kullanici ya da yonetici" :
           errno == EEXIST ? "bu hesap zaten var" : errno == ENOENT ? "boyle bir hesap yok" : errno == EBUSY ? "oturum acik olan hesap degistirilemez" : why(-1));
    return 1;
}

/* ── Test ───────────────────────────────────────────────────────────────── */

static int run_as(const char *ad, const char *mode) {
    const char *av[] = { "ayar", "--sinama", ad, mode, 0 };
    int st = -1, pid = spawn("/disk/fat0/bin/ayar.elf", av);
    return pid > 0 && wait_pid(pid, &st) == pid ? st : -1;
}

static int refused(int r) { int ok = r < 0 && errno == EPERM; errno = 0; return ok; }
static int no_open(const char *p, int flags) { int fd = open(p, flags); if (fd >= 0) close(fd); return refused(fd); }

/* Test hesabının oturumunda çalışır: standart hesap neyi yapamaz, neyi yapabilir */
static int child_checks(const char *ad) {
    char dir[ZX_PATH_MAX], me[ZX_USER_MAX];
    struct stat st;
    app_check(hesap_login(ad) == 0 && sec_user(me, sizeof(me)) == 0 && !strcmp(me, ad) && !strcmp(getenv("USER"), ad) &&
              !(sec_caps() & (ZX_CAP_USERS | ZX_CAP_NETWORK)) && (sec_caps() & ZX_CAP_ACCOUNT), "hesap: oturum acildi, yonetici yetkileri birakildi");
    app_check(refused(sec_login(HESAP_SYSTEM, ZX_CAP_ALL)) && refused(sec_login("baskasi", ZX_CAP_ALL)), "hesap: standart hesap baska kullaniciya gecemez");
    app_check(no_open("/disk/fat0/cfg/parola/system", O_RDONLY) && no_open("/disk/fat0/cfg/parola/system", O_CREAT | O_WRONLY) &&
              no_open("/disk/fat0/cfg/parola", O_RDONLY) && no_open("/disk/fat0/cfg/users.cfg", O_WRONLY) && no_open("/disk/fat0/cfg/net.cfg", O_CREAT | O_WRONLY),
              "hesap: baskasinin parolasi, hesap listesi ve ag ayari kapali");
    app_check(no_open("/disk/fat0/users/system/desktop", O_RDONLY) && refused(stat("/disk/fat0/users/system/desktop", &st)) &&
              refused(chdir("/disk/fat0/users/system/desktop")) && refused(rename("/disk/fat0/users/system", "/disk/fat0/users/x")),
              "hesap: baskasinin ev klasorune girilemez");
    app_check(sec_data_dir(dir, sizeof(dir)) == 0 && strstr(dir, ad) && rmdir(dir) == 0, "hesap: programlarin veri klasoru kullaniciya ayri");
    app_check(refused(hesap_set_rol("sinama-b", ROL_YONETICI)) && refused(hesap_add("sinama-c", ROL_YONETICI)) && refused(hesap_remove("sinama-b")) &&
              refused(hesap_password("sinama-b", "x")), "hesap: standart hesap hesaplari yonetemez");
    app_check(hesap_password(ad, "yeni parola") == 0 && hesap_check(ad, "yeni parola") && !hesap_check(ad, "eski"), "hesap: kendi parolasini degistirebilir");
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
    app_check(ok, "ayar: SHA-256 bilinen ozetler");
    pbkdf2_sha256("password", (const uint8_t *)"salt", 4, 2, d);
    ok = HEXED("ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    pbkdf2_sha256("passwordPASSWORDpassword", (const uint8_t *)"saltSALTsaltSALTsaltSALTsaltSALTsalt", 36, 4096, d);
    ok = ok && HEXED("348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1");
    app_check(ok, "ayar: PBKDF2 bilinen ozetler");

    app_check(hesap_name_ok("ali") && hesap_name_ok("a-1_b") && !hesap_name_ok("") && !hesap_name_ok("1ali") && !hesap_name_ok("Ali") && !hesap_name_ok("a/b") &&
              !hesap_name_ok("..") && !hesap_name_ok("onaltiharfuzunad"), "hesap: ad kurallari");
    hesap_t list[HESAP_MAX], me;
    int before = hesap_list(list, HESAP_MAX);
    app_check(before >= 1 && !strcmp(list[0].ad, HESAP_SYSTEM) && list[0].rol == ROL_SYSTEM && hesap_me(&me) == 0 && !strcmp(me.ad, HESAP_SYSTEM),
              "hesap: system hesabi hep var");
    hesap_remove("sinama-a");                                /* yarıda kalmış önceki sınama */
    hesap_remove("sinama-b");
    app_check(hesap_add("sinama-a", ROL_KULLANICI) == 0 && hesap_add("sinama-b", ROL_YONETICI) == 0 && hesap_add("sinama-a", ROL_KULLANICI) < 0 &&
              errno == EEXIST && hesap_add("kotu ad", ROL_KULLANICI) < 0 && hesap_add("sinama-c", ROL_SYSTEM) < 0 && hesap_list(list, HESAP_MAX) == before + 2 &&
              hesap_find("sinama-b", &me) == 0 && me.rol == ROL_YONETICI, "hesap: ekleme, ayni ad ve gecersiz ad");
    app_check(!hesap_has_password("sinama-a") && hesap_check("sinama-a", "") && !hesap_check("sinama-a", "x") && hesap_password("sinama-a", "eski") == 0 &&
              hesap_has_password("sinama-a") && hesap_check("sinama-a", "eski") && !hesap_check("sinama-a", "Eski") && !hesap_check("sinama-a", "") &&
              !hesap_check("yok", ""), "hesap: parola");
    app_check(run_as("sinama-a", "standart") == 0, "hesap: standart hesabin sinirlari");
    app_check(run_as("sinama-b", "yonetici") == 0, "hesap: yonetici hesaplari yonetir, system'e dokunamaz");
    int fd = open("/disk/fat0/cfg/parola/sinama-a", O_WRONLY | O_TRUNC);
    ok = fd >= 0 && write(fd, "1 999999999 00 00\n", 18) == 18;
    if (fd >= 0) close(fd);
    app_check(ok && !hesap_check("sinama-a", "") && !hesap_check("sinama-a", "yeni parola"), "hesap: bozuk parola dosyasi hicbir parolayi kabul etmez");
    app_check(hesap_set_rol("sinama-a", ROL_YONETICI) == 0 && hesap_find("sinama-a", &me) == 0 && me.rol == ROL_YONETICI && hesap_set_rol(HESAP_SYSTEM, ROL_KULLANICI) < 0 &&
              hesap_remove(HESAP_SYSTEM) < 0, "hesap: tur degisir, system degistirilemez");
    ok = hesap_remove("sinama-a") == 0 && hesap_remove("sinama-b") == 0 && hesap_list(list, HESAP_MAX) == before && !hesap_has_password("sinama-a");
    static const char *const DIRS[] = { "/desktop", "/muzik", "/data", "" };
    for (int k = 0; k < 2; k++) for (int i = 0; i < 4; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/disk/fat0/users/sinama-%c%s", 'a' + k, DIRS[i]);
        ok = rmdir(p) == 0 && ok;
    }
    app_check(ok, "hesap: silinince parola da gider, ev klasoru kalir");

    net_cfg_t n = { 0, "192.168.1.50", "255.255.255.0", "192.168.1.1", "" }, saved;
    app_check(!net_cfg_check(&n) && (strcpy(n.gateway, "10.0.0.1"), net_cfg_check(&n)) && (strcpy(n.gateway, ""), !net_cfg_check(&n)) &&
              (strcpy(n.ip, "192.168.1.255"), net_cfg_check(&n)) && (strcpy(n.ip, ""), net_cfg_check(&n)) && (n.dhcp = 1, !net_cfg_check(&n)), "ayar: sabit adres denetimi");
    app_check(net_cfg_load(&saved) == 0 && find("ses.duzey") && !find("yok") && set_volume("101") && set_volume("5x") && set_volume("") && set_mute("belki") &&
              set_mode("hicbiri") && set_ip("1.2.3") && get_volume(v) == 0, "ayar: gecersiz deger reddedilir");
    int was = atoi(v);
    ok = !set_volume("35") && get_volume(v) == 0 && !strcmp(v, "35");
    snprintf(v, sizeof(v), "%d", was);
    app_check(ok && !set_volume(v) && get_volume(text) == 0 && !strcmp(v, text), "ayar: deger degisiyor ve geri okunuyor");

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
    app_check(ok && redir_open(w2, &two) == REDIR_NONE && !strcmp(arg, "7:9"), "ayar: > ve >> ile dosyaya yazma");
    app_check(redir_hidden("Parola: \033[8m", 12, 0) && redir_hidden("abc", 3, 1) && !redir_hidden("\033[28m\n", 6, 1) && !redir_hidden("\033[31m", 5, 0),
              "ayar: parola sorulurken girdi gizlenir");
    return g_apptest_fail != 0;
}

static int child_admin(const char *ad) {
    hesap_t h;
    app_check(hesap_login(ad) == 0 && (sec_caps() & ZX_CAP_USERS), "hesap: yonetici oturumu");
    app_check(hesap_add("sinama-c", ROL_KULLANICI) == 0 && hesap_password("sinama-c", "x") == 0 && hesap_remove("sinama-c") == 0 && hesap_find("sinama-c", &h) < 0 &&
              rmdir("/disk/fat0/users/sinama-c/desktop") == 0 && rmdir("/disk/fat0/users/sinama-c/muzik") == 0 && rmdir("/disk/fat0/users/sinama-c/data") == 0 &&
              rmdir("/disk/fat0/users/sinama-c") == 0, "hesap: yonetici hesap acar ve siler");
    app_check(refused(hesap_password(HESAP_SYSTEM, "x")) && refused(sec_login(HESAP_SYSTEM, ZX_CAP_ALL)) && no_open("/disk/fat0/users/system/a.txt", O_CREAT | O_WRONLY) &&
              hesap_remove(ad) < 0 && errno == EBUSY, "hesap: yonetici system hesabina ve kendi turune dokunamaz");
    return g_apptest_fail;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "test")) return self_test();
    if (argc == 4 && !strcmp(argv[1], "--sinama")) return !strcmp(argv[3], "standart") ? child_checks(argv[2]) : child_admin(argv[2]);
    if (argc < 2) return list_all();
    if (!strcmp(argv[1], "kullanici")) return accounts(argc - 2, argv + 2);

    const setting_t *s = find(argv[1]);
    char v[VALUE_MAX];
    if (!s || argc > 3) { printf("ayar: %s: boyle bir ayar yok. Liste: ayar\n", argv[1]); return 2; }
    if (argc == 3) {
        const char *bad = s->set(argv[2]);
        if (bad) { printf("ayar: %s: %s\n", s->key, bad); return 1; }
    }
    if (s->get(v) < 0) return 1;
    printf("%s = %s\n", s->key, v);
    return 0;
}
