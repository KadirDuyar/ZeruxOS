/* cp <kaynak> <hedef>: dosyayı ya da klasörü kopyalar. Hedef var olan bir klasörse içine kopyalanır. */
#include "sys/stat.h"
#include "errno.h"
#include "files.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

int main(int argc, char **argv) {
    char to[ZX_PATH_MAX];
    struct stat st;
    if (argc != 3) { printf("Usage: cp <from> <to>\n"); return 1; }
    strncpy(to, argv[2], sizeof(to));
    if (stat(to, &st) == 0) {
        if (S_ISDIR(st.st_mode) && path_join(argv[2], path_name(argv[1]), to) < 0) { printf("cp: %s: %s\n", argv[2], strerror(errno)); return 1; }
        if (stat(to, &st) == 0) { printf("cp: %s: %s\n", to, strerror(EEXIST)); return 1; }
    }
    if (files_copy(argv[1], to) == 0) return 0;
    printf("cp: %s: %s\n", to, strerror(errno));
    return 1;
}
