/* =============================================================================
 * ZeruX OS — Terminal: ekran tamponu
 * File: user_apps/apps/terminal/screen.c
 * =============================================================================
 * Halka biçiminde SCR_LINES satır. Son satır henüz '\n' görmemiş olandır.
 */
#include "screen.h"
#include "string.h"

static char g_line[SCR_LINES][SCR_COLS];
static int  g_first, g_count = 1, g_len, g_width = 80;
static unsigned g_total;
static int  g_arg, g_hidden;
static int  g_esc;                     /* 0: yok, 1: ESC geldi, 2: "ESC [" içinde */

static char *last(void) { return g_line[(g_first + g_count - 1) % SCR_LINES]; }

void scr_clear(void) {
    g_first = 0;
    g_count = 1;
    g_len = 0;
    g_line[0][0] = '\0';
}

void scr_set_width(int cols) {
    g_width = cols < 20 ? 20 : (cols > SCR_COLS - 4 ? SCR_COLS - 4 : cols);
}

int scr_width(void) { return g_width; }

static void newline(void) {
    g_total++;
    if (g_count < SCR_LINES) g_count++;
    else g_first = (g_first + 1) % SCR_LINES;
    g_len = 0;
    last()[0] = '\0';
}

static void put(char c) {
    unsigned char u = (unsigned char)c;
    /* Renk gibi ANSI dizileri ekrana çöp basmasın; yalnızca "ekranı sil" uygulanır */
    if (g_esc == 1) { g_esc = (c == '[') ? 2 : 0; g_arg = 0; return; }
    if (g_esc == 2) {
        if (c >= '0' && c <= '9' && g_arg < 1000) g_arg = g_arg * 10 + c - '0';
        if (u < 0x40 || u > 0x7E) return;
        g_esc = 0;
        if (c == 'J') scr_clear();
        if (c == 'm' && (g_arg == 8 || g_arg == 28)) g_hidden = g_arg == 8;
        return;
    }
    if (u == 27) { g_esc = 1; return; }
    if (c == '\n') { newline(); return; }
    if (c == '\t') { do put(' '); while (g_len % 8); return; }
    if (c == '\b') {
        while (g_len > 0 && ((unsigned char)last()[g_len - 1] & 0xC0) == 0x80) g_len--;
        if (g_len > 0) g_len--;
        last()[g_len] = '\0';
        return;
    }
    if (u < 32) return;
    if (g_len >= g_width && (u & 0xC0) != 0x80) newline();     /* UTF-8 harfi ortadan bölünmez */
    if (g_len >= SCR_COLS - 1) return;
    last()[g_len++] = c;
    last()[g_len] = '\0';
}

void scr_write(const char *s, int n) { for (int i = 0; i < n; i++) put(s[i]); }
void scr_puts(const char *s)         { while (*s) put(*s++); }
int  scr_input_hidden(void)          { return g_hidden; }
void scr_show_input(void)            { g_hidden = 0; }
int  scr_count(void)                 { return g_count; }
unsigned scr_total(void)             { return g_total; }
const char *scr_line(int i)          { return g_line[(g_first + i) % SCR_LINES]; }
