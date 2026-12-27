/* =============================================================================
 * ZeruX OS — Kullanıcı Alanı GUI API Test Programı (Adım 1)
 * File: user_apps/bin/guitest.c
 * =============================================================================
 * Kullanım:
 *   guitest          -> otomatik testler ([PASS]/[FAIL] gui: ...)
 *   guitest child    -> pencere açıp kapatmadan çıkar (temizlik testi)
 *   guitest demo     -> ekranda etkileşimli örnek pencere açar
 */
#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "zwin.h"

static int g_pass = 0, g_fail = 0;

static int check(int cond, const char *what) {
    if (cond) {
        g_pass++;
        printf("[PASS] gui: %s\n", what);
    } else {
        g_fail++;
        printf("[FAIL] gui: %s\n", what);
    }
    return cond;
}

static int run_child_leak(int exec) {
    int id = zwin_open("CocukPencere", 80, 80, 160, 100, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL);
    if (id < 0) return 2;
    struct zx_win_surface sf;
    if (zwin_map(id, &sf) < 0) return 3;
    uint32_t *px = (uint32_t *)sf.pixels;
    px[0] = 0x0035B4E6u;
    /* Bilerek kapatmadan başka programa dönüş: kernel pencereyi ve yüzeyi temizlemeli */
    if (exec) {
        const char *av[] = { "echo", "exec-tamam", 0 };
        execvp("echo", av);
        return 4;
    }
    return 0;
}

static int run_demo(void) {
    struct zx_screen_info scr;
    int sw = 1024, sh = 768;
    if (zwin_get_screen(&scr) == 0 && scr.width > 0) {
        sw = (int)scr.width;
        sh = (int)scr.height;
    }
    int id = zwin_open("ZeruX GUI Demo", (sw - 360) / 2, (sh - 220) / 2,
                       360, 220, 0, ZX_WIN_LAYER_NORMAL);
    if (id < 0) { printf("Pencere acilamadi (%d)\n", errno); return 1; }

    struct zx_win_surface sf;
    if (zwin_map(id, &sf) < 0) { printf("Yuzey haritalanamadi (%d)\n", errno); zwin_destroy(id); return 1; }

    uint32_t *px = (uint32_t *)sf.pixels;
    for (uint32_t y = 0; y < sf.height; y++) {
        for (uint32_t x = 0; x < sf.width; x++) {
            px[y * sf.pitch + x] = (x == 0 || y == 0 || x + 1 == sf.width || y + 1 == sf.height)
                ? 0x0035B4E6u : 0x000B1A2Bu;
        }
    }
    zwin_damage(id, 0);

    struct zx_event ev;
    int running = 1;
    while (running) {
        int r = zwin_event(id, &ev, 100);
        if (r < 0) break;
        if (r == 0) continue;
        if (ev.type == ZX_EV_CLOSE) {
            running = 0;
        } else if (ev.type == ZX_EV_RESIZE) {
            if (zwin_map(id, &sf) == 0) {
                px = (uint32_t *)sf.pixels;
                for (uint32_t i = 0; i < sf.width * sf.height; i++) px[i] = 0x0010233Bu;
                zwin_damage(id, 0);
            }
        } else if (ev.type == ZX_EV_MOUSE_DOWN && ev.x >= 0 && ev.y >= 0 &&
                   (uint32_t)ev.x < sf.width && (uint32_t)ev.y < sf.height) {
            uint32_t col = (ev.a == ZX_BTN_RIGHT) ? 0x00FF6B81u : 0x006FF3FAu;
            for (int dy = -6; dy <= 6; dy++) {
                for (int dx = -6; dx <= 6; dx++) {
                    int nx = ev.x + dx, ny = ev.y + dy;
                    if (nx >= 0 && ny >= 0 && (uint32_t)nx < sf.width && (uint32_t)ny < sf.height) {
                        px[ny * sf.pitch + nx] = col;
                    }
                }
            }
            zwin_damage_rect(id, ev.x - 6, ev.y - 6, 13, 13);
        } else if (ev.type == ZX_EV_KEY_DOWN && ev.a == ZX_KEY_ESC) {
            running = 0;
        }
    }
    zwin_destroy(id);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "child")) return run_child_leak(argc > 2);
    if (argc > 1 && !strcmp(argv[1], "demo"))  return run_demo();

    /* 1. Geçersiz işaretçi ve boyut denetimleri */
    check(syscall1(ZX_SYS_WIN_CREATE, 0) < 0, "gecersiz CREATE isaretcisi reddedilir");
    check(syscall1(ZX_SYS_WIN_CREATE, 0x00100000) < 0, "kernel adresli CREATE reddedilir");
    check(zwin_open("Kotuboyut", 0, 0, 0, 100, 0, ZX_WIN_LAYER_NORMAL) < 0, "sifir genislik reddedilir");
    check(zwin_open("Devboyut", 0, 0, 4096, 100, 0, ZX_WIN_LAYER_NORMAL) < 0, "dev boyut reddedilir");
    check(zwin_open("Katman", 0, 0, 100, 100, 0, 99) < 0, "gecersiz katman reddedilir");
    check(syscall2(ZX_SYS_WIN_MAP, 0, 0) < 0, "gecersiz MAP isaretcisi reddedilir");
    check(syscall3(ZX_SYS_WIN_EVENT, 0, 0, 0) < 0, "gecersiz EVENT isaretcisi reddedilir");
    check(syscall3(ZX_SYS_WIN_GET, -1, ZX_WIN_GET_SCREEN, 0x00100000) < 0, "kernel adresli GET reddedilir");
    check(zwin_destroy(999) < 0 && zwin_destroy(-1) < 0, "gecersiz DESTROY id reddedilir");

    /* 2. Ekran bilgisi ve fare durumu */
    struct zx_screen_info scr;
    struct zx_mouse_state ms;
    memset(&scr, 0, sizeof(scr));
    memset(&ms, 0, sizeof(ms));
    zwin_get_screen(&scr);
    check(zwin_get_mouse(&ms) == 0, "fare durumu okunuyor");

    /* 3. Pencere oluştur, haritala, çiz, hasar bildir, özellik değiştir, listele */
    int id = zwin_open("GuiTest", 40, 50, 200, 120, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL);
    if (check(id >= 0, "kullanici penceresi acildi")) {
        struct zx_win_surface sf;
        memset(&sf, 0, sizeof(sf));
        if (check(zwin_map(id, &sf) == 0 && sf.pixels != 0 && sf.width == 200 && sf.height == 120,
                  "paylasilan yuzey haritalandi")) {
            uint32_t *px = (uint32_t *)sf.pixels;
            px[0] = 0x00123456u;
            px[sf.width * sf.height - 1] = 0x00654321u;
            check(px[0] == 0x00123456u && px[sf.width * sf.height - 1] == 0x00654321u,
                  "yuzeye piksel yazilip okunuyor");
            check(zwin_damage_rect(id, 0, 0, 100, 60) == 0, "hasar bolgesi bildirildi");
            check(zwin_damage(id, 0) == 0, "tam yuzey hasari bildirildi");
            struct zx_rect bad = { 0, 0, -5, 10 };
            check(zwin_damage(id, &bad) < 0, "negatif hasar reddedilir");
        }
        check(zwin_set_title(id, "YeniBaslik") == 0, "baslik degisti");
        check(zwin_set_pos(id, 60, 70) == 0, "konum degisti");
        check(zwin_set_min_size(id, 100, 80) == 0, "en kucuk boyut ayarlandi");

        struct zx_win_info info;
        check(zwin_get_info(id, &info) == 0 && !strcmp(info.title, "YeniBaslik") &&
              info.x == 60 && info.y == 70, "pencere bilgisi dogru");

        struct zx_win_info list[ZX_WIN_MAX];
        int cnt = zwin_list(list, ZX_WIN_MAX);
        int found = 0;
        for (int i = 0; i < cnt; i++) if (list[i].id == id) found = 1;
        check(cnt > 0 && found, "pencere listesi acik pencereyi iceriyor");

        struct zx_event ev;
        /* Boyut değişince eski yüzey, yeniden WIN_MAP çağrılana kadar yazılabilir kalmalı */
        if (sf.pixels && check(zwin_set_size(id, 320, 240) == 0, "boyut degisti")) {
            uint32_t *old = (uint32_t *)sf.pixels;
            for (uint32_t i = 0; i < sf.width * sf.height; i++) old[i] = 0x00FF00FFu;
            int resized = 0;
            while (zwin_event(id, &ev, 0) == 1) if (ev.type == ZX_EV_RESIZE) resized = ev.x == 320 && ev.y == 240;
            check(resized, "RESIZE olayi yeni boyutu bildiriyor");
            check(zwin_map(id, &sf) == 0 && sf.width == 320 && sf.height == 240, "yeni yuzey haritalandi");
            uint32_t *px = (uint32_t *)sf.pixels;
            check(px[0] == 0x00123456u, "eski goruntu yeni yuzeye tasindi");
            px[320 * 240 - 1] = 1;
        }
        check(zwin_event(id, &ev, 0) >= 0, "zaman asimsiz olay sorgusu dondu");
        check(zwin_destroy(id) == 0, "pencere kapatildi");
    }

    /* 4. 40 kez aç/kapat */
    int ok40 = 1;
    for (int i = 0; i < 40; i++) {
        int wid = zwin_open("Dongu", 10, 10, 128, 96, ZX_WIN_FLAG_HIDDEN, ZX_WIN_LAYER_NORMAL);
        struct zx_win_surface sf;
        if (wid < 0 || zwin_map(wid, &sf) < 0 || zwin_destroy(wid) < 0) { ok40 = 0; break; }
        sleep(25);
    }
    check(ok40, "40 kez pencere ac/haritala/kapat sorunsuz");

    /* 5. Pencereyi kapatmadan çıkan ve execve ile başka programa dönüşen çocuk */
    for (int k = 0; k < 2; k++) {
        const char *av[] = { "guitest", "child", k ? "exec" : 0, 0 };
        int pid = spawnvp("guitest", av), st = -1;
        check(pid > 0 && wait_pid(pid, &st) == pid && st == 0,
              k ? "penceresi olan surec execve yapti" : "cocuk surec pencere acip cikti");
        sleep(80);
        struct zx_win_info list[ZX_WIN_MAX];
        int cnt = zwin_list(list, ZX_WIN_MAX), leaked = 0;
        for (int i = 0; i < cnt; i++) if (!strcmp(list[i].title, "CocukPencere")) leaked = 1;
        check(!leaked, k ? "execve eski pencereyi kapatti" : "olen surecin penceresi otomatik kapandi");
    }

    printf("=== SONUC: %d/%d gui testi basarili ===\n", g_pass, g_pass + g_fail);
    return g_fail;
}
