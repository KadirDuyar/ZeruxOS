/* cc test — küçük programlar derlenir, çalıştırılır, çıktıları karşılaştırılır (bkz. cc.h) */
#include "cc.h"
#include "apptest.h"
#include "string.h"
#include "syscall.h"
#include <sys/stat.h>

#define SRC "/disk/fat0/cctest.c"
#define ELF "/disk/fat0/cctest.elf"

static const struct { const char *what, *src, *in, *out; int code; } RUNS[] = {
    { "printf: %d %u %x %c %s %f, genislik ve doldurma",
      "#include <stdio.h>\nint main() { printf(\"%d %u %x %X %c %s|%5d|%-5d|%05d|%.3s\\n\", -7, -1, 48879, 255, 'z', \"metin\", 42, 42, -42, \"kesik\");"
      " printf(\"%f %.2f %.0f %8.3f %.2f %f\\n\", 3.14, 2.005 + 1, 9.7, -1.5, 0.999, 1e10); printf(\"%d %d%%\\n\", -2147483648, 100); return 5; }",
      "", "-7 4294967295 beef FF z metin|   42|42   |-0042|kes\n3.140000 3.01 10   -1.500 1.00 10000000000.000000\n-2147483648 100%\n", 5 },
    { "tamsayi islemleri, oncelik ve kisa devre",
      "int n; int say() { n++; return 1; }\n"
      "int main() { int a = 7, b = -2; char c = 200; printf(\"%d %d %d %d %d\\n\", a + b * 3, a / b, a % b, -a >> 1, 1 << 5 | 3 & 6 ^ 1);"
      " printf(\"%d %d %d %d\\n\", a > b, a == 7 && b != 7, !a, ~a); 0 && say(); 1 || say(); 1 && say(); 0 || say(); printf(\"%d %d\\n\", n, c);"
      " a += 3; a *= 2; a -= 1; a /= 3; a <<= 2; a ^= 1; printf(\"%d %d %d %d\\n\", a, a++, ++a, a--); printf(\"%d %s\\n\", a > 5 ? 1 : 2, a < 5 ? \"az\" : \"cok\"); return 0; }",
      "", "1 -3 1 -4 35\n1 1 0 -8\n2 -56\n25 25 27 27\n1 cok\n", 0 },
    { "float: islemler, donusumler, karsilastirma",
      "float yari(float x) { return x / 2; }\nfloat g = -2.5;\n"
      "int main() { float f = 7; int i = 3.9; f = f / 2 + 1; i += 0.5; printf(\"%.3f %d %.2f %d\\n\", f, i, yari(5), (int)-3.7);"
      " f++; f -= 0.25; printf(\"%.2f %.2f %.2f %d%d%d%d\\n\", f--, f, -g, f > 4, f <= 4.25, g == -2.5, g != g);"
      " printf(\"%.4f %.4f %.1f %.2f\\n\", sqrt(2), sin(0.5), fabs(g), 1 ? 1 : 2.5); if (0.5) puts(\"evet\"); if (!g) puts(\"hayir\"); return f * 10; }",
      "", "4.500 3 2.50 -3\n5.25 4.25 2.50 1110\n1.4142 0.4794 2.5 1.00\nevet\n", 42 },
    { "if, else if, for, while, do, break, continue, switch",
      "int tur(int n) { if (n < 0) return 0; else if (n == 0) return 1; else if (n < 10) return 2; else return 3; }\n"
      "int main() { int i, t = 0; printf(\"%d%d%d%d\\n\", tur(-5), tur(0), tur(5), tur(50));"
      " for (i = 0; i < 10; i++) { if (i == 3) continue; if (i == 6) break; t += i; } printf(\"%d %d\\n\", i, t);"
      " while (i) { i--; if (i % 2) continue; printf(\"%d\", i); } do { i++; if (i == 2) continue; } while (i < 4); printf(\" %d\\n\", i);"
      " for (int j = 0; j < 5; j++) switch (j) { case 0: printf(\"sifir \"); break; case 1: case 2: printf(\"az \"); case 3: printf(\"+ \"); break; default: puts(\"cok\"); }"
      " for (;;) { if (t++ > 20) break; } return t; }",
      "", "0123\n6 12\n420 4\nsifir az + az + + cok\n", 22 },
    { "dizi, isaretci, metin, ozyineleme, kapsam",
      "#define N 5\n#define TOPLAM (N + 1)\nint fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }\nint ilk[] = { 5, 3, 9, 1, 7 }; char *ad = \"zerux\"; int m[2][3] = { { 1, 2, 3 }, { 4, 5 } }; int bos[100000];\n"
      "void sirala(int *a, int n) { for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (a[j] < a[i]) { int t = a[i]; a[i] = a[j]; a[j] = t; } }\n"
      "int strlen(char *s) { return 77; }\n"
      "int main() { char s[] = \"abc\", t[20] = \"x\"; float f[3] = { 1, 2.5 }; int *p = ilk + 1; sirala(ilk, N); for (int i = 0; i < N; i++) printf(\"%d \", ilk[i]);"
      " printf(\"%d %d %d\\n\", *p++, *p, p - ilk); s[1] = 'B'; strcat(t, s); { int s = 4; bos[99999] = s; } printf(\"%s %s %d %d %d %.1f %.1f\\n\", s, t, strcmp(\"a\", \"b\"), sizeof(s), sizeof(int), f[1], f[2]);"
      " printf(\"%d %d %d %d %c %d %d\\n\", fib(15), m[1][1], m[1][2], bos[99999], ad[2], TOPLAM * 2, strlen(s)); int *y = malloc(400); y[99] = 8; char k[8]; sprintf(k, \"%03d\", y[99]); puts(k); return p == ilk + 2 && p != 0; }",
      "", "1 3 5 7 9 3 5 2\naBc xaBc -1 4 4 2.5 0.0\n610 5 0 4 r 12 77\n008\n", 1 },
    { "okuma: scanf, getchar, fgets, girdi sonu",
      "int main() { int a, n; float f; char s[8]; char satir[32]; n = scanf(\"%d %f %7s\", &a, &f, s); printf(\"%d %d %.2f %s\\n\", n, a, f, s); printf(\"%d\\n\", getchar());"
      " fgets(satir, 32, stdin); printf(\"[%s]\", satir); n = scanf(\"%d\", &a); printf(\"%d %c\", n, getchar()); printf(\"%d %d\\n\", scanf(\"%d\", &a), getchar()); return 0; }",
      "-12 3.75 uzunkelime\nbir satir\nx", "3 -12 3.75 uzunkel\n105\n[me\n]0 b", -1 },
};

static const struct { const char *src, *error; } ERRORS[] = {
    { "int main() {\n  int a = 1\n  return a; }",      "cctest.c:3: error: ';' expected" },
    { "int main() { x = 1; }",                         "'x' is not declared" },
    { "int main() { int a; int a; }",                  "'a' is already defined" },
    { "int main() { int *p = 5; }",                    "pointer expected" },
    { "int main() { \"a\" = 5; }",                     "a variable is expected" },
    { "int f(int a) { return a; } int main() { f(); }", "too few arguments" },
    { "int f(int a); int main() { f(1); }",            "'f' is declared but not defined" },
    { "int main() { break; }",                         "break is outside" },
    { "int main() { char b[20000]; }",                 "local variables are bigger" },
    { "int main() { return 1; ",                       "a block is not closed" },
    { "double d;",                                     "use float" },
    { "int a;",                                        "no main function" },
    { "#define A A\nint main() { return A; }",         "expands into itself" },
    { "int main() { return ((((((((((((((((((((((((((((((((((((((((((1)))))))))))))))))))))))))))))))))))))))))); }", "nested too deeply" },
};

/* av'yi çalıştırır; stdin'i in olur, stdout ve stderr'i buf'a gelir. Çıkış kodu | -1 */
static int run(const char *path, const char **av, const char *in, char *buf, int cap) {
    int i[2], o[2], old[3], status = -1, n = 0, r;
    if (pipe(i) < 0 || pipe(o) < 0) return -1;
    write(i[1], in, strlen(in));                           /* çocuktan önce kapanır: girdi sonunu görür */
    close(i[1]);
    for (int k = 0; k < 3; k++) { old[k] = dup(k); dup2(k ? o[1] : i[0], k); }
    int pid = spawn(path, av);
    for (int k = 0; k < 3; k++) { dup2(old[k], k); close(old[k]); }
    close(i[0]);
    close(o[1]);
    while (pid > 0 && n < cap - 1 && (r = read(o[0], buf + n, cap - 1 - n)) > 0) n += r;
    buf[n] = '\0';
    close(o[0]);
    return pid > 0 && wait_pid(pid, &status) == pid ? status : -1;
}

static int source(const char *text) {
    int fd = creat(SRC), len = strlen(text), ok = fd >= 0 && write(fd, text, len) == len;
    if (fd >= 0) close(fd);
    return ok;
}

int cc_test(const char *self) {
    static char out[2048];
    char me[ZX_PATH_MAX], what[96];
    const char *compile[] = { "cc", SRC, "-o", ELF, 0 }, *start[] = { "cctest", 0 };
    if (path_find(self, me, sizeof(me)) < 0) { app_check(0, "cc: kendi dosyasi"); return 1; }

    for (unsigned i = 0; i < sizeof(RUNS) / sizeof(RUNS[0]); i++) {
        int ok = source(RUNS[i].src), c = run(me, compile, "", out, sizeof(out)), code = -1;
        if (c == 0) code = run(ELF, start, RUNS[i].in, out, sizeof(out));
        ok = ok && c == 0 && (RUNS[i].code < 0 || code == RUNS[i].code) && !strncmp(out, RUNS[i].out, strlen(RUNS[i].out));
        snprintf(what, sizeof(what), "cc: %s", RUNS[i].what);
        app_check(ok, what);
        if (!ok) printf("       derleme %d, cikis %d, cikti:\n%s\n", c, code, out);
    }

    unlink(ELF);
    int wrong = 0;
    struct stat st;
    for (unsigned i = 0; i < sizeof(ERRORS) / sizeof(ERRORS[0]); i++) {
        int c = source(ERRORS[i].src) ? run(me, compile, "", out, sizeof(out)) : -1;
        if (c == 1 && strstr(out, ERRORS[i].error) && stat(ELF, &st) < 0) continue;
        wrong++;
        printf("       '%s' bekleniyordu, cikis %d: %s\n", ERRORS[i].error, c, out);
    }
    app_check(!wrong, "cc: hatali programlar satiriyla bildirilir, dosya olusmaz");

    const char *direct[] = { "cc", "-r", SRC, "bir", "iki", 0 };
    app_check(source("int main(int n, char **a) { printf(\"%d %s\\n\", n, a[2]); return 9; }") && run(me, direct, "", out, sizeof(out)) == 9 &&
              !strcmp(out, "3 iki\n"), "cc: -r derler, calistirir, cikis kodunu verir");
    /* Derlenen programın hiçbir yetkisi yoktur: diske yazamaz (8 = open; bayraklar O_CREAT | O_WRONLY) */
    app_check(source("int main() { return __sys(8, \"/disk/fat0/cctest.txt\", 257, 0) < 0 && __sys(8, \"/disk/fat0/welcome.txt\", 0, 0) >= 0; }") &&
              run(me, direct, "", out, sizeof(out)) == 1 && stat("/disk/fat0/cctest.txt", &st) < 0, "cc: derlenen program diske yazamaz, okuyabilir");
    app_check(source("int main() { char *p = \"sabit\"; p[0] = 'x'; return 0; }") && run(me, direct, "", out, sizeof(out)) != 0,
              "cc: salt okunur metne yazan program sonlandirilir");
    unlink(SRC);
    unlink(ELF);
    return g_apptest_fail != 0;
}
