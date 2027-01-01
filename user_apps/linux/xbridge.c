/* =============================================================================
 * ZeruX OS — Linux penceresi: X sunucusu tarafı (Linux programı)
 * File: user_apps/linux/xbridge.c
 * =============================================================================
 * Xvfb'yi ve istenen programı başlatır; ekranı ortak belleğe aldırır, tuş ve fareyi XTEST ile verir.
 * İletiler ve argümanlar: user_apps/include/xbridge.h
 *
 * X kitaplığı kullanılmaz: program tek dosyadır, kök klasörde Xvfb'den başka bir şey aramaz.
 * Masaüstü yöneticisinin (WM) işi de buradadır: ana pencere ekranı doldurur, iletişim kutusu ortalanır,
 * tuşlar en son açılana gider.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../include/zerux/abi.h"
#include "../include/xbridge.h"

#define LOG_FILE  "/tmp/xbridge.log"     /* Xvfb'nin ve programın yazdıkları */
#define NEW_KEY_MS 60
#define WINS      64
#define CLOSE_MS  8000                   /* pencere kapatılınca programın kendi kapanması için tanınan süre */

/* X protokolündeki istek numaraları */
enum { X_ATTRS = 2, X_DESTROY = 4, X_MAP = 8, X_CONFIGURE = 12, X_GEOMETRY = 14, X_INTERN = 16, X_CHANGE_PROP = 18, X_GET_PROP = 20,
       X_SEND = 25, X_FOCUS = 42, X_EXTENSION = 98, X_SET_KEYMAP = 100, X_GET_KEYMAP = 101, X_KEYBOARD = 102, X_CREATE = 1 };
enum { EV_ERROR = 0, EV_REPLY = 1, EV_DESTROY = 17, EV_UNMAP = 18, EV_MAP_REQ = 20, EV_CONF_REQ = 23, EV_PROP = 28, EV_CLIENT = 33, EV_GENERIC = 35 };
enum { ATOM_ATOM = 4, ATOM_CARDINAL = 6, ATOM_WINDOW = 33, ATOM_WM_NAME = 39, ATOM_TRANSIENT = 68 };

typedef struct { uint8_t b[32]; } event_t;
typedef struct { uint32_t id; int dialog; } win_t;

static int       g_x = -1, g_in, g_out, g_shm;
static uint16_t  g_seq;
static uint32_t  g_id, g_root, g_segment, g_damage, g_crtc, g_output, g_mode;
static uint8_t   g_op_shm, g_op_damage, g_op_test, g_op_randr, g_ev_damage;
static uint8_t  *g_reply;                /* son yanıtın tamamı */
static uint32_t  g_reply_cap;
static event_t  *g_ev;                   /* yanıt beklerken gelen olaylar */
static uint32_t  g_evs, g_ev_cap;
static win_t     g_win[WINS];            /* sonuncusu öndekidir */
static int       g_wins, g_shown;        /* g_shown: programın penceresi var; boş ekran gösterilmez */
static int       g_w, g_h, g_max_w, g_max_h;
static int       g_x0, g_y0, g_x1, g_y1, g_waiting;      /* alınmamış değişiklik; gösterilmesi beklenen kare */
static pid_t     g_server, g_program;

static uint32_t g_keymap[256][2];
static uint8_t  g_key_min, g_key_max, g_spare[256], g_held[256];
static int      g_spares, g_next_spare, g_mods;

static uint32_t at32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t at16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

static long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int read_all(int fd, void *to, size_t n) {
    for (size_t at = 0; at < n;) {
        ssize_t r = read(fd, (char *)to + at, n - at);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        at += (size_t)r;
    }
    return 0;
}

static int write_all(int fd, const void *from, size_t n) {
    for (size_t at = 0; at < n;) {
        ssize_t r = write(fd, (const char *)from + at, n - at);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        at += (size_t)r;
    }
    return 0;
}

static void finish(int code) {
    if (g_program > 0) kill(g_program, SIGTERM);
    if (g_server > 0) { kill(g_server, SIGTERM); waitpid(g_server, NULL, 0); }      /* soketini ve kilit dosyasını siler */
    exit(code);
}

static void tell(uint32_t type, int a, int b, int c) {
    struct xb_msg m = { type, a, b, c };
    if (write_all(g_out, &m, sizeof(m)) < 0) finish(1);
}

static void fail(int why) { tell(XB_FAIL, why, 0, 0); finish(1); }

/* ── X protokolü ────────────────────────────────────────────────────────── */

/* İstek: ilk bayt numara, ikincisi alt numara; uzunluk burada yazılır */
static uint16_t request(void *req, size_t n) {
    uint16_t units = (uint16_t)(n / 4);
    memcpy((uint8_t *)req + 2, &units, 2);
    if (write_all(g_x, req, n) < 0) finish(0);
    return ++g_seq;
}
#define REQUEST(...) ({ uint32_t r_[] = { __VA_ARGS__ }; request(r_, sizeof(r_)); })
#define HEAD(op, sub) ((uint32_t)(op) | (uint32_t)(sub) << 8)
#define PAIR(a, b)    ((uint32_t)(uint16_t)(a) | (uint32_t)(uint16_t)(b) << 16)

/* Sıradaki paketi alır. Olaysa kuyruğa koyar: 0. seq'in yanıtıysa 1, hatasıysa -1 */
static int packet(int seq) {
    uint8_t p[32];
    if (read_all(g_x, p, 32) < 0) finish(0);
    int kind = p[0] & 0x7F;
    size_t more = kind == EV_REPLY || kind == EV_GENERIC ? (size_t)at32(p + 4) * 4 : 0;
    if (32 + more > g_reply_cap) {
        g_reply_cap = (uint32_t)(32 + more);
        g_reply = realloc(g_reply, g_reply_cap);
        if (!g_reply) finish(1);
    }
    memcpy(g_reply, p, 32);
    if (more && read_all(g_x, g_reply + 32, more) < 0) finish(0);
    if (kind == EV_REPLY) return seq == at16(p + 2);
    if (kind == EV_ERROR) {
        if (seq == at16(p + 2)) return -1;
        /* Kapanan pencereye giden istek (3, 9) olağandır */
        if (p[1] != 3 && p[1] != 9) fprintf(stderr, "xbridge: X hatasi %d, istek %d.%d\n", p[1], p[10], at16(p + 8));
        return 0;
    }
    if (kind == EV_GENERIC) return 0;
    if (g_evs == g_ev_cap) {
        g_ev_cap = g_ev_cap ? g_ev_cap * 2 : 64;
        g_ev = realloc(g_ev, g_ev_cap * sizeof(*g_ev));
        if (!g_ev) finish(1);
    }
    memcpy(g_ev[g_evs++].b, p, 32);
    return 0;
}

static uint8_t *reply(uint16_t seq) {
    int r;
    while (!(r = packet(seq))) ;
    return r > 0 ? g_reply : NULL;
}

/* Ada göre istekler: InternAtom ve QueryExtension aynı biçimdedir */
static uint8_t *by_name(int op, const char *name) {
    uint32_t r[16] = { HEAD(op, 0), (uint32_t)strlen(name) };
    strcpy((char *)&r[2], name);
    return reply(request(r, 8 + (strlen(name) + 3) / 4 * 4));
}
static uint32_t atom(const char *name) {
    uint8_t *p = by_name(X_INTERN, name);
    return p ? at32(p + 8) : 0;
}
static uint8_t extension(const char *name, uint8_t *first_event) {
    uint8_t *p = by_name(X_EXTENSION, name);
    if (!p || !p[8]) fail(XB_NO_FEATURE);
    if (first_event) *first_event = p[10];
    return p[9];
}

static void set_prop(uint32_t win, uint32_t prop, uint32_t type, const uint32_t *v, uint32_t n) {
    uint32_t r[22] = { HEAD(X_CHANGE_PROP, 0), win, prop, type, 32, n };
    memcpy(&r[6], v, n * 4);
    request(r, 24 + n * 4);
}
/* Yanıtın verisi reply+32'de, öğe sayısı reply+16'da */
static uint8_t *get_prop(uint32_t win, uint32_t prop, uint32_t units) {
    uint8_t *p = reply(REQUEST(HEAD(X_GET_PROP, 0), win, prop, 0, 0, units));
    return p && at32(p + 16) ? p : NULL;
}

static struct { uint32_t protocols, del, take_focus, state, full, max_v, max_h, name, utf8, active, supported, check, wm_state, wtype, wdialog, area; } A;

static void connect_x(int display) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "/tmp/.X11-unix/X%d", display);
    g_x = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (g_x < 0 || connect(g_x, (struct sockaddr *)&a, sizeof(a)) < 0) fail(XB_NO_SERVER);
    uint8_t hello[12] = { 'l', 0, 11 }, head[8];
    if (write_all(g_x, hello, 12) < 0 || read_all(g_x, head, 8) < 0 || head[0] != 1) fail(XB_NO_SERVER);
    size_t n = (size_t)at16(head + 6) * 4;
    uint8_t *p = malloc(n);
    if (!p || read_all(g_x, p, n) < 0) fail(XB_NO_SERVER);
    g_id = at32(p + 4);
    g_key_min = p[26]; g_key_max = p[27];
    g_root = at32(p + 32 + (at16(p + 16) + 3) / 4 * 4 + p[21] * 8);
    free(p);
}

/* ── Ekran ──────────────────────────────────────────────────────────────── */

static void send_shm(void) {
    uint32_t r[3] = { HEAD(g_op_shm, 6), g_segment = ++g_id, 0 };
    uint16_t units = 3;
    memcpy((uint8_t *)r + 2, &units, 2);
    union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(int))]; } c = { 0 };
    struct iovec v = { r, sizeof(r) };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };
    c.h.cmsg_level = SOL_SOCKET;
    c.h.cmsg_type  = SCM_RIGHTS;
    c.h.cmsg_len   = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(&c.h), &g_shm, sizeof(int));
    if (sendmsg(g_x, &m, 0) != sizeof(r)) fail(XB_NO_FEATURE);
    g_seq++;
}

static void add_damage(int x, int y, int w, int h) {
    if (g_x1 <= g_x0) { g_x0 = x; g_y0 = y; g_x1 = x + w; g_y1 = y + h; return; }
    if (x < g_x0) g_x0 = x;
    if (y < g_y0) g_y0 = y;
    if (x + w > g_x1) g_x1 = x + w;
    if (y + h > g_y1) g_y1 = y + h;
}

/* Değişen satırları ortak belleğe aldırır. Satırlar bütündür: bellekteki yerleri değişmez */
static void grab(void) {
    if (g_waiting || g_x1 <= g_x0 || !g_shown) return;
    int x0 = g_x0 < 0 ? 0 : g_x0, y0 = g_y0 < 0 ? 0 : g_y0, x1 = g_x1 > g_w ? g_w : g_x1, y1 = g_y1 > g_h ? g_h : g_y1;
    g_x0 = g_x1 = 0;
    if (x1 <= x0 || y1 <= y0) return;
    REQUEST(HEAD(g_op_damage, 3), g_damage, 0, 0);       /* önce sıfırla: bundan sonra çizilen yine bildirilir */
    if (!reply(REQUEST(HEAD(g_op_shm, 4), g_root, PAIR(0, y0), PAIR(g_w, y1 - y0), ~0u, 2, g_segment, (uint32_t)y0 * (uint32_t)g_w * 4))) return;
    tell(XB_FRAME, y0, y1 - y0, x0 | (x1 - x0) << 16);
    g_waiting = 1;
}

static void screen_size(int w, int h) {
    REQUEST(HEAD(g_op_randr, 7), g_root, PAIR(w, h), (uint32_t)w * 254 / 960, (uint32_t)h * 254 / 960);      /* 96 nokta/inç */
}

/* Ekran sığana kadar büyütülür, sonra küçültülür: program hiçbir an ekransız kalmaz */
static void resize(int w, int h) {
    w = w < 200 ? 200 : w > g_max_w ? g_max_w : w;
    h = h < 150 ? 150 : h > g_max_h ? g_max_h : h;
    if (w == g_w && h == g_h) return;
    screen_size(w > g_w ? w : g_w, h > g_h ? h : g_h);
    static int count;
    char name[16] = "";
    int n = snprintf(name, sizeof(name), "zerux%d", ++count);    /* "1024x768" gibi adlar sunucuda var olabilir: BadName */
    uint32_t r[15] = { HEAD(g_op_randr, 16), g_root, 0, PAIR(w, h), (uint32_t)w * (uint32_t)h * 60, PAIR(w, w), PAIR(w, 0), PAIR(h, h), PAIR(h, n), 0 };
    memcpy(&r[10], name, sizeof(name));
    uint8_t *p = reply(request(r, 40 + (size_t)(n + 3) / 4 * 4));
    if (!p) { screen_size(g_w, g_h); return; }
    uint32_t old = g_mode;
    g_mode = at32(p + 8);
    REQUEST(HEAD(g_op_randr, 18), g_output, g_mode);
    reply(REQUEST(HEAD(g_op_randr, 21), g_crtc, 0, 0, 0, g_mode, 1, g_output));
    screen_size(w, h);
    if (old) {
        REQUEST(HEAD(g_op_randr, 19), g_output, old);
        REQUEST(HEAD(g_op_randr, 17), old);
    }
    g_w = w; g_h = h;
    tell(XB_SIZE, w, h, 0);
    add_damage(0, 0, w, h);
}

/* ── Klavye ─────────────────────────────────────────────────────────────── */

static uint32_t keysym(int code, int ch) {
    static const struct { int code; uint32_t sym; } K[] = {
        { ZX_KEY_BACKSPACE, 0xFF08 }, { ZX_KEY_TAB, 0xFF09 }, { ZX_KEY_ENTER, 0xFF0D }, { ZX_KEY_ESC, 0xFF1B }, { ZX_KEY_UP, 0xFF52 },
        { ZX_KEY_DOWN, 0xFF54 }, { ZX_KEY_LEFT, 0xFF51 }, { ZX_KEY_RIGHT, 0xFF53 }, { ZX_KEY_HOME, 0xFF50 }, { ZX_KEY_END, 0xFF57 },
        { ZX_KEY_PGUP, 0xFF55 }, { ZX_KEY_PGDN, 0xFF56 }, { ZX_KEY_INSERT, 0xFF63 }, { ZX_KEY_DELETE, 0xFFFF },
    };
    for (unsigned i = 0; i < sizeof(K) / sizeof(K[0]); i++) if (K[i].code == code) return K[i].sym;
    if (code >= ZX_KEY_F1 && code <= ZX_KEY_F12) return 0xFFBE + (uint32_t)(code - ZX_KEY_F1);
    uint32_t u = ch >= 32 ? (uint32_t)ch : code >= 32 && code < 127 ? (uint32_t)code : 0;       /* Ctrl+harfte ch denetim karakteridir */
    return u < 0x100 ? u : 0x01000000 | u;
}

static void fake(int type, int detail, int x, int y) {
    REQUEST(HEAD(g_op_test, 2), (uint32_t)type | (uint32_t)detail << 8, 0, g_root, 0, 0, PAIR(x, y), 0, 0);
}
static void key(int code, int down) { fake(down ? 2 : 3, code, 0, 0); }

static void set_key(int code, uint32_t sym) {
    REQUEST(HEAD(X_SET_KEYMAP, 1), (uint32_t)code | 2 << 8, sym, sym);
    g_keymap[code][0] = g_keymap[code][1] = sym;
}

/* Tuşun kodu ve Shift'i. Düzende olmayan harf boş bir koda yazılır: hangi klavye düzeni olursa olsun çalışır */
static int find_key(uint32_t sym, int *shift) {
    *shift = -1;
    for (int c = g_key_min; c <= g_key_max; c++) {
        if (g_keymap[c][0] == sym) { *shift = g_keymap[c][1] == sym ? -1 : 0; return c; }
        if (g_keymap[c][1] == sym) { *shift = 1; return c; }
    }
    if (!g_spares) return 0;
    int c = g_spare[g_next_spare++ % g_spares];
    set_key(c, sym);
    if (g_program > 0) {                                 /* program yeni düzeni okumadan basılan tuş kaybolur; harfin yalnızca ilk basılışında */
        reply(REQUEST(HEAD(X_GEOMETRY, 0), g_root));
        usleep(NEW_KEY_MS * 1000);
    }
    return c;
}

static void load_keymap(void) {
    static const uint16_t TR[] = { 0x11F, 0x11E, 0x131, 0x130, 0x15F, 0x15E, 0xFC, 0xDC, 0xF6, 0xD6, 0xE7, 0xC7, 0x20AC, 0x20BA };
    int n = g_key_max - g_key_min + 1, shift;
    uint8_t *p = reply(REQUEST(HEAD(X_GET_KEYMAP, 0), (uint32_t)g_key_min | (uint32_t)n << 8));
    if (!p) return;
    for (int i = 0, per = p[1]; i < n; i++) {
        uint32_t any = 0;
        for (int k = 0; k < per; k++) any |= at32(p + 32 + (i * per + k) * 4);
        for (int k = 0; k < 2 && k < per; k++) g_keymap[g_key_min + i][k] = at32(p + 32 + (i * per + k) * 4);
        if (!any) g_spare[g_spares++] = (uint8_t)(g_key_min + i);
    }
    /* Baştan yazılır: program açıkken düzen değişmesi pahalıdır */
    for (unsigned i = 0; i < sizeof(TR) / sizeof(TR[0]); i++) find_key(keysym(0, TR[i]), &shift);
    REQUEST(HEAD(X_KEYBOARD, 0), 0x80, 0);               /* yinelemeyi ZeruX yapar */
}

static void set_mods(int want) {
    static const struct { int mod; uint32_t sym; } M[] = { { ZX_MOD_SHIFT, 0xFFE1 }, { ZX_MOD_CTRL, 0xFFE3 }, { ZX_MOD_ALT, 0xFFE9 } };
    for (int i = 0, shift; i < 3; i++)
        if ((want ^ g_mods) & M[i].mod) key(find_key(M[i].sym, &shift), (want & M[i].mod) != 0);
    g_mods = want;
}

static void release_all(void) {
    for (int c = 0; c < 256; c++) if (g_held[c]) { key(c, 0); g_held[c] = 0; }
}

static void on_key(const struct xb_msg *m, int down) {
    int shift, mods = m->c & (ZX_MOD_SHIFT | ZX_MOD_CTRL | ZX_MOD_ALT);
    uint32_t sym = keysym(m->a, m->b);
    if (!sym) { release_all(); set_mods(0); return; }
    int c = find_key(sym, &shift);
    if (!down) {
        if (g_held[c]) { key(c, 0); g_held[c] = 0; } else release_all();      /* harf basılıyken Shift bırakılmış olabilir */
        set_mods(mods);
        return;
    }
    if (shift >= 0 && !(mods & (ZX_MOD_CTRL | ZX_MOD_ALT)) && sym < 0xFF00) mods = shift ? mods | ZX_MOD_SHIFT : mods & ~ZX_MOD_SHIFT;
    set_mods(mods);
    if (g_held[c]) key(c, 0);
    key(c, 1);
    g_held[c] = 1;
}

/* ── Pencereler ─────────────────────────────────────────────────────────── */

static int find_win(uint32_t id) {
    for (int i = 0; i < g_wins; i++) if (g_win[i].id == id) return i;
    return -1;
}

static void send_title(uint32_t id) {
    uint8_t *p = get_prop(id, A.name, XB_TITLE_MAX / 4);
    if (!p) p = get_prop(id, ATOM_WM_NAME, XB_TITLE_MAX / 4);
    if (!p || p[1] != 8) return;
    int n = (int)at32(p + 16);
    while (n > 0 && n >= XB_TITLE_MAX - 4 && (p[32 + n - 1] & 0xC0) == 0x80) n--;        /* yarım harf kalmasın */
    if (n >= XB_TITLE_MAX - 4) n--;
    tell(XB_TITLE, n, 0, 0);
    if (write_all(g_out, p + 32, (size_t)n) < 0) finish(1);
}

static void client_message(uint32_t to, uint32_t type, uint32_t a) {
    REQUEST(HEAD(X_SEND, 0), to, 0, EV_CLIENT | 32 << 8, to, type, a, 0, 0, 0, 0);
}

static void focus_top(void) {
    uint32_t id = g_wins ? g_win[g_wins - 1].id : 1;
    REQUEST(HEAD(X_FOCUS, 1), id, 0);
    if (g_wins) {
        REQUEST(HEAD(X_CONFIGURE, 0), id, 0x40, 0);      /* üste */
        set_prop(g_root, A.active, ATOM_WINDOW, &id, 1);
        send_title(id);
    }
}

static void fill(uint32_t id) {
    REQUEST(HEAD(X_CONFIGURE, 0), id, 0x1F, 0, 0, (uint32_t)g_w, (uint32_t)g_h, 0);
}

static void center(uint32_t id) {
    uint8_t *p = reply(REQUEST(HEAD(X_GEOMETRY, 0), id));
    if (!p) return;
    int w = at16(p + 16), h = at16(p + 18);
    if (w > g_w) w = g_w;
    if (h > g_h) h = g_h;
    REQUEST(HEAD(X_CONFIGURE, 0), id, 0x0F, (uint32_t)(g_w - w) / 2, (uint32_t)(g_h - h) / 2, (uint32_t)w, (uint32_t)h);
}

static void map_window(uint32_t id) {
    int i = find_win(id);
    if (i < 0) {
        if (g_wins == WINS) { REQUEST(HEAD(X_MAP, 0), id); return; }
        i = g_wins++;
        g_win[i].id = id;
        uint8_t *p = get_prop(id, ATOM_TRANSIENT, 1);
        g_win[i].dialog = p != NULL;
        if (!p && (p = get_prop(id, A.wtype, 1))) g_win[i].dialog = at32(p + 32) == A.wdialog;
    }
    win_t w = g_win[i];
    memmove(&g_win[i], &g_win[i + 1], (size_t)(g_wins - 1 - i) * sizeof(w));
    g_win[g_wins - 1] = w;
    uint32_t state[2] = { A.max_v, A.max_h }, normal[2] = { 1, 0 };
    if (w.dialog) center(id);
    else { fill(id); set_prop(id, A.state, ATOM_ATOM, state, 2); }
    set_prop(id, A.wm_state, A.wm_state, normal, 2);
    REQUEST(HEAD(X_ATTRS, 0), id, 0x800, 0x400000);      /* başlığın değişmesi */
    REQUEST(HEAD(X_MAP, 0), id);
    g_shown = 1;
    focus_top();
}

static void drop_window(uint32_t id) {
    int i = find_win(id);
    if (i < 0) return;
    memmove(&g_win[i], &g_win[i + 1], (size_t)(--g_wins - i) * sizeof(*g_win));
    g_shown = g_wins > 0;                                /* program kapanırken son görüntüsü kalır */
    focus_top();
}

/* Pencere kendi yerini ve boyunu değiştirmek istiyor: ana pencere hep ekranı doldurur */
static void configure_request(const uint8_t *e) {
    uint32_t id = at32(e + 8), mask = at16(e + 26);
    int i = find_win(id);
    if (i >= 0 && !g_win[i].dialog) {
        fill(id);
        REQUEST(HEAD(X_SEND, 0), id, 0x20000, 22, id, id, 0, 0, PAIR(g_w, g_h), 0, 0);      /* ConfigureNotify: yeri aynı kaldı */
        return;
    }
    uint32_t r[8] = { HEAD(X_CONFIGURE, 0), id, mask & 0x1F }, n = 3;
    const uint32_t v[5] = { (uint32_t)(int16_t)at16(e + 16), (uint32_t)(int16_t)at16(e + 18), at16(e + 20), at16(e + 22), at16(e + 24) };
    for (int k = 0; k < 5; k++) if (mask & 1u << k) r[n++] = v[k];
    request(r, n * 4);
    if (i >= 0) center(id);
}

static void client_request(const uint8_t *e) {
    uint32_t id = at32(e + 4), type = at32(e + 8);
    if (type == A.active) { if (find_win(id) >= 0) map_window(id); return; }
    if (type != A.state || (at32(e + 16) != A.full && at32(e + 20) != A.full)) return;
    uint8_t *p = get_prop(id, A.state, 16);
    int on = 0;
    for (uint32_t k = 0; p && k < at32(p + 16); k++) on |= at32(p + 32 + k * 4) == A.full;
    on = at32(e + 12) == 2 ? !on : at32(e + 12) == 1;
    uint32_t state[3] = { A.max_v, A.max_h, A.full };
    set_prop(id, A.state, ATOM_ATOM, state, on ? 3 : 2);
    tell(XB_FULL, on, 0, 0);
}

static void on_event(const uint8_t *e) {
    int type = e[0] & 0x7F;
    if (type == g_ev_damage) { add_damage((int16_t)at16(e + 16), (int16_t)at16(e + 18), at16(e + 20), at16(e + 22)); return; }
    switch (type) {
        case EV_MAP_REQ:  map_window(at32(e + 8)); break;
        case EV_CONF_REQ: configure_request(e); break;
        case EV_UNMAP: case EV_DESTROY: drop_window(at32(e + 8)); break;
        case EV_CLIENT:   client_request(e); break;
        case EV_PROP:
            if ((at32(e + 8) == A.name || at32(e + 8) == ATOM_WM_NAME) && g_wins && g_win[g_wins - 1].id == at32(e + 4)) send_title(at32(e + 4));
            break;
    }
}

static void close_window(uint32_t id) { client_message(id, A.protocols, A.del); }

static void become_wm(void) {
    static const struct { uint32_t *to; const char *name; } N[] = {
        { &A.protocols, "WM_PROTOCOLS" }, { &A.del, "WM_DELETE_WINDOW" }, { &A.state, "_NET_WM_STATE" }, { &A.full, "_NET_WM_STATE_FULLSCREEN" },
        { &A.max_v, "_NET_WM_STATE_MAXIMIZED_VERT" }, { &A.max_h, "_NET_WM_STATE_MAXIMIZED_HORZ" }, { &A.name, "_NET_WM_NAME" },
        { &A.active, "_NET_ACTIVE_WINDOW" }, { &A.supported, "_NET_SUPPORTED" }, { &A.check, "_NET_SUPPORTING_WM_CHECK" }, { &A.wm_state, "WM_STATE" },
        { &A.wtype, "_NET_WM_WINDOW_TYPE" }, { &A.wdialog, "_NET_WM_WINDOW_TYPE_DIALOG" },
    };
    for (unsigned i = 0; i < sizeof(N) / sizeof(N[0]); i++) *N[i].to = atom(N[i].name);
    uint32_t own = ++g_id, supported[] = { A.state, A.full, A.max_v, A.max_h, A.active, A.check, A.name, A.wtype, A.wdialog };
    REQUEST(HEAD(X_CREATE, 0), own, g_root, 0, PAIR(1, 1), PAIR(0, 2), 0, 0);        /* _NET_SUPPORTING_WM_CHECK'in penceresi */
    set_prop(own, A.check, ATOM_WINDOW, &own, 1);
    set_prop(g_root, A.check, ATOM_WINDOW, &own, 1);
    set_prop(g_root, A.supported, ATOM_ATOM, supported, sizeof(supported) / 4);
    REQUEST(HEAD(X_ATTRS, 0), g_root, 0x800, 0x180000);  /* SubstructureRedirect | SubstructureNotify */
}

/* ── Başlatma ───────────────────────────────────────────────────────────── */

static pid_t start(char *const *av) {
    pid_t pid = fork();
    if (pid) return pid;
    signal(SIGPIPE, SIG_DFL);
    execvp(av[0], av);
    _exit(127);
}

static int start_server(void) {
    int p[2];
    char fd[12], screen[32], text[16] = "";
    if (pipe(p) < 0) return -1;
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    snprintf(fd, sizeof(fd), "%d", p[1]);
    snprintf(screen, sizeof(screen), "%dx%dx24", g_max_w, g_max_h);
    char *av[] = { "Xvfb", "-displayfd", fd, "-screen", "0", screen, "-nolisten", "tcp", "-ac", "-noreset", NULL };
    g_server = start(av);
    close(p[1]);
    for (int n = 0; n < 15 && !strchr(text, '\n'); n++) if (read(p[0], text + n, 1) != 1) break;
    close(p[0]);
    return g_server > 0 && strchr(text, '\n') ? atoi(text) : -1;
}

static void init_x(void) {
    g_op_shm    = extension("MIT-SHM", NULL);
    g_op_damage = extension("DAMAGE", &g_ev_damage);
    g_op_test   = extension("XTEST", NULL);
    g_op_randr  = extension("RANDR", NULL);
    uint8_t fixes = extension("XFIXES", NULL);
    if (!reply(REQUEST(HEAD(fixes, 0), 5, 0)) || !reply(REQUEST(HEAD(g_op_damage, 0), 1, 1)) || !reply(REQUEST(HEAD(g_op_randr, 0), 1, 3))) fail(XB_NO_FEATURE);
    uint8_t *p = reply(REQUEST(HEAD(g_op_randr, 25), g_root));
    if (!p || !at16(p + 16) || !at16(p + 18)) fail(XB_NO_FEATURE);
    g_crtc   = at32(p + 32);
    g_output = at32(p + 32 + at16(p + 16) * 4);
    send_shm();
    become_wm();
    load_keymap();
    REQUEST(HEAD(g_op_damage, 1), g_damage = ++g_id, g_root, 2);         /* kutu: her çizgi için ayrı olay gelmesin */
}

/* Girdi kapandıysa 0 */
static int on_command(void) {
    struct xb_msg m;
    if (read_all(g_in, &m, sizeof(m)) < 0) return 0;
    switch (m.type) {
        case XB_KEY:    on_key(&m, 1); break;
        case XB_KEY_UP: on_key(&m, 0); break;
        case XB_MOVE:   fake(6, 0, m.a, m.b); break;
        case XB_BUTTON: set_mods(m.c & (ZX_MOD_SHIFT | ZX_MOD_CTRL | ZX_MOD_ALT)); fake(m.b ? 4 : 5, m.a == ZX_BTN_LEFT ? 1 : m.a == ZX_BTN_RIGHT ? 3 : 2, 0, 0); break;
        case XB_WHEEL: {
            set_mods(m.c & (ZX_MOD_SHIFT | ZX_MOD_CTRL | ZX_MOD_ALT));
            for (int n = m.a < 0 ? -m.a : m.a, b = m.a < 0 ? 5 : 4; n > 0; n--) { fake(4, b, 0, 0); fake(5, b, 0, 0); }
            break;
        }
        case XB_RESIZE:
            resize(m.a, m.b);
            for (int i = 0; i < g_wins; i++) if (g_win[i].dialog) center(g_win[i].id); else fill(g_win[i].id);
            break;
        case XB_CLOSE:  if (g_wins) close_window(g_win[g_wins - 1].id); else return 0; break;
        case XB_SHOWN:  g_waiting = 0; break;
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 7) { fprintf(stderr, "xbridge: linuxekran baslatir\n"); return 2; }
    g_shm = atoi(argv[1]);
    g_max_w = g_w = atoi(argv[2]);
    g_max_h = g_h = atoi(argv[3]);
    signal(SIGPIPE, SIG_IGN);
    /* Programların yazdıkları ileti borusuna karışmasın */
    g_in  = fcntl(0, F_DUPFD_CLOEXEC, 10);
    g_out = fcntl(1, F_DUPFD_CLOEXEC, 10);
    fcntl(g_shm, F_SETFD, FD_CLOEXEC);
    int none = open("/dev/null", O_RDONLY), log = open(LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(none, 0); dup2(log, 1); dup2(log, 2);
    if (none > 2) close(none);
    if (log > 2) close(log);

    int display = start_server();
    if (display < 0) fail(XB_NO_SERVER);
    connect_x(display);
    init_x();
    resize(atoi(argv[4]), atoi(argv[5]));
    char name[16];
    snprintf(name, sizeof(name), ":%d", display);
    setenv("DISPLAY", name, 1);
    g_program = start(argv + 6);

    for (long end = 0;;) {
        struct pollfd f[2] = { { .fd = g_x, .events = POLLIN }, { .fd = end ? -1 : g_in, .events = POLLIN } };
        int st;
        if (!g_evs) poll(f, 2, 200);
        if (waitpid(g_program, &st, WNOHANG) == g_program) {
            g_program = 0;
            if (WIFEXITED(st) && WEXITSTATUS(st) == 127) fail(XB_NO_PROGRAM);
            finish(0);
        }
        if (f[0].revents) packet(-1);
        /* İşlenirken yenileri gelebilir */
        for (uint32_t i = 0; i < g_evs; i++) { event_t e = g_ev[i]; on_event(e.b); }
        g_evs = 0;
        if (f[1].revents && !on_command()) {
            for (int i = 0; i < g_wins; i++) close_window(g_win[i].id);
            end = now_ms() + (g_wins ? CLOSE_MS : 0);
        }
        if (end && now_ms() >= end) finish(0);
        grab();
    }
}
