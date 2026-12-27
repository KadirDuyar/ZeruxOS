/* sectest — yetkisi olmayan bir programın reddedildiğini sınar.
 * systest (bütün yetkilere sahip) başlatır; sectest'in kendi izni olmadığından hiçbir
 * yetkisi olmamalıdır. Çıkış kodu = başarısız test sayısı. */
#include "apptest.h"
#include "errno.h"
#include "string.h"
#include "syscall.h"
#include "sys/stat.h"
#include "zwin.h"

#define FAT  "/disk/fat0"
#define DATA FAT "/data"
#define DIR  DATA "/sectest"
#define MINE DIR "/a.txt"

/* Çağrı -1 ve EPERM ile dönmeli */
static int refused(int r) {
    int ok = r < 0 && errno == EPERM;
    errno = 0;
    return ok;
}

static int no_open(const char *path, int flags) {
    int fd = open(path, flags), ok = refused(fd);
    if (fd >= 0) close(fd);
    return ok;
}

static int run(const char *const *av) {
    int st = -1, pid = spawnvp(av[0], (const char **)av);
    return pid > 0 && wait_pid(pid, &st) == pid ? st : -1000;
}

/* Her programın kendi klasörü var; başkasınınkine giremez. data/aurora/gizli.txt'yi systest hazırlar. */
static void test_data(void) {
    static const char *const other[] = { DATA "/aurora/gizli.txt", DATA "/AURORA/gizli.txt", FAT "/DATA/aurora/GIZLI.TXT",
                                         "../aurora/gizli.txt", DIR "/../aurora/./gizli.txt", DATA "/aurora", DATA "/aurora/yok.txt",
                                         DATA "/sectest2", DATA "/sectes", DATA };
    char dir[64], b[8];
    struct stat st;
    int fd, ok = 1;
    app_check(sec_data_dir(dir, sizeof(dir)) == 0 && !strcmp(dir, DIR) && sec_data_dir(dir, sizeof(dir)) == 0 && chdir(DIR) == 0,
              "veri: programin kendi klasoru var");
    app_check(sec_data_dir(dir, 5) < 0 && errno == ERANGE && syscall3(ZX_SYS_SEC, ZX_SEC_DATA_DIR, 0x100000, 64) == -EFAULT,
              "veri: kucuk ve gecersiz tampon reddediliyor");
    fd = open("a.txt", O_CREAT | O_WRONLY);
    ok = fd >= 0 && write(fd, "zerux", 5) == 5 && close(fd) == 0 && rename("a.txt", "b.txt") == 0 && mkdir("alt") == 0 &&
         rename("b.txt", "alt/b.txt") == 0 && (fd = open("alt/b.txt", O_RDONLY)) >= 0;
    ok = ok && read(fd, b, sizeof(b)) == 5 && close(fd) == 0 && unlink("alt/b.txt") == 0 && rmdir("alt") == 0;
    app_check(ok, "veri: kendi klasorunde yazma, okuma, tasima, silme serbest");

    ok = 1;
    errno = 0;
    for (int i = 0; i < (int)(sizeof(other) / sizeof(other[0])); i++) {
        if (no_open(other[i], O_RDONLY) && no_open(other[i], O_CREAT | O_WRONLY) && refused(unlink(other[i])) &&
            refused(mkdir(other[i])) && refused(rmdir(other[i]))) continue;
        printf("       acik kalan yol: %s\n", other[i]);
        ok = 0;
    }
    app_check(ok, "veri: baska programin klasoru hicbir yazilisla acilmaz");
    app_check(refused(stat(DATA "/aurora/gizli.txt", &st)) && refused(stat(DATA "/aurora/yok.txt", &st)) && refused(chdir(DATA "/aurora")) &&
              refused(spawnvp(other[0], (const char **)other)) && open(FAT "/data./aurora/gizli.txt", O_RDONLY) < 0,
              "veri: baskasinin hangi dosyalari oldugu da ogrenilemez");
    fd = open("a.txt", O_CREAT | O_WRONLY);
    if (fd >= 0) close(fd);
    app_check(refused(rename("a.txt", DATA "/aurora/b.txt")) && refused(rename(DATA "/aurora/gizli.txt", "b.txt")) &&
              refused(rename(DATA "/aurora", DIR "/calinti")) && refused(rename(DIR, FAT "/eski")), "veri: baskasina ve baskasindan tasinamaz");
    app_check(no_open(FAT "/yeni.txt", O_CREAT | O_WRONLY) && no_open(FAT "/index.html", O_RDWR) && no_open(FAT "/index.html", O_TRUNC) &&
              refused(unlink(FAT "/index.html")) && refused(mkdir(FAT "/yeni")) && refused(rename("a.txt", FAT "/a.txt")),
              "veri: diskin geri kalanina yazilamaz");
    app_check((fd = open(FAT "/index.html", O_RDONLY)) >= 0 && close(fd) == 0 && stat(FAT "/index.html", &st) == 0, "veri: ortak dosyalar okunabilir");
    unlink("a.txt");
    chdir(FAT "/bin");
}

int main(int argc, char **argv) {
    static const char *const caps[] = { "systest", "child-caps", 0 };
    if (argc > 1 && !strcmp(argv[1], "wait")) for (;;) sleep(100);
    if (argc > 1 && !strcmp(argv[1], "exec")) { execvp(caps[0], (const char **)caps); return 100; }

    char cmd[24];
    app_check(sec_caps() == 0, "yetki: yetkili programin baslattigi izinsiz program yetkisiz");
    app_check(refused(sec_login("system", ZX_CAP_ALL)) && refused(sec_login("baskasi", 0)) && no_open(FAT "/cfg/parola/system", O_CREAT | O_WRONLY) &&
              no_open(FAT "/cfg/users.cfg", O_CREAT | O_WRONLY) && sec_caps() == 0, "yetki: izinsiz program baska kullaniciya gecemez, hesaplara dokunamaz");

    test_data();
    app_check(no_open("/live/ctl", O_WRONLY) && no_open("/live/ctl", O_RDONLY), "yetki: /live/ctl acilamaz");
    app_check(no_open("/wire/kbd", O_RDONLY) && no_open("/wire/kbd", O_WRONLY), "yetki: klavye aygiti acilamaz");
    app_check(no_open("/wire/serial0", O_WRONLY), "yetki: seri konsola yazilamaz");
    app_check(no_open("/live/pcap", O_RDONLY), "yetki: ag paketleri okunamaz");
    int snd = open("/live/sound", O_RDWR);
    app_check(snd >= 0 && read(snd, cmd, 8) == 8 && write(snd, "volume 1", 8) < 0 && errno == EACCES, "yetki: ses durumu okunur, duzeyi degistirilemez");
    if (snd >= 0) close(snd);
    chdir(FAT "/bin");
    app_check(no_open(FAT "/cfg/login.cfg", O_RDONLY) && no_open(FAT "/CFG/Login.Cfg", O_RDONLY) &&
              no_open("../cfg/./login.cfg", O_RDONLY) && no_open(FAT "/cfg/LOGIN~1.CFG", O_RDONLY),
              "yetki: parola dosyasi hicbir yazilisla okunamaz");

    app_check(no_open("hello.elf", O_WRONLY) && no_open("yeni.elf", O_CREAT | O_WRONLY) &&
              no_open(FAT "/BIN/yeni.elf", O_CREAT | O_RDONLY) && no_open("hello.elf", O_TRUNC), "yetki: bin icine yazilamaz");
    app_check(refused(creat_fat0(FAT "/bin/yeni.elf")) && refused(mkdir("yeni")) && refused(unlink("hello.elf")) &&
              refused(rename("hello.elf", FAT "/calinti.elf")) && refused(rmdir(FAT "/cfg")) && refused(rename(FAT "/bin", FAT "/eski")),
              "yetki: bin ve cfg icinde silme, adlandirma, dizin acma yok");
    int fd = open(MINE, O_CREAT | O_WRONLY);
    if (fd >= 0) close(fd);
    app_check(fd >= 0 && refused(rename(MINE, FAT "/bin/terminal2.elf")) && refused(rename(MINE, FAT "/cfg/boot.cfg")),
              "yetki: kendi dosyasini bin ya da cfg icine tasiyamaz");
    app_check(unlink(MINE) == 0, "yetki: kendi dosyasini siler");
    app_check((fd = open("hello.elf", O_RDONLY)) >= 0 && close(fd) == 0 &&
              (fd = open(FAT "/cfg/theme.cfg", O_RDONLY)) >= 0 && close(fd) == 0, "yetki: programlar ve tema okunabilir");

    static const char *const again[] = { "sectest", "exec", 0 }, *const victim[] = { "sectest", "wait", 0 };
    app_check(run(caps) == 0, "yetki: yetkili programi baslatmak yetki kazandirmaz");
    app_check(run(again) == 0, "yetki: execve ile yetkili programa donusmek yetki kazandirmaz");

    static const char *const root[] = { "sudo", "systest", "child-caps", 0 };
    app_check(run(root) == 0 && no_open(FAT "/cfg/boot.cfg", O_RDONLY) && no_open("/live/dmesg", O_RDONLY) && refused(sec_attempt("system", 1)),
              "yetki: system'in yetkisiz programi sudo ile de yetki kazanamaz");

    /* Terminalin ara işlemi verilen kernel komutunu çalıştırır; izinsiz çağıran için çalıştırmamalı */
    int st = -1, pid = spawnvp("sectest", (const char **)victim);
    snprintf(cmd, sizeof(cmd), "kill %d", pid);
    const char *const deputy[] = { "terminal", "--exec", "0", "1", "-", cmd, 0 };
    app_check(pid > 0 && run(deputy) == 1 && wait_nohang(pid, &st) == 0, "yetki: terminal eliyle kernel komutu calistirilamaz");
    app_check(kill_pid(pid) == 0 && wait_pid(pid, &st) == pid && st != 0, "yetki: kendi cocugunu sonlandirabilir");
    app_check(refused(kill_pid(getppid())), "yetki: baskasinin programini sonlandiramaz");
    app_check(kill_pid(1) < 0 && errno == ESRCH && kill_pid(0) < 0 && kill_pid(-1) < 0, "yetki: kernel gorevi sonlandirilamaz");

    int foreign = argc > 1 ? atoi(argv[1]) : -1, mine = zwin_open("Kendi", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL);
    app_check(refused(zwin_focus(foreign)) && refused(zwin_minimize(foreign, 1)) && refused(zwin_raise(foreign)) && refused(zwin_set_state(foreign, ZX_WIN_STATE_MAXIMIZED)) &&
              mine >= 0 && zwin_raise(mine) == 0, "yetki: baskasinin penceresi one getirilemez, kucultulemez");
    zwin_destroy(mine);
    app_check(refused(zwin_open("Sahte", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_TASKBAR)) &&
              refused(zwin_open("Sahte", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_DESKTOP)),
              "yetki: gorev cubugu ve masaustu katmaninda pencere acilamaz");
    int win = zwin_open("Normal", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL);
    app_check(win >= 0 && refused(zwin_set_layer(win, ZX_WIN_LAYER_TASKBAR)), "yetki: acik pencere sistem katmanina gecemez");
    if (win >= 0) zwin_destroy(win);
    return g_apptest_fail;
}
