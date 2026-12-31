/* =============================================================================
 * telnetd — ZeruX uzaktan yönetim servisi (Telnet, RFC 854/857/858)
 * =============================================================================
 * Sistemin dışarıya açık TEK yönetim yoludur; metin tabanlıdır, masaüstü vermez.
 * Sıradan istemcilerle çalışır: Linux/Windows telnet, PuTTY (Telnet kipi).
 *
 * Kullanım:  telnetd [port]              (init başlatır; varsayılan port 23)
 *
 * Giriş: parolası olan bir hesap (hesap.h). Ayarlar > Uzak bağlantı ya da "config remote.telnet" açar.
 * Parola yerine anahtar: ad olarak "key:<hesap>" yazılır, sorulan sayıya anahtarla hesaplanan yanıt verilir
 * (hesap_key; istemcisi tools/zx.py). Anahtar ağdan geçmez ama oturumun geri kalanı yine şifresizdir.
 * Oturum o hesabın kimliği ve yetkileriyle sürer. Telnet
 * şifreleme yapmaz: parola ağda açık gider, yalnızca güvenilen ağda kullanılmalıdır.
 *
 * Her bağlantı ayrı bir işlemdir (telnetd --session ...): bir oturumun çökmesi
 * diğerlerini ve servisi etkilemez. Komut arama sırası:
 *   1. oturumun kendi komutları (cd, pwd, clear, run, help, exit)
 *   2. PATH'teki programlar — girdi/çıktıları oturuma bağlanır, Ctrl+C sonlandırır
 *   3. kernel konsol komutları (/live/ctl üzerinden)
 * =============================================================================
 */
#include "stdio.h"
#include "lang.h"
#include "string.h"
#include "stdlib.h"
#include "syscall.h"
#include "hesap.h"
#include "sysinfo.h"
#include "redir.h"
#include "complete.h"
#include <poll.h>

#define SELF           "/disk/fat0/bin/telnetd.elf"
#define MAX_SESSIONS   4
#define LOGIN_TRIES    3
#define LOGIN_TIMEOUT  60000              /* ms */
#define IDLE_TIMEOUT   (15 * 60 * 1000)   /* ms: komut satırında bekleyen oturum kapanır */
#define LINE_CAP       256
#define MAX_WORDS      24
#define HISTORY        8

/* Telnet komutları ve seçenekleri */
enum { SE = 240, BRK = 243, IP = 244, AYT = 246, EC = 247, EL = 248, SB = 250,
       WILL = 251, WONT = 252, DO = 253, DONT = 254, IAC = 255 };
enum { OPT_ECHO = 1, OPT_SGA = 3 };

/* Tuş kodları: 0-255 karakter, diğerleri özel */
enum { K_NONE = -1, K_CLOSED = -2, K_TIMEOUT = -3, K_UP = 256, K_DOWN = 257 };
enum { CTRL_C = 3, CTRL_D = 4, CTRL_U = 21 };

static int g_sock = -1;
static int g_closed = 0;        /* istemci gitti: oturum biter */
static int g_echo = 1;          /* yankıyı biz yapıyoruz (istemci DONT ECHO derse 0) */

/* ── Çıkış ───────────────────────────────────────────────────────────── */

static void sock_write(const void *buf, int len) {
    const char *p = (const char *)buf;
    while (len > 0 && !g_closed) {
        int w = write(g_sock, p, len);
        if (w <= 0) { g_closed = 1; return; }
        p += w;
        len -= w;
    }
}

/* Metni NVT biçimine çevirir: "\n" -> CR LF, 255 -> IAC IAC */
static void out_write(const char *s, int len) {
    static char prev = 0;
    char buf[512];
    int n = 0;
    for (int i = 0; i < len; i++) {
        if (n > (int)sizeof(buf) - 2) { sock_write(buf, n); n = 0; }
        if (s[i] == '\n' && prev != '\r') buf[n++] = '\r';
        else if ((unsigned char)s[i] == IAC) buf[n++] = (char)IAC;
        buf[n++] = s[i];
        prev = s[i];
    }
    if (n > 0) sock_write(buf, n);
}

static void out_str(const char *s) { out_write(s, strlen(s)); }
static void echo_str(const char *s) { if (g_echo) out_str(s); }

/* ── Giriş: telnet protokolünü ayıklayıp tuş kodu üretir ─────────────── */

static void send_opt(int cmd, int opt) {
    unsigned char b[3] = { IAC, (unsigned char)cmd, (unsigned char)opt };
    sock_write(b, 3);
}

/* Başta yalnızca WILL ECHO, WILL SGA, DO SGA önerdik. Onaylara yanıt verilmez
 * (sonsuz pazarlık olmasın), bilinmeyen her seçenek reddedilir. */
static void negotiate(int cmd, int opt) {
    if (cmd == DO && opt != OPT_ECHO && opt != OPT_SGA) send_opt(WONT, opt);
    else if (cmd == WILL && opt != OPT_SGA) send_opt(DONT, opt);
    else if (cmd == DONT && opt == OPT_ECHO && g_echo) { g_echo = 0; send_opt(WONT, OPT_ECHO); }
}

static int decode(unsigned char b) {
    static enum { S_DATA, S_IAC, S_OPT, S_SB, S_SB_IAC, S_ESC, S_CSI } st = S_DATA;
    static int cmd = 0, last_cr = 0;

    switch (st) {
        case S_IAC:
            st = S_DATA;
            if (b == IAC) return IAC;                           /* veri olarak 255 */
            if (b >= WILL && b <= DONT) { cmd = b; st = S_OPT; }
            else if (b == SB) st = S_SB;
            else if (b == IP || b == BRK) return CTRL_C;
            else if (b == EC) return '\b';
            else if (b == EL) return CTRL_U;
            else if (b == AYT) out_str(tr("\n[ZeruX is here]\n"));
            return K_NONE;
        case S_OPT:    st = S_DATA; negotiate(cmd, b); return K_NONE;
        case S_SB:     if (b == IAC) st = S_SB_IAC; return K_NONE;
        case S_SB_IAC: st = (b == SE) ? S_DATA : S_SB; return K_NONE;
        default: break;
    }
    if (b == IAC) { st = S_IAC; return K_NONE; }
    if (st == S_ESC) { st = (b == '[' || b == 'O') ? S_CSI : S_DATA; return K_NONE; }
    if (st == S_CSI) {
        if ((b >= '0' && b <= '9') || b == ';') return K_NONE;
        st = S_DATA;
        return b == 'A' ? K_UP : b == 'B' ? K_DOWN : K_NONE;
    }
    int after_cr = last_cr;
    last_cr = (b == '\r');
    if (after_cr && (b == '\n' || b == 0)) return K_NONE;       /* CR LF / CR NUL tek Enter */
    if (b == '\r') return '\n';
    if (b == 27) { st = S_ESC; return K_NONE; }
    return b;
}

static unsigned char g_in[256];
static int g_in_len = 0, g_in_pos = 0;

/* Tampondaki sıradaki tuş; yoksa K_NONE */
static int key_buffered(void) {
    while (g_in_pos < g_in_len) {
        int k = decode(g_in[g_in_pos++]);
        if (k != K_NONE) return k;
    }
    return K_NONE;
}

/* Soketten tamponu doldurur (veri hazır olmalı); bağlantı bittiyse g_closed */
static void input_fill(void) {
    g_in_pos = 0;
    g_in_len = read(g_sock, g_in, sizeof(g_in));
    if (g_in_len <= 0) { g_in_len = 0; g_closed = 1; }
}

static int key_wait(int timeout_ms) {
    for (;;) {
        int k = key_buffered();
        if (k != K_NONE) return k;
        if (g_closed) return K_CLOSED;
        struct pollfd pf = { g_sock, POLLIN, 0 };
        int r = poll(&pf, 1, timeout_ms);
        if (r == 0) return K_TIMEOUT;
        if (r < 0 || !(pf.revents & POLLIN)) { g_closed = 1; return K_CLOSED; }
        input_fill();
    }
}

/* ── Satır düzenleyici ───────────────────────────────────────────────── */

typedef struct {
    char buf[LINE_CAP];
    int  len;
    int  hidden;        /* parola: '*' yankılanır */
    int  hist_pos;      /* 0 = yeni satır, n = n. önceki komut; -1 = geçmiş kapalı */
} line_t;

enum { L_MORE, L_DONE, L_INTR, L_EOF };

static char g_hist[HISTORY][LINE_CAP];
static int  g_hist_n = 0;       /* toplam eklenen */

static void hist_add(const char *s) {
    if (g_hist_n && !strcmp(g_hist[(g_hist_n - 1) % HISTORY], s)) return;
    strcpy(g_hist[g_hist_n++ % HISTORY], s);
}

static void line_erase(line_t *l) {
    if (l->len <= 0) return;
    while (l->len > 1 && ((unsigned char)l->buf[l->len - 1] & 0xC0) == 0x80) l->len--;  /* UTF-8 */
    l->len--;
    echo_str("\b \b");
}

static void line_history(line_t *l, int dir) {
    int max = g_hist_n < HISTORY ? g_hist_n : HISTORY, pos = l->hist_pos + dir;
    if (l->hist_pos < 0 || pos < 0 || pos > max) return;
    while (l->len > 0) line_erase(l);
    l->hist_pos = pos;
    if (pos > 0) {
        strcpy(l->buf, g_hist[(g_hist_n - pos) % HISTORY]);
        l->len = strlen(l->buf);
        echo_str(l->buf);
    }
}

static char g_prompt[PATH_MAX + 64];

static void line_complete(line_t *l) {
    static const char *const BUILTIN[] = { "cd", "clear", "exit", "help", "pwd", 0 };
    char now[LINE_CAP];
    int32_t len = l->len, cur = l->len;
    strcpy(now, l->buf);
    int n = complete_line(now, LINE_CAP - 2, &len, &cur, BUILTIN);
    if (n < 1) return;
    if (len == l->len && n > 1) {
        out_str("\n");
        complete_print(80, out_str);
        out_str(g_prompt);
    } else {
        while (l->len > 0) line_erase(l);
        strcpy(l->buf, now);
        l->len = len;
    }
    out_str(l->buf);
}

static int line_key(line_t *l, int k) {
    switch (k) {
        case '\n':   echo_str("\n"); l->buf[l->len] = '\0'; return L_DONE;
        case CTRL_C: echo_str("^C\n"); l->len = 0; return L_INTR;
        case CTRL_D: return l->len ? L_MORE : L_EOF;
        case CTRL_U: while (l->len > 0) line_erase(l); return L_MORE;
        case '\b': case 127: line_erase(l); return L_MORE;
        case K_UP:   line_history(l, +1); return L_MORE;
        case K_DOWN: line_history(l, -1); return L_MORE;
        case '\t':   if (l->hist_pos >= 0) { line_complete(l); return L_MORE; } k = ' '; break;
        default: break;
    }
    if (k >= ' ' && k < 256 && l->len < LINE_CAP - 2) {     /* '\n' + '\0' için yer kalsın */
        char c[2] = { (char)k, '\0' };
        l->buf[l->len++] = c[0];
        l->buf[l->len] = '\0';
        echo_str(l->hidden ? "*" : c);
    }
    return L_MORE;
}

/* Bir satır okur: L_DONE | L_INTR | L_EOF (Ctrl+D, kapanma veya zaman aşımı) */
static int line_read(line_t *l, int hidden, int history, int timeout_ms) {
    memset(l, 0, sizeof(*l));
    l->hidden = hidden;
    l->hist_pos = history ? 0 : -1;
    for (;;) {
        int k = key_wait(timeout_ms);
        if (k == K_TIMEOUT) out_str(tr("\nTimed out, closing the connection.\n"));
        if (k == K_TIMEOUT || k == K_CLOSED) return L_EOF;
        int r = line_key(l, k);
        if (r != L_MORE) return r;
    }
}

/* ── Komut çalıştırma ────────────────────────────────────────────────── */

/* Kernel konsol komutu: /live/ctl'ye yaz, çıktıyı aynı dosyadan oku */
static int kernel_command(const char *cmd) {
    static char out[2048];
    int fd = open("/live/ctl", O_WRONLY), r;
    if (fd < 0) return -1;
    r = write(fd, cmd, strlen(cmd));
    close(fd);
    if (r < 0) return -1;
    fd = open("/live/ctl", O_RDONLY);
    if (fd < 0) return -1;
    while (!g_closed && (r = read(fd, out, sizeof(out))) > 0) out_write(out, r);
    close(fd);
    return 0;
}

/* telnetd --exec <girdi fd> <çıktı fd> <yol> <argv...>
 * Ara işlem: boruları 0/1/2'ye bağlar, miras kalan her şeyi (soket dahil)
 * kapatır ve programa dönüşür. Böylece oturumun kendi fd'leri hiç değişmez. */
static int exec_helper(char **argv) {
    redir_apply(argv[2], argv[3]);
    execv(argv[4], (const char **)&argv[5]);
    printf(tr("%s: cannot run: %s\n"), argv[5], strerror(errno));
    return 126;
}

/* ESC[8m ve ESC[28m karşıya gitmez: istemci yıldızları da gizlerdi. Kalan uzunluk */
static int drop_conceal(char *b, int n) {
    int o = 0;
    for (int i = 0; i < n; ) {
        int k = n - i >= 4 && !strncmp(b + i, "\033[8m", 4) ? 4 : n - i >= 5 && !strncmp(b + i, "\033[28m", 5) ? 5 : 0;
        if (k) i += k;
        else b[o++] = b[i++];
    }
    return o;
}

static void run_program(const char *path, char **words, int n) {
    int file = redir_open(words, &n);
    if (file == REDIR_ERROR) { out_str(tr("redirection: ")); out_str(strerror(errno)); out_str("\n"); return; }
    int in[2], out[2];
    if (pipe(in) < 0) { close(file); out_str(tr("cannot open pipe\n")); return; }
    if (pipe(out) < 0) { close(file); close(in[0]); close(in[1]); out_str(tr("cannot open pipe\n")); return; }

    char fd_in[12], fd_out[REDIR_ARG];
    snprintf(fd_in, sizeof(fd_in), "%d", in[0]);
    redir_arg(fd_out, out[1], file);
    const char *av[MAX_WORDS + 6] = { "telnetd", "--exec", fd_in, fd_out, path };
    for (int i = 0; i < n; i++) av[5 + i] = words[i];
    av[5 + n] = 0;
    int pid = spawn(SELF, av);
    int spawn_err = errno;
    close(in[0]);
    close(out[1]);
    close(file);
    int to_child = in[1], from_child = out[0];
    if (pid < 0) {
        close(to_child);
        close(from_child);
        out_str(tr("cannot start program: "));
        out_str(strerror(spawn_err));
        out_str("\n");
        return;
    }

    static line_t l;
    memset(&l, 0, sizeof(l));
    l.hist_pos = -1;
    char buf[1024];
    int status = 0, exited = 0, interrupted = 0, kill_sent = 0;
    for (;;) {
        /* İstemcinin yazdıkları: satır satır programa */
        int k;
        while ((k = key_buffered()) != K_NONE) {
            int r = line_key(&l, k);
            if (r == L_DONE) {
                struct pollfd pw = { to_child, POLLOUT, 0 };
                l.buf[l.len++] = '\n';
                if (to_child >= 0 && poll(&pw, 1, 0) > 0 && (pw.revents & POLLOUT)) write(to_child, l.buf, l.len);
                l.len = 0;
            } else if (r == L_INTR) {
                interrupted = 1;
            } else if (r == L_EOF && to_child >= 0) {
                close(to_child);                    /* Ctrl+D: programın girdisi biter */
                to_child = -1;
            }
        }
        if ((interrupted || g_closed) && !kill_sent) { kill_pid(pid); kill_sent = 1; }

        if (!exited && wait_nohang(pid, &status) != 0) exited = 1;

        struct pollfd pf[2] = { { g_closed ? -1 : g_sock, POLLIN, 0 }, { from_child, POLLIN, 0 } };
        poll(pf, 2, exited ? 0 : 20);
        if (pf[0].revents & POLLIN) input_fill();
        else if (pf[0].revents) g_closed = 1;

        int got = 0;
        if (from_child >= 0 && pf[1].revents) {
            got = (pf[1].revents & POLLIN) ? read(from_child, buf, sizeof(buf)) : 0;
            if (got > 0) { l.hidden = redir_hidden(buf, got, l.hidden); out_write(buf, drop_conceal(buf, got)); }
            else { close(from_child); from_child = -1; }
        }
        if (exited && got <= 0) break;              /* bitti ve kalan çıktı aktarıldı */
    }
    if (from_child >= 0) close(from_child);
    if (to_child >= 0) close(to_child);
    if (status != 0 && !interrupted) {
        snprintf(buf, sizeof(buf), tr("[exit code %d]\n"), status);
        out_str(buf);
    }
}

/* Satırı sözcüklere ayırır ("tırnak içi" tek sözcük). line değişir. */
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

/* Dönüş: 0 = oturum bitsin */
static int run_line(const char *line) {
    static char copy[LINE_CAP];
    char *words[MAX_WORDS], path[PATH_MAX];
    strcpy(copy, line);
    int n = split_words(copy, words);
    if (n == 0) return 1;
    char **w = words;

    if (!strcmp(w[0], "exit") || !strcmp(w[0], "logout") || !strcmp(w[0], "quit")) return 0;
    if (!strcmp(w[0], "clear")) { out_str("\033[2J\033[H"); return 1; }
    if (!strcmp(w[0], "pwd")) {
        out_str(getcwd(path, sizeof(path)) ? path : "?");
        out_str("\n");
        return 1;
    }
    if (!strcmp(w[0], "cd")) {
        const char *home = getenv("HOME");
        if (chdir(n > 1 ? w[1] : home ? home : "/") < 0) { out_str("cd: "); out_str(strerror(errno)); out_str("\n"); }
        return 1;
    }
    if (!strcmp(w[0], "edit")) {
        out_str(tr("This command only works on the local console.\n"));
        return 1;
    }
    if (!strcmp(w[0], "help")) {
        out_str(tr("Session: cd, pwd, clear, run <program>, exit; program > file. Settings: config. Ctrl+C stops a program, Ctrl+D ends the input.\n"));
        out_str(tr("Programs: ls /disk/fat0/bin. Kernel commands:\n"));
        kernel_command("help");
        return 1;
    }
    int explicit_run = !strcmp(w[0], "run") && n > 1;
    if (explicit_run) { w++; n--; }
    if (path_find(w[0], path, sizeof(path)) == 0) { run_program(path, w, n); return 1; }
    if (explicit_run || strchr(w[0], '/')) { out_str(w[0]); out_str(tr(": not found\n")); return 1; }
    if (kernel_command(line) < 0) out_str(errno == EACCES || errno == EPERM ? tr("Permission denied.\n") : tr("Cannot run the command.\n"));
    return 1;
}

/* ── Oturum ──────────────────────────────────────────────────────────── */

/* Yanıtı program hesaplar: metinler çevrilmez */
static int key_login(const char *name) {
    static line_t answer;
    char nonce[HESAP_NONCE];
    if (hesap_nonce(nonce) < 0) return 0;
    out_str("challenge: ");
    out_str(nonce);
    out_str("\nresponse: ");
    return line_read(&answer, 1, 0, LOGIN_TIMEOUT) == L_DONE && hesap_key(name, nonce, answer.buf);
}

static int do_login(const char *peer, char *who) {
    line_t user, pass;
    for (int i = 0; i < LOGIN_TRIES; i++) {
        out_str(tr("login: "));
        if (line_read(&user, 0, 0, LOGIN_TIMEOUT) != L_DONE) return 0;
        int by_key = !strncmp(user.buf, "key:", 4), ok;
        const char *name = user.buf + (by_key ? 4 : 0);
        if (by_key) ok = key_login(name);
        else {
            out_str(tr("password: "));
            if (line_read(&pass, 1, 0, LOGIN_TIMEOUT) != L_DONE) return 0;
            ok = hesap_remote(name, pass.buf);
            memset(&pass, 0, sizeof(pass));
        }
        if (ok) { strcpy(who, name); return 1; }        /* hesap adı: en çok 15 harf */
        printf("[telnetd] %s: failed login (%d/%d)\n", peer, i + 1, LOGIN_TRIES);
        sleep(1000);
        out_str(tr("Login failed (after many attempts, wait a minute).\n"));
    }
    return 0;
}

/* telnetd --session <soket> <dinleyici> <adres> */
static int session(char **argv) {
    static line_t l;
    const char *peer = argv[4];
    char who[ZX_USER_MAX];
    hesap_t me;
    g_sock = atoi(argv[2]);
    close(atoi(argv[3]));       /* dinleyici ana işlemindir; o biterse port serbest kalmalı */

    send_opt(WILL, OPT_ECHO);
    send_opt(WILL, OPT_SGA);
    send_opt(DO, OPT_SGA);
    out_str(tr("\nZeruX - remote access\nWarning: telnet is not encrypted; use it only on a network you trust.\n\n"));
    if (!do_login(peer, who)) { close(g_sock); return 0; }
    sec_client(who);
    if (hesap_login(who) < 0) { out_str(tr("Cannot open the session.\n")); close(g_sock); return 1; }
    if (hesap_me(&me) < 0 || me.rol != ROL_SYSTEM) sec_drop(ZX_CAP_UI_SYSTEM);    /* uzaktan kapatma: sudo reboot */

    printf("[telnetd] %s: session opened: %s (pid %d)\n", peer, who, getpid());
    setenv("UZAK", peer, 1);                                /* sudo -s yerel ekranda pencere açmasın */
    chdir("/");
    out_str(tr("\nWelcome. Type 'help' for help, 'exit' to leave.\n"));
    while (!g_closed) {
        shell_prompt(g_prompt, sizeof(g_prompt));
        out_str(g_prompt);
        int r = line_read(&l, 0, 1, IDLE_TIMEOUT);
        if (r == L_EOF) break;
        if (r == L_INTR || !l.len) continue;
        hist_add(l.buf);
        if (!run_line(l.buf)) break;
    }
    out_str(tr("Goodbye.\n"));
    close(g_sock);
    printf("[telnetd] %s: session closed\n", peer);
    return 0;
}

static uint16_t swap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

int main(int argc, char **argv) {
    if (argc == 5 && !strcmp(argv[1], "--session")) return session(argv);
    if (argc >= 6 && !strcmp(argv[1], "--exec")) return exec_helper(argv);

    int port = argc > 1 ? atoi(argv[1]) : 23;
    if (argc > 2 || port <= 0 || port > 65535) { printf("usage: telnetd [port]\n"); return 2; }

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = swap16((uint16_t)port);
    if (srv < 0 || bind(srv, (struct sockaddr *)&sin, sizeof(sin)) < 0 || listen(srv, 5) < 0) {
        printf("[telnetd] cannot listen on port %d: %s\n", port, strerror(errno));
        return 1;
    }
    printf("[telnetd] listening on port %d (pid %d)\n", port, getpid());

    int active = 0;
    for (;;) {
        struct sockaddr_in cli;
        unsigned int alen = sizeof(cli);
        memset(&cli, 0, sizeof(cli));
        int c = accept(srv, (struct sockaddr *)&cli, &alen), st;
        while (wait_nohang(-1, &st) > 0) active--;
        if (c < 0) { sleep(100); continue; }

        if (active >= MAX_SESSIONS) {
            static const char busy[] = "Too many open sessions; try again later.\r\n";
            write(c, busy, sizeof(busy) - 1);
        } else {
            char fd_c[12], fd_srv[12], peer[20];
            const unsigned char *a = (const unsigned char *)&cli.sin_addr;
            snprintf(fd_c, sizeof(fd_c), "%d", c);
            snprintf(fd_srv, sizeof(fd_srv), "%d", srv);
            snprintf(peer, sizeof(peer), "%d.%d.%d.%d", a[0], a[1], a[2], a[3]);
            const char *av[] = { "telnetd", "--session", fd_c, fd_srv, peer, 0 };
            if (spawn(SELF, av) > 0) active++;
            else printf("[telnetd] cannot start session: %s\n", strerror(errno));
        }
        close(c);               /* oturum işleminde kendi kopyası var */
    }
}
