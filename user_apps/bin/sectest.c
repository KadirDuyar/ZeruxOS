/* sectest — yetkisi olmayan bir programın reddedildiğini sınar.
 * systest (bütün yetkilere sahip) başlatır; sectest'in kendi izni olmadığından hiçbir
 * yetkisi olmamalıdır. Çıkış kodu = başarısız test sayısı. */
#include "apptest.h"
#include "errno.h"
#include "string.h"
#include "syscall.h"
#include "zwin.h"

#define FAT  "/disk/fat0"
#define MINE FAT "/sectest.tmp"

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

int main(int argc, char **argv) {
    static const char *const caps[] = { "systest", "child-caps", 0 };
    if (argc > 1 && !strcmp(argv[1], "wait")) for (;;) sleep(100);
    if (argc > 1 && !strcmp(argv[1], "exec")) { execvp(caps[0], (const char **)caps); return 100; }

    app_check(sec_caps() == 0, "yetki: yetkili programin baslattigi izinsiz program yetkisiz");

    app_check(no_open("/live/ctl", O_WRONLY) && no_open("/live/ctl", O_RDONLY), "yetki: /live/ctl acilamaz");
    app_check(no_open("/wire/kbd", O_RDONLY) && no_open("/wire/kbd", O_WRONLY), "yetki: klavye aygiti acilamaz");
    app_check(no_open("/live/pcap", O_RDONLY), "yetki: ag paketleri okunamaz");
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
    app_check(unlink(MINE) == 0, "yetki: korunmayan yere yazma serbest");
    app_check((fd = open("hello.elf", O_RDONLY)) >= 0 && close(fd) == 0 &&
              (fd = open(FAT "/cfg/theme.cfg", O_RDONLY)) >= 0 && close(fd) == 0, "yetki: programlar ve tema okunabilir");

    static const char *const again[] = { "sectest", "exec", 0 }, *const victim[] = { "sectest", "wait", 0 };
    app_check(run(caps) == 0, "yetki: yetkili programi baslatmak yetki kazandirmaz");
    app_check(run(again) == 0, "yetki: execve ile yetkili programa donusmek yetki kazandirmaz");

    /* Terminalin ara işlemi verilen kernel komutunu çalıştırır; izinsiz çağıran için çalıştırmamalı */
    int st = -1, pid = spawnvp("sectest", (const char **)victim);
    char cmd[24];
    snprintf(cmd, sizeof(cmd), "kill %d", pid);
    const char *const deputy[] = { "terminal", "--exec", "0", "1", "-", cmd, 0 };
    app_check(pid > 0 && run(deputy) == 1 && wait_nohang(pid, &st) == 0, "yetki: terminal eliyle kernel komutu calistirilamaz");
    app_check(kill_pid(pid) == 0 && wait_pid(pid, &st) == pid && st != 0, "yetki: kendi cocugunu sonlandirabilir");
    app_check(refused(kill_pid(getppid())), "yetki: baskasinin programini sonlandiramaz");
    app_check(kill_pid(1) < 0 && errno == ESRCH && kill_pid(0) < 0 && kill_pid(-1) < 0, "yetki: kernel gorevi sonlandirilamaz");

    app_check(refused(zwin_open("Sahte", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_TASKBAR)) &&
              refused(zwin_open("Sahte", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_DESKTOP)),
              "yetki: gorev cubugu ve masaustu katmaninda pencere acilamaz");
    int win = zwin_open("Normal", 0, 0, 100, 40, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL);
    app_check(win >= 0 && refused(zwin_set_layer(win, ZX_WIN_LAYER_TASKBAR)), "yetki: acik pencere sistem katmanina gecemez");
    if (win >= 0) zwin_destroy(win);
    return g_apptest_fail;
}
