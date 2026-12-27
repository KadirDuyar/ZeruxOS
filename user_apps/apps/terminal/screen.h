/* =============================================================================
 * ZeruX OS — Terminal: ekran tamponu
 * File: user_apps/apps/terminal/screen.h
 * =============================================================================
 */
#ifndef TERM_SCREEN_H
#define TERM_SCREEN_H

#define SCR_LINES 1000
#define SCR_COLS  160            /* satır başına bayt ('\0' dahil) */

void        scr_clear(void);
void        scr_set_width(int cols);          /* bundan uzun satır alta geçer */
int         scr_width(void);
void        scr_write(const char *s, int n);
void        scr_puts(const char *s);
unsigned    scr_total(void);                  /* açılıştan beri başlanan satır: kaydırılmış görünüm yerinde kalsın */
int         scr_count(void);                  /* son (tamamlanmamış) satır dahil */
int         scr_input_hidden(void);           /* program parola istiyor (ESC[8m) */
void        scr_show_input(void);
const char *scr_line(int i);                  /* 0 = en eski */

#endif /* TERM_SCREEN_H */
