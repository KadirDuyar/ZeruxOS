/* =============================================================================
 * ZeruX OS — Ağ Durumu paneli
 * File: user_apps/apps/agpanel/main.c
 * =============================================================================
 * Görev çubuğundaki ağ simgesine sol tıklanınca simgenin altında açılır; dışına
 * tıklanınca ya da Esc ile kapanır. Yalnızca durumu gösterir: yapılandırma
 * Ayarlar uygulamasının ağ bölümündedir (simgeye sağ tık).
 *
 * agpanel           paneli açar
 * agpanel ayarlar   Ayarlar uygulaması yokken masaüstünün açtığı biçim (not gösterir)
 * agpanel test      penceresiz denetim (systest çağırır)
 */
#include "apptest.h"
#include "errno.h"
#include "kctl.h"
#include "net.h"
#include "string.h"
#include "syscall.h"
#include "sys/stat.h"
#include "zui.h"

#define TITLE        "Ağ Durumu"                          /* masaüstü paneli bu başlıkla bulur */
#define SETTINGS_APP "/disk/fat0/bin/settings.elf"
#define NO_SETTINGS  "Ayarlar uygulaması henüz yok."
#define WIDTH  340
#define HEIGHT 330
#define ROW_H  22

enum { B_RENEW, B_SETTINGS, B_COUNT };

typedef struct {
    char ip[NET_IP_TEXT], mask[NET_IP_TEXT], gateway[NET_IP_TEXT], dns[NET_IP_TEXT];
    char mac[20], nic[16];
    int  link, up, dhcp;
    unsigned rx_packets, tx_packets;
} net_info_t;

static zui_window_t g_win;
static zui_button_t g_btn[B_COUNT];
static net_info_t   g_net;
static const char  *g_note = "";

/* ── /live/netstats ─────────────────────────────────────────────────────── */

/* "ad":değer çiftinin değerini (tırnaksız) kopyalar. 1 | 0 */
static int field(const char *json, const char *key, char *out, int cap) {
    char want[24];
    int n = 0;
    snprintf(want, sizeof(want), "\"%s\":", key);
    const char *p = strstr(json, want);
    out[0] = '\0';
    if (!p) return 0;
    p += strlen(want);
    if (*p == '"') p++;
    while (*p && *p != '"' && *p != ',' && *p != '}' && n < cap - 1) out[n++] = *p++;
    out[n] = '\0';
    return n > 0;
}

static int parse(const char *json, net_info_t *v) {
    char num[12];
    memset(v, 0, sizeof(*v));
    int ok = field(json, "ip", v->ip, sizeof(v->ip)) && field(json, "mask", v->mask, sizeof(v->mask)) &&
             field(json, "gateway", v->gateway, sizeof(v->gateway)) && field(json, "dns", v->dns, sizeof(v->dns)) &&
             field(json, "mac", v->mac, sizeof(v->mac)) && field(json, "nic", v->nic, sizeof(v->nic));
    if (field(json, "link", num, sizeof(num))) v->link = atoi(num);
    if (field(json, "up", num, sizeof(num)))   v->up = atoi(num);
    if (field(json, "dhcp", num, sizeof(num))) v->dhcp = atoi(num);
    if (field(json, "rx_packets", num, sizeof(num))) v->rx_packets = (unsigned)atoi(num);
    if (field(json, "tx_packets", num, sizeof(num))) v->tx_packets = (unsigned)atoi(num);
    return ok ? 0 : -1;
}

static int refresh(void) {
    char text[512];
    int fd = open("/live/netstats", O_RDONLY), n = 0, r;
    if (fd < 0) return -1;
    while (n < (int)sizeof(text) - 1 && (r = read(fd, text + n, (int)sizeof(text) - 1 - n)) > 0) n += r;
    close(fd);
    text[n] = '\0';
    return parse(text, &g_net);
}

/* ── Çizim ──────────────────────────────────────────────────────────────── */

static const char *state_text(const net_info_t *v) {
    return v->up ? "Bağlı" : !v->link ? "Kablo takılı değil" : "Adres bekleniyor (DHCP)";
}

static int32_t row(zui_surface_t *s, int32_t y, const char *name, const char *value) {
    const zui_theme_t *t = zui_theme_get();
    zui_draw_text_over(s, 16, y, name, t->text_dim);
    zui_draw_text_over(s, 140, y, value, t->text);
    return y + ROW_H;
}

static void draw(void) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &g_win.surf;
    const net_info_t *v = &g_net;
    char line[48];
    zui_clear(s, t->panel);
    zui_draw_rect(s, 0, 0, s->w, s->h, t->accent);

    zui_fill_circle(s, 22, 22, 5, v->up ? t->ok : v->link ? t->warn : t->error);
    zui_draw_text_over(s, 36, 14, state_text(v), t->white);
    zui_fill_rect(s, 12, 40, s->w - 24, 1, t->border);

    /* Bağlantı yokken kernel'deki varsayılan adres gerçekmiş gibi gösterilmez */
    int32_t y = 50;
    snprintf(line, sizeof(line), "eth0 (%s)", v->nic);
    y = row(s, y, "Arayüz", line);
    y = row(s, y, "MAC adresi", v->mac);
    y = row(s, y, "IP adresi", v->up ? v->ip : "-");
    y = row(s, y, "Alt ağ maskesi", v->up ? v->mask : "-");
    y = row(s, y, "Ağ geçidi", v->up ? v->gateway : "-");
    y = row(s, y, "DNS", v->up ? v->dns : "-");
    y = row(s, y, "Adresleme", v->dhcp ? "Otomatik (DHCP)" : "Sabit");
    snprintf(line, sizeof(line), "%u / %u paket", v->rx_packets, v->tx_packets);
    y = row(s, y, "Gelen / giden", line);

    zui_draw_text_clipped(s, 16, y + 4, s->w - 32, g_note, t->warn, 0, t->panel);
    if (v->dhcp && v->link) g_btn[B_RENEW].state &= ~ZUI_STATE_DISABLED;
    else                    g_btn[B_RENEW].state |= ZUI_STATE_DISABLED;
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
    zui_win_present(&g_win);
}

/* ── Olaylar ────────────────────────────────────────────────────────────── */

/* 1 = panel kapanmalı */
static int command(int id) {
    if (id == B_RENEW) {
        g_note = kctl("dhcp", 0, 0) < 0 ? "Adres istenemedi." : "Yeni adres istendi.";
        return 0;
    }
    const char *av[] = { SETTINGS_APP, "ag", 0 };
    if (spawn(SETTINGS_APP, av) >= 0) return 1;
    g_note = NO_SETTINGS;
    return 0;
}

/* Masaüstüne tıklamak odağı değiştirmez; bu yüzden fareye de bakılır. Görev çubuğu hariç:
 * simgeye ikinci tıkta paneli masaüstü kapatır, burada da kapansaydı yeniden açılırdı. */
static int clicked_outside(const struct zx_screen_info *scr, int32_t wx, int32_t wy) {
    struct zx_mouse_state m;
    return zwin_get_mouse(&m) == 0 && m.buttons && m.y >= (int32_t)scr->taskbar_h &&
           !zui_pt_in(m.x, m.y, wx, wy, WIDTH, HEIGHT);
}

static int self_test(void) {
    static const char T[] = "{\"ip\":\"10.0.2.15\", \"dns\":\"8.8.8.8\", \"rx_packets\":12, \"tx_packets\":7, "
                            "\"mask\":\"255.255.255.0\", \"gateway\":\"10.0.2.2\", \"mac\":\"52:54:00:12:34:56\", "
                            "\"nic\":\"RTL8139\", \"link\":1, \"up\":0, \"dhcp\":1}\n";
    net_info_t v;
    app_check(parse(T, &v) == 0 && !strcmp(v.gateway, "10.0.2.2") && !strcmp(v.mac, "52:54:00:12:34:56") &&
              v.rx_packets == 12 && v.link && !v.up && v.dhcp, "agpanel: durum satiri cozuldu");
    app_check(parse("{\"ip\":\"1.2.3.4\"}", &v) < 0 && parse("", &v) < 0, "agpanel: eksik durum reddedilir");
    uint32_t ip = 0;
    int live = refresh() == 0;
    app_check(live && net_parse_ip(g_net.ip, &ip) == 0 && net_parse_ip(g_net.mask, &ip) == 0 &&
              net_parse_ip(g_net.gateway, &ip) == 0 && strlen(g_net.mac) == 17 && strcmp(g_net.mac, "00:00:00:00:00:00"),
              "agpanel: /live/netstats adresleri ve MAC gecerli");
    app_check(live && g_net.link && g_net.up, "agpanel: sanal kart bagli gorunuyor");
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test();
    if (argc > 1 && !strcmp(argv[1], "ayarlar")) g_note = NO_SETTINGS;

    struct zx_screen_info scr;
    zui_theme_load_cfg(ZUI_THEME_PATH);
    if (zwin_get_screen(&scr) < 0) { printf("agpanel: ekran yok\n"); return 1; }
    int32_t wx = (int32_t)scr.width - WIDTH - 8, wy = (int32_t)scr.taskbar_h + 6;
    if (zui_win_open(&g_win, TITLE, wx, wy, WIDTH, HEIGHT, ZX_WIN_FLAG_NO_CHROME | ZX_WIN_FLAG_NO_RESIZE,
                     ZX_WIN_LAYER_NORMAL) < 0) {
        printf("agpanel: pencere acilamadi: %s\n", strerror(errno));
        return 1;
    }
    zui_button_init(&g_btn[B_RENEW], B_RENEW, 16, HEIGHT - 44, 144, 30, "Adresi yenile", 0);
    zui_button_init(&g_btn[B_SETTINGS], B_SETTINGS, WIDTH - 160, HEIGHT - 44, 144, 30, "Ağ ayarları", 1);
    refresh();
    draw();

    int last = uptime_ms(), quit = 0;
    while (!quit) {
        struct zx_event ev;
        int dirty = 0, r = zui_win_poll(&g_win, &ev, 50);
        if (r < 0) break;
        for (; r == 1 && !quit; r = zui_win_poll(&g_win, &ev, 0)) {
            if (ev.type == ZX_EV_CLOSE || (ev.type == ZX_EV_FOCUS && !ev.a) ||
                (ev.type == ZX_EV_KEY_DOWN && ev.a == ZX_KEY_ESC)) quit = 1;
            for (int i = 0; i < B_COUNT && !quit; i++) {
                int b = zui_button_event(&g_btn[i], &ev);
                if (b == 1) quit = command(i);
                dirty |= b;
            }
        }
        if (clicked_outside(&scr, wx, wy)) quit = 1;
        if (uptime_ms() - last >= 1000) { last = uptime_ms(); refresh(); dirty = 1; }
        if (dirty && !quit) draw();
    }
    zui_win_close(&g_win);
    return 0;
}
