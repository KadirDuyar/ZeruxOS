/* env — ortamı listeler veya değiştirilmiş ortamla bir komut çalıştırır.
 *   env                      : tüm değişkenleri yazdır
 *   env AD=DEGER ... komut   : değişkenleri ayarla, komutu $PATH'te bulup execvp ile çalıştır
 * (GNU coreutils env ile aynı mantık; execvp başarılı olursa bu işlem komuta dönüşür.)
 */
#include "stdio.h"
#include "lang.h"
#include "syscall.h"

int main(int argc, char **argv) {
    int i = 1;
    for (; i < argc; i++) {
        char *eq = 0;
        for (char *p = argv[i]; *p; p++) if (*p == '=') { eq = p; break; }
        if (!eq) break;
        *eq = '\0';
        if (setenv(argv[i], eq + 1, 1) < 0) {
            printf(tr("env: cannot set %s: %s\n"), argv[i], strerror(errno));
            return 1;
        }
    }

    if (i >= argc) {
        for (char **e = environ; e && *e; e++) printf("%s\n", *e);
        return 0;
    }

    execvp(argv[i], (const char **)&argv[i]);
    printf("env: '%s': %s\n", argv[i], strerror(errno));
    return 127;
}
