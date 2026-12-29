/* =============================================================================
 * ZeruX OS — Ağ ve ses durumu (bkz. sysinfo.h)
 * File: user_apps/libc/sysinfo.c
 * =============================================================================
 */
#include "sysinfo.h"
#include "errno.h"
#include "kctl.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "sys/stat.h"
#include "lang.h"

#define SOUND_FILE "/live/sound"
#define HOST_CFG "/disk/fat0/cfg/hostname.cfg"
#define SOUND_CFG  "/disk/fat0/cfg/sound.cfg"
#define REMOTE_CFG "/disk/fat0/cfg/uzak.cfg"
#define NET_CFG    "/disk/fat0/cfg/net.cfg"

int sys_read_text(const char *path, char *text, int cap) {
    int fd = open(path, O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < cap - 1 && (r = read(fd, text + n, cap - 1 - n)) > 0) n += r;
    close(fd);
    text[n] = '\0';
    return n;
}

/* "ad":değer çiftinin değerini (tırnaksız) kopyalar. 1 = bulundu, boş da olabilir */
char *sys_field(char **p) {
    char *f = *p, *end = strchr(f, '\t');
    if (end) { *end = '\0'; *p = end + 1; } else *p = f + strlen(f);
    return f;
}

const char *usb_kind_text(const char *kind) {
    static const struct { const char *kind, *text; } K[] = {
        { "storage", TR_N("USB drive") }, { "keyboard", TR_N("Keyboard") }, { "mouse", TR_N("Mouse") }, { "input", TR_N("Input device") }, { "hub", TR_N("USB hub") },
        { "sound", TR_N("USB sound device") }, { "camera", TR_N("Camera") }, { "printer", TR_N("Printer") }, { "modem", TR_N("Modem or phone") }, { "wireless", TR_N("Wireless adapter") },
    };
    for (unsigned i = 0; i < sizeof(K) / sizeof(K[0]); i++) if (!strcmp(kind, K[i].kind)) return tr(K[i].text);
    return tr("USB device");
}

int usb_drives(int out[USB_DRIVES]) {
    char path[] = "/disk/usb0";
    struct stat st;
    int n = 0;
    for (int i = 0; i < USB_DRIVES; i++) {
        path[9] = (char)('0' + i);
        if (stat(path, &st) == 0) out[n++] = i;
    }
    return n;
}

static int field(const char *json, const char *key, char *out, int cap) {
    char want[24];
    int n = 0;
    snprintf(want, sizeof(want), "\"%s\":", key);
    const char *p = strstr(json, want);
    out[0] = '\0';
    if (!p) return 0;
    p += strlen(want);
    int quoted = *p == '"';
    if (quoted) p++;
    while (*p && *p != '"' && (quoted || (*p != ',' && *p != '}')) && n < cap - 1) out[n++] = *p++;
    out[n] = '\0';
    return 1;
}

static int number(const char *json, const char *key) {
    char num[12];
    return field(json, key, num, sizeof(num)) ? atoi(num) : 0;
}

/* ── Ağ ─────────────────────────────────────────────────────────────────── */

int net_info_parse(const char *json, net_info_t *v) {
    memset(v, 0, sizeof(*v));
    int ok = field(json, "ip", v->ip, sizeof(v->ip)) && field(json, "mask", v->mask, sizeof(v->mask)) &&
             field(json, "gateway", v->gateway, sizeof(v->gateway)) && field(json, "dns", v->dns, sizeof(v->dns)) &&
             field(json, "mac", v->mac, sizeof(v->mac)) && field(json, "nic", v->nic, sizeof(v->nic));
    v->link = number(json, "link");
    v->up = number(json, "up");
    v->dhcp = number(json, "dhcp");
    v->rx_packets = (unsigned)number(json, "rx_packets");
    v->tx_packets = (unsigned)number(json, "tx_packets");
    v->rx_dropped = (unsigned)number(json, "rx_dropped");
    return ok ? 0 : -1;
}

int net_info(net_info_t *v) {
    char text[512];
    if (sys_read_text("/live/netstats", text, sizeof(text)) < 0) text[0] = '\0';
    return net_info_parse(text, v);
}

const char *net_state_text(const net_info_t *v) {
    return v->up ? tr("Connected") : !v->link ? tr("Cable not connected") : tr("Waiting for an address (DHCP)");
}

/* "ANAHTAR=" ile başlayan satırın değeri; yoksa "" */
static void cfg_value(const char *text, const char *key, char out[NET_IP_TEXT]) {
    int n = 0, len = strlen(key);
    for (const char *p = text; p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : 0) {
        if (strncmp(p, key, len)) continue;
        for (p += len; *p > ' ' && n < NET_IP_TEXT - 1; ) out[n++] = *p++;
        break;
    }
    out[n] = '\0';
}

int net_cfg_load(net_cfg_t *c) {
    char text[256], dhcp[NET_IP_TEXT];
    if (sys_read_text(NET_CFG, text, sizeof(text)) < 0) text[0] = '\0';
    cfg_value(text, "DHCP=", dhcp);
    cfg_value(text, "IP=", c->ip);
    cfg_value(text, "MASK=", c->mask);
    cfg_value(text, "GW=", c->gateway);
    cfg_value(text, "DNS=", c->dns);
    c->dhcp = dhcp[0] != '0';
    return 0;
}

const char *net_cfg_check(const net_cfg_t *c) {
    uint32_t ip, mask, gw, dns;
    if (c->dhcp) return 0;
    if (net_parse_ip(c->ip, &ip) < 0)     return tr("The IP address is missing or wrong");
    if (net_parse_ip(c->mask, &mask) < 0) return tr("The subnet mask is missing or wrong");
    ip = ntohl(ip);
    mask = ntohl(mask);
    uint32_t host = ~mask;
    if (!mask || host < 2 || (host & (host + 1))) return tr("The subnet mask is not valid");
    if (!(ip & host) || (ip & host) == host || !(ip >> 24) || ip >> 24 == 127 || ip >> 24 >= 224) return tr("This IP address cannot be given to a computer");
    if (c->gateway[0] && (net_parse_ip(c->gateway, &gw) < 0 || ((ntohl(gw) ^ ip) & mask))) return tr("The gateway must be on the same network");
    if (c->dns[0] && net_parse_ip(c->dns, &dns) < 0) return tr("The DNS address is wrong");
    return 0;
}

int net_cfg_save(const net_cfg_t *c) {
    char text[128];
    int n = snprintf(text, sizeof(text), "DHCP=%d\nIP=%s\nMASK=%s\nGW=%s\nDNS=%s\n", c->dhcp, c->ip, c->mask, c->gateway, c->dns);
    int fd = open(NET_CFG, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return -1;
    int r = write(fd, text, n);
    close(fd);
    return r == n && kctl("service network restart", 0, 0) >= 0 ? 0 : -1;
}

/* ── Uzak bağlantı ──────────────────────────────────────────────────────── */

static const struct { const char *key, *task; } REMOTE[REMOTE_COUNT] = { { "TELNET=", "Name: telnetd.elf " }, { "FTP=", "Name: ftpd.elf " } };

int remote_cfg(int which) {
    char text[128], v[NET_IP_TEXT];
    if (sys_read_text(REMOTE_CFG, text, sizeof(text)) < 0) return -1;
    cfg_value(text, REMOTE[which].key, v);
    return v[0] ? v[0] == '1' : -1;
}

int remote_running(int which) {
    static char tasks[ZX_TASKS_TEXT];
    return sys_read_text("/live/tasks", tasks, sizeof(tasks)) > 0 && strstr(tasks, REMOTE[which].task) != 0;
}

int remote_on(int which) {
    int v = remote_cfg(which);
    return v < 0 ? remote_running(which) : v;
}

const char *remote_set(int which, int on, int ready) {
    char text[64];
    int n = 0;
    if (on && !ready) return which == REMOTE_FTP ? tr("Set a password for an administrator account first.") : tr("Set a password for an account first (Users).");
    for (int i = 0; i < REMOTE_COUNT; i++) n += snprintf(text + n, sizeof(text) - n, "%s%d\n", REMOTE[i].key, i == which ? on != 0 : remote_on(i));
    int fd = open(REMOTE_CFG, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return errno == EPERM || errno == EACCES ? tr("No permission; an administrator account is needed.") : strerror(errno);
    int r = write(fd, text, n);
    close(fd);
    return r == n ? 0 : tr("Cannot write the file.");
}

/* ── Ses ────────────────────────────────────────────────────────────────── */

int sound_info_parse(const char *json, sound_info_t *v) {
    char outs[128];
    memset(v, 0, sizeof(*v));
    if (!field(json, "state", v->state, sizeof(v->state)) || !field(json, "outputs", outs, sizeof(outs))) return -1;
    field(json, "name", v->name, sizeof(v->name));
    field(json, "app", v->app, sizeof(v->app));
    v->ready = !strcmp(v->state, "ready");
    v->volume = number(json, "volume");
    v->mute = number(json, "mute");
    for (char *p = outs; *p && v->outputs < SOUND_OUTPUTS; v->outputs++) {         /* "line-out:1;speaker:?" */
        char *end = strchr(p, ';'), *mark;
        if (end) *end = '\0';
        if (!(mark = strchr(p, ':'))) break;
        *mark = '\0';
        strncpy(v->out[v->outputs].kind, p, sizeof(v->out[0].kind) - 1);
        v->out[v->outputs].plugged = mark[1] == '?' ? -1 : mark[1] == '1';
        p = end ? end + 1 : mark + 2;
    }
    return 0;
}

int sound_info(sound_info_t *v) {
    char text[768];
    if (sys_read_text(SOUND_FILE, text, sizeof(text)) < 0) text[0] = '\0';
    return sound_info_parse(text, v);
}

const char *sound_state_text(const sound_info_t *v) {
    return v->ready ? v->name : !strcmp(v->state, "off") ? tr("Sound is turned off in boot.cfg (sound=0)") :
           !strcmp(v->state, "error") ? tr("The sound card was found but could not be started") : tr("No sound device found");
}

const char *sound_output_text(const char *kind) {
    return !strcmp(kind, "line-out") ? tr("Speaker output") : !strcmp(kind, "headphone") ? tr("Headphones") :
           !strcmp(kind, "speaker") ? tr("Internal speaker") : kind;
}

int sound_waves(const sound_info_t *v) {
    return !v->ready || v->mute || !v->volume ? -1 : v->volume < 50 ? 1 : 2;
}

static int control(const char *name, int value) {
    char cmd[16];
    int fd = open(SOUND_FILE, O_WRONLY), n = snprintf(cmd, sizeof(cmd), "%s %d", name, value);
    if (fd < 0) return -1;
    int r = write(fd, cmd, n);
    close(fd);
    return r == n ? 0 : -1;
}

int sound_volume(int volume) { return control("volume", volume < 0 ? 0 : volume > 100 ? 100 : volume); }
int sound_mute(int on)       { return control("mute", on != 0); }

int sound_save(const sound_info_t *v) {
    char text[32];
    int n = snprintf(text, sizeof(text), "volume %d\nmute %d\n", v->volume, v->mute);
    int fd = open(SOUND_CFG, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return -1;
    int r = write(fd, text, n);
    close(fd);
    return r == n ? 0 : -1;
}

int sound_load(void) {
    char text[64], *p;
    if (sys_read_text(SOUND_CFG, text, sizeof(text)) < 0) return -1;
    if ((p = strstr(text, "volume "))) sound_volume(atoi(p + 7));
    if ((p = strstr(text, "mute ")))   sound_mute(atoi(p + 5));
    return 0;
}

/* ── Makinenin adı ve istem ─────────────────────────────────────────────── */

static int host_ok(const char *s, int n) {
    for (int i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (i && ((s[i] >= '0' && s[i] <= '9') || (s[i] == '-' && i < n - 1))))) return 0;
    return n > 0 && n < HOST_MAX;
}

void host_name(char out[HOST_MAX]) {
    char text[64];
    int n = 0;
    if (sys_read_text(HOST_CFG, text, sizeof(text)) < 0) text[0] = '\0';
    while (text[n] > ' ') n++;
    if (!host_ok(text, n)) { strcpy(out, "zerux"); return; }
    memcpy(out, text, n);
    out[n] = '\0';
}

const char *host_set(const char *ad) {
    int n = strlen(ad);
    if (!host_ok(ad, n)) return tr("names start with a-z and use a-z 0-9 -, 31 letters at most");
    int fd = open(HOST_CFG, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return tr("no permission; with an administrator account: sudo hostname NAME");
    int r = write(fd, ad, n);
    close(fd);
    return r == n ? 0 : tr("cannot write");
}

void shell_prompt(char *out, int cap) {
    char ad[ZX_USER_MAX], host[HOST_MAX], cwd[PATH_MAX];
    const char *home = getenv("HOME"), *rest = cwd;
    if (sec_user(ad, sizeof(ad)) < 0) strcpy(ad, "?");
    if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "?");
    host_name(host);
    int n = home ? strlen(home) : 0, in_home = n > 1 && !strncmp(cwd, home, n) && (!cwd[n] || cwd[n] == '/');
    if (in_home) rest = cwd + n;
    snprintf(out, cap, "%s@%s:%s%s%s ", ad, host, in_home ? "~" : "", rest, strcmp(ad, "system") ? "$" : "#");
}
