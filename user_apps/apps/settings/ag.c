/* =============================================================================
 * ZeruX OS — Ayarlar: Ağ
 * File: user_apps/apps/settings/ag.c
 * =============================================================================
 */
#include "settings.h"
#include "kctl.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"

enum { B_RENEW, B_EDIT, B_TEST, B_SAVE, B_CANCEL, B_MODE, B_COUNT };
#define SHOW_N 3                         /* ilk üçü durum görünümünde, ötekiler düzenlemede */

static zui_button_t g_btn[B_COUNT];
static net_info_t   g_net;
static const char  *g_note = "";
static int          g_bad, g_edit, g_admin;
static form_t       g_form;
static net_cfg_t    g_cfg;

static void init(void) {
    static const struct { int32_t x, y, w; const char *label; } B[B_COUNT] = {
        { 0, 312, 134, TR_N("Renew address") }, { 144, 312, 134, TR_N("Change address") }, { 288, 312, 164, TR_N("Test connection") },
        { 0, 312, 134, TR_N("Save") }, { 144, 312, 134, TR_N("Cancel") }, { 196, 92, 256, "" },
    };
    for (int i = 0; i < B_COUNT; i++)
        zui_button_init(&g_btn[i], i, PAGE_X + B[i].x, B[i].y, B[i].w, 30, tr(B[i].label), i == B_TEST || i == B_SAVE);
    g_note = "";
    g_bad = g_edit = 0;
}

static void refresh(void) {
    int link = g_net.link, up = g_net.up;
    net_info(&g_net);
    if (link != g_net.link || up != g_net.up) g_note = "";   /* eski sınamanın sonucu artık geçerli değil */
    g_admin = (sec_caps() & ZX_CAP_NETWORK) != 0;
}

int net_note_test(void) {
    refresh();
    g_note = "x";
    refresh();
    int kept = g_note[0] != 0;
    g_net.link = !g_net.link;                                /* kablo çekilmiş ya da takılmış gibi */
    refresh();
    return kept && !g_note[0];
}

/* Sabit adres kutuları; otomatikte form boştur */
static void fill_form(void) {
    form_clear(&g_form, 130);
    if (g_cfg.dhcp) return;
    form_add(&g_form, tr("IP address"), "192.168.1.50", 0, g_cfg.ip);
    form_add(&g_form, tr("Subnet mask"), "255.255.255.0", 0, g_cfg.mask);
    form_add(&g_form, tr("Gateway"), tr("empty: no internet"), 0, g_cfg.gateway);
    form_add(&g_form, tr("DNS server"), tr("empty: gateway"), 0, g_cfg.dns);
}

static void read_form(void) {
    char *const to[] = { g_cfg.ip, g_cfg.mask, g_cfg.gateway, g_cfg.dns };
    for (int i = 0; i < g_form.n; i++) snprintf(to[i], NET_IP_TEXT, "%s", g_form.box[i].text);
}

static void open_edit(void) {
    net_cfg_load(&g_cfg);
    if (!g_cfg.ip[0] && g_net.up) {                          /* ilk kez: şu an çalışan adresten başla */
        strcpy(g_cfg.ip, g_net.ip);
        strcpy(g_cfg.mask, g_net.mask);
        strcpy(g_cfg.gateway, g_net.gateway);
        strcpy(g_cfg.dns, g_net.dns);
    }
    g_edit = 1;
    g_note = "";
    fill_form();
}

static void save(void) {
    read_form();
    const char *bad = net_cfg_check(&g_cfg);
    g_bad = bad || net_cfg_save(&g_cfg) < 0;
    g_note = bad ? bad : g_bad ? tr("Cannot save.") : g_cfg.dhcp ? tr("Saved: the address will come from the network.") : tr("Saved: using a static address.");
    if (!g_bad) g_edit = 0;
    refresh();
}

static void draw_edit(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    zui_draw_text_over(s, PAGE_X, 99, tr("Addressing"), t->text_dim);
    g_btn[B_MODE].label = g_cfg.dhcp ? tr("Automatic (DHCP)") : tr("Static");
    form_draw(s, &g_form);
    if (g_cfg.dhcp) zui_draw_text_over(s, PAGE_X, 140, tr("The router or a server on the network assigns it."), t->text_dim);
    for (int i = SHOW_N; i < B_COUNT; i++) zui_button_draw(s, &g_btn[i]);
}

static void draw(zui_surface_t *s) {
    const zui_theme_t *t = zui_theme_get();
    const net_info_t *v = &g_net;
    char line[64];
    int32_t y = 92;
    status(s, v->up ? t->ok : v->link ? t->warn : t->error, net_state_text(v));
    if (g_edit) {
        draw_edit(s);
        note(s, g_note[0] ? g_note : tr("Automatic or static: click the button above."), g_note[0] ? t->warn : t->text_dim);
        return;
    }
    snprintf(line, sizeof(line), "eth0 (%s)", v->nic);
    y = row(s, y, tr("Network card"), line);
    y = row(s, y, tr("MAC address"), v->mac);
    y = row(s, y, tr("Addressing"), v->dhcp ? tr("Automatic (DHCP)") : tr("Static"));
    y = row(s, y, tr("IP address"), v->up ? v->ip : "-");         /* bağlantı yokken varsayılan adres gerçek değildir */
    y = row(s, y, tr("Subnet mask"), v->up ? v->mask : "-");
    y = row(s, y, tr("Gateway"), v->up ? v->gateway : "-");
    y = row(s, y, tr("DNS server"), v->up ? v->dns : "-");
    snprintf(line, sizeof(line), "%u / %u / %u", v->rx_packets, v->tx_packets, v->rx_dropped);
    row(s, y, tr("In / out / dropped"), line);
    if (g_admin && v->dhcp && v->link) g_btn[B_RENEW].state &= ~ZUI_STATE_DISABLED;
    else                               g_btn[B_RENEW].state |= ZUI_STATE_DISABLED;
    if (g_admin) g_btn[B_EDIT].state &= ~ZUI_STATE_DISABLED;
    else         g_btn[B_EDIT].state |= ZUI_STATE_DISABLED;
    for (int i = 0; i < SHOW_N; i++) zui_button_draw(s, &g_btn[i]);
    if (g_admin || g_note[0]) note(s, g_note, g_bad ? t->warn : t->ok);
    else                      note(s, tr("Only an administrator can change this."), t->text_dim);
}

static void tested(int status) {
    g_bad = status != 0;
    g_note = g_bad ? tr("No internet: the DNS server did not respond.") : tr("The internet connection works.");
}

static int event(const struct zx_event *ev) {
    int dirty = 0;
    if (g_edit) {
        int r = ev->type == ZX_EV_KEY_DOWN && ev->a == ZX_KEY_ESC ? 0 : form_event(&g_form, ev);
        if (r == 2) save();
        if (r && ev->type == ZX_EV_KEY_DOWN) return 1;
        dirty = r != 0;                                      /* kutudan çıkaran tık düğmeye de ulaşmalı */
        if (ev->type == ZX_EV_KEY_DOWN) {
            if (ev->a == ZX_KEY_ENTER) save();
            if (ev->a == ZX_KEY_ESC) g_edit = 0;
            return ev->a == ZX_KEY_ENTER || ev->a == ZX_KEY_ESC;
        }
    }
    for (int i = g_edit ? SHOW_N : 0, end = g_edit ? B_COUNT : SHOW_N; i < end; i++) {
        int b = zui_button_event(&g_btn[i], ev);
        dirty |= b != 0;
        if (b != 1) continue;
        switch (i) {
            case B_RENEW:
                g_bad = kctl("dhcp", 0, 0) < 0;
                g_note = g_bad ? tr("Could not request an address.") : tr("New address requested.");
                break;
            case B_TEST:
                g_bad = 1;
                g_note = run_child("settings.elf", "dns", tested) < 0 ? tr("Cannot start the test.") : tr("Testing...");
                break;
            case B_EDIT:   open_edit(); break;
            case B_SAVE:   save(); break;
            case B_CANCEL: g_edit = 0; g_note = ""; break;
            default:       read_form(); g_cfg.dhcp = !g_cfg.dhcp; fill_form(); g_note = ""; break;
        }
        return 1;
    }
    return dirty;
}

const page_t PAGE_NET = { "network", TR_N("Network"), init, refresh, draw, event };
