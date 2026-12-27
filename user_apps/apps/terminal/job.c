/* =============================================================================
 * ZeruX OS — Terminal: çalışan program
 * File: user_apps/apps/terminal/job.c
 * =============================================================================
 * Terminal kendini "--exec" ile yeniden başlatır; bu ara işlem boruları 0/1/2'ye
 * bağlar, miras kalan her fd'yi kapatır ve programa dönüşür (telnetd ile aynı yol).
 * Kernel komutları da ara işlemde çalışır: uzun süren bir komut (ping, wget)
 * pencereyi dondurmaz ve Ctrl+C ile durdurulabilir.
 */
#include "job.h"
#include "lang.h"
#include "screen.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "kctl.h"
#include "redir.h"
#include <poll.h>

#define SELF      "/disk/fat0/bin/terminal.elf"
#define MAX_ARGS  40

static int g_pid = -1, g_in = -1, g_out = -1, g_exited, g_status, g_killed;

int job_is_helper(int argc, char **argv) {
    return argc >= 6 && !strcmp(argv[1], "--exec");
}

/* terminal --exec <girdi fd> <çıktı fd> <yol | -> <argv... | komut satırı> */
int job_helper(char **argv) {
    redir_apply(argv[2], argv[3]);
    if (!strcmp(argv[4], "-")) {
        static char out[16384];
        int n = kctl(argv[5], out, sizeof(out));
        if (n < 0) { printf(errno == EACCES || errno == EPERM ? tr("Permission denied.\n") : tr("Cannot run the command.\n")); return 1; }
        for (int o = 0; o < n; ) {
            int w = write(STDOUT, out + o, n - o);
            if (w <= 0) break;
            o += w;
        }
        return 0;
    }
    execv(argv[4], (const char **)&argv[5]);
    printf(tr("%s: cannot run: %s\n"), argv[5], strerror(errno));
    return 126;
}

int job_start(const char *path, char **words, int n, const char *line, int file) {
    int in[2], out[2];
    if (pipe(in) < 0) return -1;
    if (pipe(out) < 0) { int e = errno; close(in[0]); close(in[1]); errno = e; return -1; }

    char fd_in[12], fd_out[REDIR_ARG];
    snprintf(fd_in, sizeof(fd_in), "%d", in[0]);
    redir_arg(fd_out, out[1], file);
    const char *av[MAX_ARGS + 6] = { "terminal", "--exec", fd_in, fd_out, path ? path : "-" };
    if (path) {
        if (n > MAX_ARGS) n = MAX_ARGS;
        for (int i = 0; i < n; i++) av[5 + i] = words[i];
        av[5 + n] = 0;
    } else {
        av[5] = line;
        av[6] = 0;
    }
    int pid = spawn(SELF, av), e = errno;
    close(in[0]);
    close(out[1]);
    if (pid < 0) { close(in[1]); close(out[0]); errno = e; return -1; }
    g_pid = pid;
    g_in = in[1];
    g_out = out[0];
    g_exited = g_status = g_killed = 0;
    return 0;
}

int job_running(void) { return g_pid > 0; }

void job_send(const char *s, int n) {
    struct pollfd p = { g_in, POLLOUT, 0 };
    /* Boru doluysa bekleme: program okumuyorsa pencere donardı */
    if (g_in >= 0 && poll(&p, 1, 0) > 0 && (p.revents & POLLOUT)) write(g_in, s, n);
}

void job_eof(void) {
    if (g_in >= 0) { close(g_in); g_in = -1; }
}

void job_kill(void) {
    if (g_pid <= 0 || g_killed) return;
    kill_pid(g_pid);
    g_killed = 1;
}

static void finish(void) {
    scr_show_input();                        /* parola sorarken öldürülen program */
    job_eof();
    if (g_out >= 0) { close(g_out); g_out = -1; }
    g_pid = -1;
}

int job_pump(void) {
    if (g_pid <= 0) return 0;
    if (!g_exited && wait_nohang(g_pid, &g_status) != 0) g_exited = 1;

    static char buf[1024];
    int changed = 0;
    for (int i = 0; i < 32; i++) {           /* sınır: durmadan yazan program pencereyi kilitlemesin */
        struct pollfd p = { g_out, POLLIN, 0 };
        if (g_out < 0 || poll(&p, 1, 0) <= 0) break;
        int r = (p.revents & POLLIN) ? read(g_out, buf, sizeof(buf)) : 0;
        if (r <= 0) { close(g_out); g_out = -1; break; }
        scr_write(buf, r);
        changed = 1;
        if (i == 31) return 1;               /* daha var: bitiş denetimi sonraki turda */
    }
    if (g_exited) {
        if (g_status != 0 && !g_killed) {
            snprintf(buf, sizeof(buf), tr("[exit code %d]\n"), g_status);
            scr_puts(buf);
        }
        finish();
        return 1;
    }
    return changed;
}

void job_shutdown(void) {
    if (g_pid <= 0) return;
    job_kill();
    for (int i = 0; i < 200 && !g_exited; i++) {
        if (wait_nohang(g_pid, &g_status) != 0) g_exited = 1;
        else sleep(10);
    }
    finish();
}
