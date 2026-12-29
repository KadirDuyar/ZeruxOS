/* =============================================================================
 * ZeruX OS — Görev Yöneticisi: görev listesi
 * File: user_apps/apps/taskmgr/tasks.c
 * =============================================================================
 * Veri /live/tasks'tan okunur, sonlandırma kernel'den istenir (ZX_CAP_PROCESS).
 */
#include "tasks.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "lang.h"

static tm_task_t g_task[TM_MAX_TASKS];
static int       g_count;

static int read_text(const char *path, char *buf, int cap) {
    int fd = open(path, O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < cap - 1 && (r = read(fd, buf + n, cap - 1 - n)) > 0) n += r;
    close(fd);
    buf[n] = '\0';
    return n;
}

/* "Anahtar: değer" alanını satırdan alır; değer çift boşlukta ya da satır sonunda biter */
static int field(const char *line, const char *key, char *out, int cap) {
    const char *s = strstr(line, key);
    if (!s) return 0;
    s += strlen(key);
    int n = 0;
    while (s[n] && s[n] != '\r' && !(s[n] == ' ' && s[n + 1] == ' ') && n < cap - 1) {
        out[n] = s[n];
        n++;
    }
    out[n] = '\0';
    return n > 0;
}

int tasks_refresh(void) {
    static char buf[ZX_TASKS_TEXT];
    if (read_text("/live/tasks", buf, sizeof(buf)) < 0) return -1;
    g_count = 0;
    for (char *p = buf; p && *p && g_count < TM_MAX_TASKS; ) {
        char *nl = strchr(p, '\n'), pid[12];
        if (nl) *nl = '\0';
        tm_task_t t;
        if (field(p, "PID: ", pid, sizeof(pid)) && field(p, "Name: ", t.name, sizeof(t.name)) &&
            field(p, "State: ", t.state, sizeof(t.state))) {
            t.pid = atoi(pid);
            if (!field(p, "User: ", t.user, sizeof(t.user))) t.user[0] = '\0';
            int i = g_count++;                       /* PID'ye göre yerine yerleştir */
            for (; i > 0 && g_task[i - 1].pid > t.pid; i--) g_task[i] = g_task[i - 1];
            g_task[i] = t;
        }
        p = nl ? nl + 1 : 0;
    }
    return g_count;
}

int              tasks_count(void)  { return g_count; }
const tm_task_t *tasks_at(int i)    { return &g_task[i]; }

int tasks_index(int pid) {
    for (int i = 0; i < g_count; i++) if (g_task[i].pid == pid) return i;
    return -1;
}

#define CONFIRM_MIN 500
#define CONFIRM_MAX 10000
static int g_ask_pid = -1, g_ask_ms;

int tasks_confirm_pending(int pid, int now_ms) {
    return pid >= 0 && pid == g_ask_pid && now_ms - g_ask_ms <= CONFIRM_MAX;
}

int tasks_confirm(int pid, const char *name, int now_ms) {
    if (strcmp(name, "init.elf")) return 1;
    int ok = tasks_confirm_pending(pid, now_ms) && now_ms - g_ask_ms >= CONFIRM_MIN;
    g_ask_pid = ok ? -1 : pid;
    g_ask_ms = now_ms;
    return ok;
}

int tasks_kill(int pid, char *err, int cap) {
    if (kill_pid(pid) == 0) { err[0] = '\0'; return 0; }
    snprintf(err, cap, "%s", errno == ESRCH ? tr("a kernel task or already finished; it cannot be ended.") : tr("no permission to end it."));
    return -1;
}

int tasks_parse_temperature(const char *cpus) {
    const char *s = strstr(cpus, "temperature ");
    return s ? atoi(s + 12) : -1;
}

int tasks_temperature(void) {
    char buf[1024];
    return read_text("/live/cpus", buf, sizeof(buf)) < 0 ? -1 : tasks_parse_temperature(buf);
}

void tasks_memory(char *out, int cap) {
    struct zx_sysinfo { char ver[32]; uint32_t total, free, uptime; } si;
    if (syscall2(ZX_SYS_INFO, 0, (intptr_t)&si) < 0) { out[0] = '\0'; return; }
    snprintf(out, cap, tr("Memory: %u / %u MB in use    Uptime: %u:%02u:%02u"),
             (si.total - si.free) >> 20, si.total >> 20,
             si.uptime / 3600, si.uptime / 60 % 60, si.uptime % 60);
}
