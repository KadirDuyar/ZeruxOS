/* =============================================================================
 * ZeruX OS — Güvenlik Duvarı: kurallar ve sayaçlar
 * File: user_apps/apps/firewall/rules.c
 * =============================================================================
 * Kernel'in 'firewall' konsol komutunun üstünde ince bir katman.
 */
#include "rules.h"
#include "kctl.h"
#include "lang.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"

static fw_line_t g_rule[FW_MAX];
static int       g_count;

int rules_refresh(void) {
    static char buf[8192];
    if (kctl("firewall list", buf, sizeof(buf)) < 0) return -1;
    g_count = 0;
    for (char *p = buf; p && *p && g_count < FW_MAX; ) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (p[0] == '[' && p[1] >= '0' && p[1] <= '9') {      /* "[3] DROP ..."; diğer satırlar bilgi */
            fw_line_t *r = &g_rule[g_count++];
            r->id = atoi(p + 1);
            const char *body = strchr(p, ' ');
            strncpy(r->text, body ? body + 1 : "", sizeof(r->text) - 1);
            r->text[sizeof(r->text) - 1] = '\0';
        }
        p = nl ? nl + 1 : 0;
    }
    return g_count;
}

int              rules_count(void) { return g_count; }
const fw_line_t *rules_at(int i)   { return &g_rule[i]; }

int rules_index(int id) {
    for (int i = 0; i < g_count; i++) if (g_rule[i].id == id) return i;
    return -1;
}

static unsigned number(const char *buf, const char *key) {
    const char *s = strstr(buf, key);
    unsigned v = 0;
    if (s) for (s += strlen(key); *s >= '0' && *s <= '9'; s++) v = v * 10 + (unsigned)(*s - '0');
    return v;
}

int rules_status(fw_status_t *st) {
    char buf[256];
    if (kctl("firewall status", buf, sizeof(buf)) < 0 || strncmp(buf, "policy ", 7)) return -1;
    strcpy(st->policy, strncmp(buf + 7, "drop", 4) ? "allow" : "drop");
    st->rules       = number(buf, "\nrules ");
    st->in          = number(buf, "\nin ");
    st->out         = number(buf, "\nout ");
    st->dropped_in  = number(buf, "\ndropped-in ");
    st->dropped_out = number(buf, "\ndropped-out ");
    st->logged      = number(buf, "\nlogged ");
    return 0;
}

int rules_command(const char *args, char *msg, int cap) {
    char cmd[256];
    if (snprintf(cmd, sizeof(cmd), "firewall %s", args) >= (int)sizeof(cmd) - 1) {
        snprintf(msg, cap, tr("The command is too long."));
        return -1;
    }
    if (kctl(cmd, msg, cap) < 0) { snprintf(msg, cap, "cannot open /live/ctl"); return -1; }
    char *nl = strchr(msg, '\n');
    if (nl) *nl = '\0';
    return strstr(msg, "invalid") || strstr(msg, "full") || strstr(msg, "Usage") ? -1 : 0;
}
