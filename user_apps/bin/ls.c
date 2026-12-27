#include "stdio.h"
#include "lang.h"
#include "string.h"
#include "syscall.h"
#include "dirent.h"
#include <sys/stat.h>

/* ls [-la] [dizin] — göreli yollar cwd'ye göre çözülür; dizinler '/' ile işaretlenir.
 * -a etkisizdir: gizli dosya kavramı yok, hepsi zaten görünür. -l: izinler (sahibi, öteki hesaplar), sahibi, boyut. İzinleri kernel'in kuralları belirler, chmod yoktur. */
static int g_long;

static void details(const char *path, const struct stat *st) {
    char bits[11] = "----------", owner[ZX_USER_MAX] = "?";
    if (S_ISDIR(st->st_mode)) bits[0] = 'd';
    else if (S_ISCHR(st->st_mode)) bits[0] = 'c';
    for (int i = 0; i < 9; i++) if (st->st_mode & (0400u >> i)) bits[1 + i] = "rwx"[i % 3];
    if (st->st_mode & ZX_S_ISUID) bits[3] = 's';
    sec_owner(path, owner);
    printf("%s  %-15s %9u  ", bits, owner, st->st_size);
}

int main(int argc, char **argv) {
    static char cwd[PATH_MAX];
    for (; argc > 1 && argv[1][0] == '-' && argv[1][1]; argc--, argv++) {
        for (const char *o = argv[1] + 1; *o; o++) {
            if (*o == 'l') g_long = 1;
            else if (*o != 'a') { printf(tr("Usage: ls [-la] [FOLDER]\n")); return 2; }
        }
    }
    const char *path = (argc > 1) ? argv[1] : (getcwd(cwd, sizeof(cwd)) ? cwd : "/");

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf(tr("ls: cannot open '%s': %s\n"), path, strerror(errno));
        return 1;
    }

    struct stat st;
    if (fstat(fd, &st) == 0 && !S_ISDIR(st.st_mode)) {
        if (g_long && stat(path, &st) == 0) { details(path, &st); printf("%s\n", path); }
        else printf(tr("%s  %u bytes\n"), path, st.st_size);
        close(fd);
        return 0;
    }

    static char full[PATH_MAX];
    int plen = strlen(path);
    for (int index = 0; ; index++) {
        struct dirent *ent = readdir(fd, index);
        if (!ent) break;
        if (ent->name[0] == '\0') continue;

        int o = 0;
        for (int i = 0; i < plen && o < PATH_MAX - 2; i++) full[o++] = path[i];
        if (o > 0 && full[o - 1] != '/') full[o++] = '/';
        for (int i = 0; ent->name[i] && o < PATH_MAX - 1; i++) full[o++] = ent->name[i];
        full[o] = '\0';

        int ok = stat(full, &st) == 0;
        if (g_long && ok) {
            details(full, &st);
            printf("%s%s\n", ent->name, S_ISDIR(st.st_mode) ? "/" : "");
        } else if (ok && S_ISDIR(st.st_mode)) {
            printf("  %s/\n", ent->name);
        } else if (ok) {
            printf("  %s  (%u)\n", ent->name, st.st_size);
        } else {
            printf("  %s\n", ent->name);
        }
    }

    close(fd);
    return 0;
}
