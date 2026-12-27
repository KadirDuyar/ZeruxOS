/* =============================================================================
 * ZeruX OS — Kernel konsol komutu çalıştırma (/live/ctl)
 * File: user_apps/libc/kctl.c
 * =============================================================================
 */
#include "kctl.h"
#include "syscall.h"
#include "string.h"

int kctl(const char *cmd, char *out, int cap) {
    if (out && cap > 0) out[0] = '\0';
    int fd = open("/live/ctl", O_WRONLY);
    if (fd < 0) return -1;
    int r = write(fd, cmd, (int)strlen(cmd));
    close(fd);
    if (r < 0) return -1;
    if (!out || cap <= 0) return 0;

    /* Yeniden aç: yazma dosya konumunu ilerletir, aynı fd çıktının başını atlardı */
    fd = open("/live/ctl", O_RDONLY);
    if (fd < 0) return -1;
    int n = 0;
    while (n < cap - 1 && (r = read(fd, out + n, cap - 1 - n)) > 0) n += r;
    close(fd);
    out[n] = '\0';
    return n;
}
