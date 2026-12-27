/* =============================================================================
 * ZeruX OS — Terminal
 * File: user_apps/apps/terminal/main.c
 * =============================================================================
 * Yerleşik: cd, pwd, clear, help, exit. Diğer sözcükler önce $PATH'te program
 * olarak aranır, yoksa kernel konsol komutu olarak çalışır.
 * "terminal test" ekran ve program katmanını penceresiz dener (systest çağırır).
 * Sol/sağ ok, Home, End, Delete satır içinde düzenler; yukarı/aşağı ok geçmişte gezer.
 * Tab komut ve dosya adını tamamlar. Ctrl+C programı durdurur, Ctrl+D girdisini bitirir.
 * Son 1000 satır saklanır: tekerlek, PgUp/PgDn ve sağdaki çubuk kaydırır.
 */
#include "screen.h"
#include "complete.h"
#include "job.h"
#include "apptest.h"
#include "redir.h"
#include "lang.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"
#include "zui.h"

#define LINE_CAP  256
#define MAX_WORDS 32
#define HIST_MAX  64
#define PAD       8
#define BAR       12                     /* sağdaki kaydırma çubuğunun yeri */

static char g_input[LINE_CAP], g_hist[HIST_MAX][LINE_CAP];
static int32_t g_len, g_cur;
static int  g_hist_n, g_hist_pos, g_scroll, g_rows, g_quit;
static const char *const BUILTIN[] = { "cd", "clear", "exit", "help", "pwd", 0 };

static void prompt(void) {
    char text[PATH_MAX + 64];
    shell_prompt(text, sizeof(text));
    scr_puts(text);
}

/* Satırı sözcüklere ayırır ("tırnak içi" tek sözcük). p değişir. */
static int split_words(char *p, char **words) {
    int n = 0;
    while (n < MAX_WORDS) {
        while (*p == ' ') p++;
        if (!*p) break;
        char end = ' ';
        if (*p == '"') { end = '"'; p++; }
        words[n++] = p;
        while (*p && *p != end) p++;
        if (*p) *p++ = '\0';
    }
    return n;
}

static void error_line(const char *what) {
    scr_puts(what);
    scr_puts(": ");
    scr_puts(strerror(errno));
    scr_puts("\n");
}

static void run_line(const char *line) {
    static char copy[LINE_CAP];
    char *w[MAX_WORDS], path[PATH_MAX];
    strcpy(copy, line);
    int n = split_words(copy, w);
    if (n == 0) return;

    if (!strcmp(w[0], "exit"))  { g_quit = 1; return; }
    if (!strcmp(w[0], "clear")) { scr_clear(); return; }
    if (!strcmp(w[0], "pwd"))   { scr_puts(getcwd(path, sizeof(path)) ? path : "?"); scr_puts("\n"); return; }
    if (!strcmp(w[0], "cd")) {
        if (chdir(n > 1 ? w[1] : getenv("HOME") ? getenv("HOME") : "/") < 0) error_line("cd");
        return;
    }
    if (!strcmp(w[0], "edit") || !strcmp(w[0], "selftest")) {
        scr_puts(tr("This command only works on the UART console.\n"));
        return;
    }
    if (!strcmp(w[0], "help")) {
        scr_puts(tr("Terminal: cd, pwd, clear, exit; command > file. Settings: config. Admin: sudo COMMAND. Ctrl+C stops, Ctrl+D ends the input.\n"));
        scr_puts(tr("Programs: ls /disk/fat0/bin. Kernel commands:\n"));
    }

    int found = path_find(w[0], path, sizeof(path)) == 0;
    if (!found && strchr(w[0], '/')) { scr_puts(w[0]); scr_puts(tr(": not found\n")); return; }
    static char cut[LINE_CAP];                       /* kernel komutu: "> dosya" olmadan */
    int file = redir_open(w, &n);
    if (file == REDIR_ERROR) { error_line(w[n - 1]); return; }
    strcpy(cut, line);
    if (file >= 0) *strrchr(cut, '>') = '\0';
    if (file >= 0 && strrchr(cut, '>')) *strrchr(cut, '>') = '\0';               /* ">>" */
    if (job_start(found ? path : 0, w, n, cut, file) < 0) error_line(w[0]);
    close(file);
}

static void set_input(const char *s) {
    strcpy(g_input, s);
    g_len = g_cur = (int32_t)strlen(g_input);
}

static void enter(void) {
    char line[LINE_CAP + 1];
    strcpy(line, g_input);
    if (!scr_input_hidden()) scr_puts(line);
    scr_puts("\n");
    set_input("");
    if (job_running()) {                       /* çalışan programın girdisi */
        int n = (int)strlen(line);
        line[n++] = '\n';
        job_send(line, n);
        return;
    }
    if (line[0]) {
        if (g_hist_n == HIST_MAX) {
            memmove(g_hist[0], g_hist[1], sizeof(g_hist[0]) * (HIST_MAX - 1));
            g_hist_n--;
        }
        strcpy(g_hist[g_hist_n++], line);
    }
    g_hist_pos = g_hist_n;
    run_line(line);
    if (!job_running() && !g_quit) prompt();
}

static void tab(void) {
    int32_t was = g_len;
    if (complete_line(g_input, LINE_CAP, &g_len, &g_cur, BUILTIN) < 2 || g_len != was) return;
    scr_puts(g_input);
    scr_puts("\n");
    complete_print(scr_width(), scr_puts);
    prompt();
}

static int max_scroll(void) { return scr_count() > g_rows ? scr_count() - g_rows : 0; }

/* Çubuğa basınca ya da çubuk sürüklenince; basılı değilse 0 */
static int on_bar(const struct zx_event *ev, const zui_surface_t *s) {
    static int held;
    if (ev->type == ZX_EV_MOUSE_DOWN) held = ev->a == ZX_BTN_LEFT && ev->x >= s->w - BAR;
    if (ev->type == ZX_EV_MOUSE_UP) held = 0;
    if (!held || s->h < 2) return 0;
    int32_t y = ev->y < 0 ? 0 : ev->y >= s->h ? s->h - 1 : ev->y;
    g_scroll = max_scroll() - y * max_scroll() / (s->h - 1);
    return 1;
}

static int on_key(const struct zx_event *ev, int page) {
    if (ev->a == ZX_KEY_PGUP) { g_scroll += page; return 1; }
    if (ev->a == ZX_KEY_PGDN) { g_scroll -= page; return 1; }
    g_scroll = 0;
    if (ev->mods & ZX_MOD_CTRL) {
        if (ev->a == 'c' || ev->a == 'C') {
            scr_puts(g_input);
            scr_puts("^C\n");
            set_input("");
            if (job_running()) job_kill();
            else prompt();
        } else if ((ev->a == 'd' || ev->a == 'D') && job_running()) {
            job_eof();
        } else if ((ev->a == 'l' || ev->a == 'L') && !job_running()) {
            scr_clear();
            prompt();
        }
        return 1;
    }
    if (ev->a == ZX_KEY_UP || ev->a == ZX_KEY_DOWN) {
        int p = g_hist_pos + (ev->a == ZX_KEY_UP ? -1 : 1);
        if (p < 0 || p > g_hist_n) return 0;
        g_hist_pos = p;
        set_input(p < g_hist_n ? g_hist[p] : "");
        return 1;
    }
    if (ev->a == ZX_KEY_TAB) { if (!job_running()) tab(); return 1; }
    if (ev->a == ZX_KEY_ENTER) { enter(); return 1; }
    return zui_line_edit(g_input, LINE_CAP, &g_len, &g_cur, ev);
}

static void draw(zui_window_t *w) {
    const zui_theme_t *t = zui_theme_get();
    zui_surface_t *s = &w->surf;
    int rows = (s->h - 2 * PAD) / t->font_h, cols = (s->w - PAD - BAR) / t->font_w;
    if (rows < 1) rows = 1;
    g_rows = rows;
    scr_set_width(cols);

    /* Yukarı kaydırılmışken gelen yeni satırlar okunan yeri kaydırmasın */
    static unsigned seen;
    if (g_scroll) g_scroll += (int)(scr_total() - seen);
    seen = scr_total();
    int count = scr_count();
    if (g_scroll > max_scroll()) g_scroll = max_scroll();
    if (g_scroll < 0) g_scroll = 0;
    int end = count - g_scroll, start = end > rows ? end - rows : 0;

    zui_clear(s, t->bg_deep);
    for (int i = start; i < end; i++) {
        int32_t y = PAD + (i - start) * t->font_h;
        const char *line = scr_line(i);
        zui_draw_text_over(s, PAD, y, line, t->text);
        if (i != count - 1) continue;
        /* Yazılan satır; sığmıyorsa imlecin olduğu yer görünsün */
        int32_t x = PAD + zui_text_width(line);
        int room = (s->w - BAR - x) / t->font_w - 1, col = zui_utf8_count(g_input, g_cur), skip = col > room ? col - room : 0;
        if (room < 1) continue;
        char stars[LINE_CAP];
        int len = zui_utf8_count(g_input, g_len);
        memset(stars, '*', len);
        stars[len] = '\0';
        zui_draw_text_clipped(s, x, y, (room + 1) * t->font_w, zui_utf8_skip(scr_input_hidden() ? stars : g_input, skip), job_running() ? t->warn : t->white, 0, t->bg_deep);
        zui_fill_rect(s, x + (col - skip) * t->font_w, y + t->font_h - 3, t->font_w, 2, t->accent_hi);
    }
    if (count > rows) zui_draw_scrollbar(s, s->w - 10, 2, s->h - 4, count, rows, start);
    zui_win_present(w);
}

static int screen_has(const char *text) {
    for (int i = 0; i < scr_count(); i++) if (strstr(scr_line(i), text)) return 1;
    return 0;
}

static int job_finish(int ms) {
    for (; ms > 0 && job_running(); ms -= 10) { job_pump(); if (job_running()) sleep(10); }
    return !job_running();
}

/* Yazılan satır Tab'dan sonra want oldu mu; aday sayısı n (n < 0: bakılmaz) */
static int tab_gives(const char *typed, const char *want, int n) {
    set_input(typed);
    int got = complete_line(g_input, LINE_CAP, &g_len, &g_cur, BUILTIN), ok = !strcmp(g_input, want) && (n < 0 || got == n);
    if (!ok) printf("       Tab: '%s' -> '%s' (%d)\n", typed, g_input, got);
    set_input("");
    return ok;
}

static void tab_test(void) {
    #define T "/disk/fat0/var/tab"
    mkdir(T);
    mkdir(T "/Yeni klasör");                                 /* lang-ok */
    int a = creat(T "/rapor-bir.txt"), b = creat(T "/rapor-iki.txt");
    close(a);
    close(b);
    app_check(tab_gives("whoa", "whoami ", 1) && tab_gives("sudo whoa", "sudo whoami ", 1) && tab_gives("cle", "clear ", 1) && tab_gives("yok-boyle", "yok-boyle", 0) &&
              tab_gives("", "", 0), "terminal: Tab program ve yerlesik komutu tamamlar");
    app_check(tab_gives("memi", "meminfo ", 1), "terminal: Tab kernel komutunu tamamlar");
    app_check(tab_gives("cat " T "/ra", "cat " T "/rapor-", 2) && tab_gives("cat " T "/rapor-", "cat " T "/rapor-", 2) &&
              tab_gives("cat " T "/RAPOR-B", "cat " T "/rapor-bir.txt ", 1), "terminal: Tab dosyada ortak yere kadar uzatir");
    app_check(tab_gives("cd " T "/ye", "cd \"" T "/Yeni klasör/", 1) && tab_gives("cd \"" T "/Yeni kl", "cd \"" T "/Yeni klasör/", 1) &&   /* lang-ok */
              tab_gives("cd " T "/ra", "cd " T "/ra", 0), "terminal: bosluklu klasor tirnaga alinir, cd dosya onermez");
    unlink(T "/rapor-bir.txt");
    unlink(T "/rapor-iki.txt");
    rmdir(T "/Yeni klasör");                                 /* lang-ok */
    rmdir(T);
    #undef T
}

static int self_test(const char *self) {
    scr_clear();
    scr_set_width(20);
    scr_puts("bir\n\033[31miki\033[0m\tx\buc\n");
    app_check(scr_count() == 3 && !strcmp(scr_line(0), "bir") && !strcmp(scr_line(1), "iki     uc"),
              "terminal: satir, sekme, geri silme ve ANSI dizileri");
    scr_puts("0123456789012345678901234");
    app_check(scr_count() == 4 && strlen(scr_line(2)) == 20 && !strcmp(scr_line(3), "01234"), "terminal: uzun satir alta geciyor");
    for (int i = 0; i < SCR_LINES + 50; i++) scr_puts("doldur\n");
    app_check(scr_count() == SCR_LINES, "terminal: ekran tamponu sinirli");

    char echo[PATH_MAX], me[PATH_MAX], *w1[] = { "echo", "merhaba-boru" }, *w2[] = { "terminal", "--cat" };
    scr_clear();
    scr_set_width(100);
    app_check(!path_find("echo", echo, sizeof(echo)) && !job_start(echo, w1, 2, 0, -1) && job_finish(5000) &&
              screen_has("merhaba-boru"), "terminal: program ciktisi ekranda");
    app_check(!job_start(0, 0, 0, "meminfo", -1) && job_finish(5000) && screen_has("RAM"), "terminal: kernel komutu ciktisi ekranda");
    app_check(!path_find(self, me, sizeof(me)) && !job_start(me, w2, 2, 0, -1), "terminal: girdi okuyan program basladi");
    job_send("yanki\n", 6);
    job_eof();
    app_check(job_finish(5000) && screen_has("yanki"), "terminal: girdi ve Ctrl+D programa ulasiyor");
    int started = !job_start(me, w2, 2, 0, -1);
    job_kill();
    app_check(started && job_finish(5000), "terminal: Ctrl+C programi bitiriyor");
    job_shutdown();

    #define OUT "/disk/fat0/var/terminal.txt"
    char b[64];
    run_line("echo yonlendirildi > " OUT);
    int done = job_finish(5000);
    run_line("meminfo >> " OUT);
    done = job_finish(5000) && done;
    int fd = open(OUT, O_RDONLY), r = fd >= 0 ? read(fd, b, sizeof(b)) : 0;
    if (fd >= 0) close(fd);
    unlink(OUT);
    app_check(done && r > 20 && !strncmp(b, "yonlendirildi\n", 14) && !screen_has("yonlendirildi"), "terminal: program ve kernel komutunun ciktisi dosyaya yonlenir");
    scr_puts("Parola: \033[8m");
    int hid = scr_input_hidden();
    scr_puts("\033[28m");
    app_check(hid && !scr_input_hidden(), "terminal: parola sorulurken yazilan gizlenir");
    tab_test();
    return g_apptest_fail != 0;
}

int main(int argc, char **argv) {
    if (job_is_helper(argc, argv)) return job_helper(argv);
    if (argc > 1 && !strcmp(argv[1], "test")) return self_test("terminal");
    if (argc > 1 && !strcmp(argv[1], "--cat")) {           /* testin girdi okuyan programı */
        char b[64];
        for (int n; (n = read(STDIN, b, sizeof(b))) > 0; ) write(STDOUT, b, n);
        return 0;
    }

    zui_theme_load_cfg(ZUI_THEME_PATH);
    zui_window_t win;
    if (zui_win_open(&win, "Terminal", ZX_WIN_POS_AUTO, ZX_WIN_POS_AUTO, 640, 400, 0, ZX_WIN_LAYER_NORMAL) < 0) {
        printf("terminal: cannot open window: %s\n", strerror(errno));
        return 1;
    }
    zwin_set_min_size(win.id, 320, 180);
    scr_set_width((win.surf.w - PAD - BAR) / 8);
    if (getenv("HOME")) chdir(getenv("HOME"));
    scr_clear();
    scr_puts(tr("ZeruX Terminal - 'help' lists the commands, Ctrl+C stops a program\n"));
    prompt();
    draw(&win);

    while (!g_quit) {
        struct zx_event ev;
        int was_running = job_running();
        int r = zui_win_poll(&win, &ev, was_running ? 20 : 200), dirty = job_pump();
        if (r < 0) break;
        if (was_running && !job_running()) { prompt(); dirty = 1; }
        for (; r == 1 && !g_quit; r = zui_win_poll(&win, &ev, 0)) {      /* biriken olayları tek çizimde işle */
            if (ev.type == ZX_EV_CLOSE) g_quit = 1;
            else if (ev.type == ZX_EV_RESIZE) { zui_win_remap(&win); dirty = 1; }
            else if (ev.type == ZX_EV_MOUSE_WHEEL) { g_scroll += ev.a > 0 ? 3 : -3; dirty = 1; }
            else if (ev.type >= ZX_EV_MOUSE_MOVE && ev.type <= ZX_EV_MOUSE_UP) dirty |= on_bar(&ev, &win.surf);
            else if (ev.type == ZX_EV_KEY_DOWN) dirty |= on_key(&ev, win.surf.h / 16 - 2);
        }
        if (dirty && !g_quit) draw(&win);
    }
    zui_win_close(&win);
    job_shutdown();                 /* pencere kapanınca içindeki program da biter */
    return 0;
}
