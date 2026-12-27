/* =============================================================================
 * ZeruX OS — Ayarlar: Ağ
 * File: user_apps/apps/settings/ag.c
 * =============================================================================
 */
#include "settings.h"
#include "kctl.h"
#include "stdio.h"
#include "sysinfo.h"

enum { B_RENEW, B_TEST, B_COUNT };

static zui_button_t g_btn[B_COUNT];
static net_info_t   g_net;
static const char  *g_note = "";
static int          g_bad;

static void init(void) {
    zui_button_init(&g_btn[B_RENEW], B_RENEW, PAGE_X, 312, 150, 30, "Adresi yenile", 0);
    zui_button_init(&g_btn[B_TEST], B_TEST, PAGE_X + 162, 312, 150, 30, "Bağlantıyı sına", 1);
}

static void refresh(void) { net_info(&g_net); }

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    const net_info_t *v = &g_net;
    char line[64];
    int32_t y = 92;
    status(s, v->up ? t->ok : v->link ? t->warn : t->error, net_state_text(v));
    snprintf(line, sizeof(line), "eth0 (%s)", v->nic);
    y = row(s, y, "Ağ kartı", line);
    y = row(s, y, "MAC adresi", v->mac);
    y = row(s, y, "Adresleme", v->dhcp ? "Otomatik (DHCP)" : "Sabit");
    y = row(s, y, "IP adresi", v->up ? v->ip : "-");         /* bağlantı yokken varsayılan adres gerçek değildir */
    y = row(s, y, "Alt ağ maskesi", v->up ? v->mask : "-");
    y = row(s, y, "Ağ geçidi", v->up ? v->gateway : "-");
    y = row(s, y, "DNS sunucusu", v->up ? v->dns : "-");
    snprintf(line, sizeof(line), "%u / %u / %u", v->rx_packets, v->tx_packets, v->rx_dropped);
    row(s, y, "Gelen / giden / atılan", line);
    if (v->dhcp && v->link) g_btn[B_RENEW].state &= ~ZUI_STATE_DISABLED;
    else                    g_btn[B_RENEW].state |= ZUI_STATE_DISABLED;
    for (int i = 0; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
    note(s, g_note, g_bad ? t->warn : t->ok);
}

static void tested(int status) {
    g_bad = status != 0;
    g_note = g_bad ? "İnternete ulaşılamadı: DNS sunucusundan yanıt yok." : "İnternet bağlantısı çalışıyor.";
}

static int event(const struct zx_event *ev) {
    int dirty = 0;
    for (int i = 0; i < B_COUNT; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        if (b == 1 && i == B_RENEW) {
            g_bad = kctl("dhcp", 0, 0) < 0;
            g_note = g_bad ? "Adres istenemedi." : "Yeni adres istendi.";
        } else if (b == 1) {
            g_bad = 1;
            g_note = run_child("settings.elf", "dns", tested) < 0 ? "Sınama başlatılamadı." : "Sınanıyor...";
        }
        dirty |= b != 0;
    }
    return dirty;
}

const page_t PAGE_NET = { "ag", "Ağ", init, refresh, draw, event };
