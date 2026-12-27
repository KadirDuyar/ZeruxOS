/* =============================================================================
 * abitest — Aşama 1 POSIX ABI doğrulama programı
 * =============================================================================
 * Kullanım:  abitest            (veya: run /disk/fat0/bin/abitest.elf)
 * Testler /disk/fat0 içinde geçici dosya/dizin oluşturur ve sonunda siler.
 * Çıkış kodu = başarısız test sayısı.
 *
 * Kendi kendini alt işlem olarak da çalıştırır (child-* kipleri) ve çıktısını
 * pipe + dup2 ile yakalar; böylece fd mirası, ortam mirası, cwd mirası ve
 * execve uçtan uca sınanır.
 * =============================================================================
 */
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "dirent.h"
#include <errno.h>
#include <sys/stat.h>

static int g_pass = 0, g_fail = 0;

static void check(int ok, const char *what) {
    if (ok) { g_pass++; printf("[PASS] %s\n", what); }
    else    { g_fail++; printf("[FAIL] %s (errno=%d: %s)\n", what, errno, strerror(errno)); }
}

static int streq(const char *a, const char *b) { return strcmp(a, b) == 0; }

/* argv'deki programı çalıştırır, stdout'unu yakalar. Dönüş: çıkış kodu, -1 = spawn hatası */
static char g_cap[512];
static int run_capture(const char **argv) {
    int p[2];
    g_cap[0] = '\0';
    if (pipe(p) < 0) return -1;
    int saved = dup(STDOUT);
    dup2(p[1], STDOUT);
    int pid = spawnvp(argv[0], argv);
    int spawn_errno = errno;
    dup2(saved, STDOUT);
    close(saved);
    close(p[1]);
    int n = 0;
    if (pid > 0) {
        int r;
        while (n < (int)sizeof(g_cap) - 1 && (r = read(p[0], g_cap + n, sizeof(g_cap) - 1 - n)) > 0) n += r;
    }
    g_cap[n] = '\0';
    close(p[0]);
    if (pid <= 0) { errno = spawn_errno; return -1; }
    return waitpid(pid);
}

static void strip_nl(char *s) {
    int n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = '\0';
}

/* ── Alt işlem kipleri ──────────────────────────────────────────────────── */
static int child_main(const char *mode) {
    if (streq(mode, "child-env")) {
        const char *v = getenv("ZX_CHILD");
        printf("%s\n", v ? v : "(yok)");
        return 0;
    }
    if (streq(mode, "child-cwd")) {
        char buf[PATH_MAX];
        printf("%s\n", getcwd(buf, sizeof(buf)) ? buf : "(hata)");
        return 0;
    }
    if (streq(mode, "child-exec")) {
        const char *av[] = { "echo", "exec-ok", 0 };
        execvp("echo", av);
        printf("execvp basarisiz: %s\n", strerror(errno));
        return 99;
    }
    if (streq(mode, "child-exit")) return 7;
    return 98;
}

int main(int argc, char **argv) {
    if (argc > 1 && argv[1][0] == 'c') return child_main(argv[1]);

    printf("\n=== ZeruX Asama 1 ABI testi ===\n");
    char buf[PATH_MAX];
    struct stat st;
    int fd, r;

    /* 1. İşlem kimliği */
    check(getpid() > 0, "getpid > 0");
    check(getppid() >= 0, "getppid");

    /* 2. Çalışma dizini */
    check(chdir("/disk/fat0") == 0, "chdir /disk/fat0");
    check(getcwd(buf, sizeof(buf)) && streq(buf, "/disk/fat0"), "getcwd == /disk/fat0");
    check(chdir("bin") == 0 && getcwd(buf, sizeof(buf)) && streq(buf, "/disk/fat0/bin"), "chdir goreli (bin)");
    check(chdir("..") == 0 && getcwd(buf, sizeof(buf)) && streq(buf, "/disk/fat0"), "chdir ..");
    check(chdir("/yok/yok") < 0 && errno == ENOENT, "chdir olmayan -> ENOENT");
    check(getcwd(buf, 3) == 0 && errno == ERANGE, "getcwd kucuk tampon -> ERANGE");

    /* 3. open / O_CREAT / write / read / lseek / stat */
    unlink("abitest.txt");
    check(open("abitest.txt", O_RDONLY) < 0 && errno == ENOENT, "open olmayan -> ENOENT");
    fd = open("abitest.txt", O_CREAT | O_WRONLY | O_TRUNC);
    check(fd >= 0, "open O_CREAT (goreli yol)");
    check(write(fd, "hello world", 11) == 11, "write 11 bayt");
    check(close(fd) == 0, "close");
    check(stat("/disk/fat0/abitest.txt", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 11, "stat: normal dosya, 11 bayt");

    fd = open("abitest.txt", O_RDONLY);
    check(fd >= 0, "open O_RDONLY");
    check(lseek(fd, 6, SEEK_SET) == 6, "lseek SEEK_SET 6");
    memset(buf, 0, sizeof(buf));
    check(read(fd, buf, 5) == 5 && strncmp(buf, "world", 5) == 0, "lseek sonrasi read == world");
    check(read(fd, buf, 5) == 0, "dosya sonunda read == 0 (EOF)");
    check(lseek(fd, 0, SEEK_END) == 11, "lseek SEEK_END == 11");
    check(fstat(fd, &st) == 0 && st.st_size == 11, "fstat boyut");
    close(fd);

    fd = open("abitest.txt", O_WRONLY | O_APPEND);
    check(fd >= 0 && write(fd, "!", 1) == 1, "O_APPEND write");
    close(fd);
    check(stat("abitest.txt", &st) == 0 && st.st_size == 12, "O_APPEND sonrasi boyut 12");

    fd = open("abitest.txt", O_WRONLY | O_TRUNC);
    check(fd >= 0 && write(fd, "x", 1) == 1, "O_TRUNC write");
    close(fd);
    check(stat("abitest.txt", &st) == 0 && st.st_size == 1, "O_TRUNC sonrasi boyut 1");

    check(open("abitest.txt", O_CREAT | O_EXCL | O_WRONLY) < 0 && errno == EEXIST, "O_EXCL var olan -> EEXIST");
    fd = open("Cok Uzun Adli Dosya.html", O_CREAT | O_WRONLY);
    check(fd >= 0 && close(fd) == 0 && stat("cok uzun adli dosya.HTML", &st) == 0 && unlink("Cok Uzun Adli Dosya.html") == 0,
          "uzun ad: olusturulur, harf buyuklugune bakilmadan bulunur, silinir");
    memset(buf, 'a', 128);
    buf[128] = '\0';
    check(open(buf, O_CREAT | O_WRONLY) < 0 && errno == ENAMETOOLONG && open("a?b", O_CREAT | O_WRONLY) < 0 && errno == EINVAL,
          "128 baytlik ad -> ENAMETOOLONG, a?b -> EINVAL");

    /* 4. mkdir / rmdir / unlink */
    rmdir("ABIDIR");
    check(mkdir("ABIDIR") == 0, "mkdir ABIDIR");
    check(stat("ABIDIR", &st) == 0 && S_ISDIR(st.st_mode), "stat: dizin");
    check(mkdir("ABIDIR") < 0 && errno == EEXIST, "mkdir tekrar -> EEXIST");
    fd = open("ABIDIR/f.txt", O_CREAT | O_WRONLY);
    check(fd >= 0, "alt dizinde dosya olustur");
    if (fd >= 0) close(fd);
    check(rmdir("ABIDIR") < 0 && errno == ENOTEMPTY, "dolu dizin rmdir -> ENOTEMPTY");
    check(unlink("ABIDIR") < 0 && errno == EISDIR, "dizine unlink -> EISDIR");
    check(unlink("ABIDIR/f.txt") == 0, "unlink alt dizindeki dosya");
    check(rmdir("ABIDIR") == 0, "rmdir bos dizin");
    check(stat("ABIDIR", &st) < 0 && errno == ENOENT, "silinen dizin -> ENOENT");
    check(unlink("abitest.txt") == 0, "unlink test dosyasi");
    check(open("abitest.txt", O_RDONLY) < 0 && errno == ENOENT, "silinen dosya -> ENOENT");

    /* 5. readdir */
    fd = open("/disk/fat0/bin", O_RDONLY);
    struct dirent *de = (fd >= 0) ? readdir(fd, 0) : 0;
    check(de != 0 && de->name[0] != '\0', "readdir /disk/fat0/bin ilk girdi");
    if (fd >= 0) close(fd);

    /* 6. fd hataları ve dup */
    check(close(15) < 0 && errno == EBADF, "close bos fd -> EBADF");
    check(read(14, buf, 1) < 0 && errno == EBADF, "read bos fd -> EBADF");
    fd = dup(STDOUT);
    check(fd >= 0 && write(fd, "  (dup ile yazildi)\n", 20) == 20, "dup(stdout) + write");
    if (fd >= 0) close(fd);

    int p[2];
    check(pipe(p) == 0, "pipe");
    check(lseek(p[0], 0, SEEK_SET) < 0 && errno == ESPIPE, "pipe uzerinde lseek -> ESPIPE");
    check(fstat(p[0], &st) == 0 && S_ISFIFO(st.st_mode), "fstat pipe -> S_IFIFO");
    close(p[0]); close(p[1]);

    /* 7. Ortam değişkenleri (libc) */
    check(getenv("PATH") != 0, "getenv PATH (kernel'den envp ile geldi)");
    check(setenv("ABITEST", "1", 1) == 0 && getenv("ABITEST") && streq(getenv("ABITEST"), "1"), "setenv/getenv");
    check(unsetenv("ABITEST") == 0 && getenv("ABITEST") == 0, "unsetenv");

    /* 8. Alt işlemler: fd mirası + pipe + PATH araması */
    const char *a_echo[] = { "echo", "pipe-ok", 0 };
    r = run_capture(a_echo);
    strip_nl(g_cap);
    check(r == 0 && streq(g_cap, "pipe-ok"), "spawnvp echo | pipe (stdout mirasi)");

    setenv("ZX_CHILD", "42", 1);
    const char *a_env[] = { "abitest", "child-env", 0 };
    r = run_capture(a_env);
    strip_nl(g_cap);
    check(r == 0 && streq(g_cap, "42"), "ortam mirasi (ZX_CHILD=42)");

    chdir("/disk/fat0/bin");
    const char *a_cwd[] = { "abitest", "child-cwd", 0 };
    r = run_capture(a_cwd);
    strip_nl(g_cap);
    check(r == 0 && streq(g_cap, "/disk/fat0/bin"), "cwd mirasi");
    chdir("/disk/fat0");

    const char *a_exec[] = { "abitest", "child-exec", 0 };
    r = run_capture(a_exec);
    strip_nl(g_cap);
    check(streq(g_cap, "exec-ok"), "execvp (alt islem echo'ya donustu)");

    const char *a_exit[] = { "abitest", "child-exit", 0 };
    r = run_capture(a_exit);
    check(r == 7, "waitpid cikis kodu == 7");

    const char *a_none[] = { "yokboyleprogram", 0 };
    check(spawnvp("yokboyleprogram", a_none) < 0 && errno == ENOENT, "olmayan program -> ENOENT");
    const char *a_bad[] = { "x", 0 };
    check(execve("/disk/fat0", a_bad, environ) < 0 && errno == EACCES, "dizini execve -> EACCES (islem devam eder)");

    printf("\n=== SONUC: %d/%d test basarili ===\n", g_pass, g_pass + g_fail);
    return g_fail;
}
