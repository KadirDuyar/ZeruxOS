/* =============================================================================
 * ZeruX OS — Çıktı yönlendirme ve gizli girdi (bkz. redir.h)
 * File: user_apps/libc/redir.c
 * =============================================================================
 */
#include "redir.h"
#include "errno.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"

int redir_open(char **words, int *n) {
    int at = *n - 2;
    if (at < 1 || (strcmp(words[at], ">") && strcmp(words[at], ">>"))) return REDIR_NONE;
    int add = words[at][1] == '>';
    int fd = open(words[at + 1], O_CREAT | O_WRONLY | (add ? 0 : O_TRUNC));
    if (fd < 0) return REDIR_ERROR;
    if (add) lseek(fd, 0, SEEK_END);
    *n = at;
    return fd;
}

void redir_arg(char out[REDIR_ARG], int pipe_fd, int file) {
    if (file >= 0) snprintf(out, REDIR_ARG, "%d:%d", pipe_fd, file);
    else           snprintf(out, REDIR_ARG, "%d", pipe_fd);
}

void redir_apply(const char *in, const char *out) {
    const char *file = strchr(out, ':');
    dup2(atoi(in), STDIN);
    dup2(atoi(file ? file + 1 : out), STDOUT);
    dup2(atoi(out), STDERR);
    for (int fd = 3; fd < ZX_OPEN_MAX; fd++) close(fd);
}

int redir_hidden(const char *s, int n, int was) {
    for (int i = 0; i + 3 < n; i++) {
        if (s[i] != 27 || s[i + 1] != '[') continue;
        if (s[i + 2] == '8' && s[i + 3] == 'm') was = 1;
        else if (s[i + 2] == '2' && i + 4 < n && s[i + 3] == '8' && s[i + 4] == 'm') was = 0;
    }
    return was;
}
