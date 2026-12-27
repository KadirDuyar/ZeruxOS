#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "dirent.h"
#include <sys/stat.h>

/* ls [dizin] — göreli yollar cwd'ye göre çözülür; dizinler '/' ile işaretlenir. */
int main(int argc, char **argv) {
    static char cwd[PATH_MAX];
    const char *path = (argc > 1) ? argv[1] : (getcwd(cwd, sizeof(cwd)) ? cwd : "/");

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("ls: '%s' acilamadi: %s\n", path, strerror(errno));
        return 1;
    }

    struct stat st;
    if (fstat(fd, &st) == 0 && !S_ISDIR(st.st_mode)) {
        printf("%s  %u bayt\n", path, st.st_size);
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
        if (ok && S_ISDIR(st.st_mode)) {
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
