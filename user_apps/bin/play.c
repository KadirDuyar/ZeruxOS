/* =============================================================================
 * play — ses dosyası ya da sistem sesi çalar
 * =============================================================================
 *   play DOSYA [ses düzeyi 0-100]     WAV ya da MP3
 *   play startup | login | shutdown | notify | error | click | open | close | attach | detach
 *   play test                         denetim (systest çağırır)
 *
 * Aygıtı paylaşır: başka program çalarken ikisi birlikte duyulur. Sistem seslerinde aygıt yoksa sessizce çıkar.
 */
#include "apptest.h"
#include "lang.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"
#include "zsplay.h"

#define QUEUE_MS 160                     /* aygıtın kuyruğu: çıkmadan önce son sesler de duyulsun */

static zs_player_t g_p;

static int play(void) {
    int r;
    while ((r = zs_player_pump(&g_p)) > 0) sleep(20);
    if (r == 0) sleep(QUEUE_MS);
    return r;
}

/* ── Test ───────────────────────────────────────────────────────────────── */

static char g_path[ZX_PATH_MAX];

static void le(uint8_t *p, uint32_t v, int n) { while (n--) { *p++ = (uint8_t)v; v >>= 8; } }

/* 0,5 sn, 24000 Hz, tek kanal testere dişi */
static int make_wav(void) {
    static uint8_t w[44 + 24000];
    memcpy(w, "RIFF....WAVEfmt ", 16);
    le(w + 4, sizeof(w) - 8, 4);
    le(w + 16, 16, 4); le(w + 20, 1, 2); le(w + 22, 1, 2); le(w + 24, 24000, 4);
    le(w + 28, 48000, 4); le(w + 32, 2, 2); le(w + 34, 16, 2);
    memcpy(w + 36, "data", 4);
    le(w + 40, 24000, 4);
    for (uint32_t i = 0; i < 12000; i++) le(w + 44 + i * 2, (i % 100) * 40, 2);
    int fd = creat(g_path), ok = fd >= 0 && write(fd, w, sizeof(w)) == (int)sizeof(w);
    if (fd >= 0) close(fd);
    return ok;
}

static int self_test(void) {
    static int16_t out[1024 * 2];
    int loud = 0, all = 1;
    app_check(zs_player_init(&g_p) == 0, "play: karistirici acildi");
    for (int i = 0; i < ZS_SFX_COUNT; i++) {
        all &= zs_sfx_play(g_p.mix, i, 100) > 0;
        for (loud = 0; zs_mixer_active(g_p.mix); ) {
            zs_mix(g_p.mix, out, 1024);
            for (int k = 0; k < 2048; k++) loud |= out[k] > 2000;
        }
        all &= loud;
    }
    app_check(all, "play: butun sistem sesleri uretildi");

    if (sec_data_dir(g_path, sizeof(g_path) - 12) < 0) g_path[0] = '\0';
    strcat(g_path, "/test.wav");
    app_check(make_wav() && zs_player_open(&g_p, g_path) == 0 && g_p.rate == 24000 && g_p.channels == 1 && g_p.total_ms == 500,
              "play: WAV acildi, hizi ve suresi dogru");
    uint32_t n = 0;
    while (zs_player_active(&g_p) && n < 100000) { zs_mix(g_p.mix, out, 256); n += 256; }
    app_check(n >= 24000 && n < 25000, "play: 24000 Hz, 48000 Hz'e dogru surede cevrildi");
    app_check(zs_player_seek(&g_p, 500) == 0 && zs_player_ms(&g_p) <= 250, "play: ortasindan baslatildi");
    for (n = 0; zs_player_active(&g_p) && n < 100000; n += 256) zs_mix(g_p.mix, out, 256);
    app_check(n >= 12000 && n < 13000, "play: ortadan sona kalan sure dogru");

    int fd = open(g_path, O_WRONLY | O_TRUNC);
    if (fd >= 0) { write(fd, "RIFF bozuk dosya", 16); close(fd); }
    app_check(zs_player_open(&g_p, g_path) < 0 && !zs_player_active(&g_p) && zs_player_open(&g_p, "/disk/fat0/yok.mp3") == ZS_ERR_IO,
              "play: bozuk ve olmayan dosya reddedilir");

    int pcm = pcm_open();
    if (pcm < 0) {
        app_check(errno == ENOENT, "play: aygit yok, calma denenmedi");
    } else {
        int more[16], k = 0, both = 0;
        while (k < 16 && (more[k] = pcm_open()) >= 0) k++;
        app_check(k >= 1 && k < 16 && errno == EBUSY, "play: birden cok program birlikte calabilir, sayisi sinirli");
        memset(out, 0, sizeof(out));
        if (k) both = write(pcm, out, sizeof(out)) == (int)sizeof(out) && write(more[0], out, sizeof(out)) == (int)sizeof(out);
        while (k--) close(more[k]);
        app_check(both, "play: iki program ayni anda yazabilir");
        app_check(write(pcm, out, 3) < 0 && errno == EINVAL, "play: yarim kare reddedilir");
        app_check(write(pcm, (void *)0x100000, 4096) < 0 && errno == EFAULT, "play: kernel adresinden calinamaz");
        close(pcm);
        make_wav();
        int t = uptime_ms(), r = zs_player_open(&g_p, g_path) == 0 ? play() : -1;
        t = uptime_ms() - t;
        app_check(r == 0 && t >= 400 && t < 2500, "play: dosya aygitta gercek suresinde calindi");
        pcm = pcm_open();
        app_check(pcm >= 0, "play: bitince aygit bosaldi");
        if (pcm >= 0) close(pcm);
    }
    zs_player_free(&g_p);
    unlink(g_path);
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf(tr("Usage: play FILE [0-100]\n       play startup|login|shutdown|notify|error|click|open|close|attach|detach\n"));
        return 1;
    }
    if (!strcmp(argv[1], "test")) return self_test();

    int r = zs_player_init(&g_p);
    if (argc > 2) zs_player_volume(&g_p, (uint32_t)atoi(argv[2]));
    static const char *const OLD[ZS_SFX_COUNT] = { "acilis", "oturum", "kapanis", "bildirim", "hata", "tik", "ac", "kapat", "tak", "cikar" };      /* 0.2'deki adlar */
    for (int i = 0; r == 0 && i < ZS_SFX_COUNT; i++)
        if (!strcmp(argv[1], zs_sfx_name(i)) || !strcmp(argv[1], OLD[i])) {
            r = zs_sfx_play(g_p.mix, i, g_p.volume);
            return r < 0 || (play() < 0 && errno != ENOENT && errno != EBUSY);
        }
    if (r == 0) r = zs_player_open(&g_p, argv[1]);
    if (r < 0) { printf("play: %s: %s\n", argv[1], zs_error(r)); return 1; }
    printf(tr("%s: %s, %u Hz, %u channels\n"), argv[1], g_p.type == ZS_MP3 ? "MP3" : "WAV", g_p.rate, g_p.channels);
    if (play() < 0) { printf("play: %s\n", errno == ENOENT ? tr("no sound device") : errno == EBUSY ? tr("too many programs are playing sound") : strerror(errno)); return 1; }
    return 0;
}
