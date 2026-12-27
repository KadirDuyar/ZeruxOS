/* =============================================================================
 * ZeruX OS — Ağ ve ses durumu (bkz. sysinfo.h)
 * File: user_apps/libc/sysinfo.c
 * =============================================================================
 */
#include "sysinfo.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"

#define SOUND_FILE "/live/sound"
#define SOUND_CFG  "/disk/fat0/cfg/sound.cfg"

static int read_text(const char *path, char *text, int cap) {
    int fd = open(path, O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < cap - 1 && (r = read(fd, text + n, cap - 1 - n)) > 0) n += r;
    close(fd);
    text[n] = '\0';
    return n;
}

/* "ad":değer çiftinin değerini (tırnaksız) kopyalar. 1 = bulundu, boş da olabilir */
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
    if (read_text("/live/netstats", text, sizeof(text)) < 0) text[0] = '\0';
    return net_info_parse(text, v);
}

const char *net_state_text(const net_info_t *v) {
    return v->up ? "Bağlı" : !v->link ? "Kablo takılı değil" : "Adres bekleniyor (DHCP)";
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
    char text[512];
    if (read_text(SOUND_FILE, text, sizeof(text)) < 0) text[0] = '\0';
    return sound_info_parse(text, v);
}

const char *sound_state_text(const sound_info_t *v) {
    return v->ready ? v->name : !strcmp(v->state, "off") ? "Ses boot.cfg içinde kapatılmış (sound=0)" :
           !strcmp(v->state, "error") ? "Ses kartı var ama çalıştırılamadı" : "Ses aygıtı bulunamadı";
}

const char *sound_output_text(const char *kind) {
    return !strcmp(kind, "line-out") ? "Hoparlör çıkışı" : !strcmp(kind, "headphone") ? "Kulaklık" :
           !strcmp(kind, "speaker") ? "İç hoparlör" : kind;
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
    if (read_text(SOUND_CFG, text, sizeof(text)) < 0) return -1;
    if ((p = strstr(text, "volume "))) sound_volume(atoi(p + 7));
    if ((p = strstr(text, "mute ")))   sound_mute(atoi(p + 5));
    return 0;
}
