/* echo — sözcükleri tek write() ile yazar: "echo volume 40 > /live/sound" tek komut olarak ulaşır */
#include "string.h"
#include "syscall.h"

int main(int argc, char **argv) {
    static char line[4096];
    int n = 0;
    for (int i = 1; i < argc; i++) {
        int len = strlen(argv[i]);
        if (n + len + 2 > (int)sizeof(line)) break;
        if (i > 1) line[n++] = ' ';
        memcpy(line + n, argv[i], len);
        n += len;
    }
    line[n++] = '\n';
    return write(STDOUT, line, n) == n ? 0 : 1;
}
