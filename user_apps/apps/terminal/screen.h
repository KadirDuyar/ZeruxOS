/* =============================================================================
 * ZeruX OS — Terminal: ekran tamponu
 * File: user_apps/apps/terminal/screen.h
 * =============================================================================
 */
#ifndef TERM_SCREEN_H
#define TERM_SCREEN_H

#define SCR_LINES 200
#define SCR_COLS  160            /* satır başına bayt ('\0' dahil) */

void        scr_clear(void);
void        scr_set_width(int cols);          /* bundan uzun satır alta geçer */
void        scr_write(const char *s, int n);
void        scr_puts(const char *s);
int         scr_count(void);                  /* son (tamamlanmamış) satır dahil */
const char *scr_line(int i);                  /* 0 = en eski */

#endif /* TERM_SCREEN_H */
