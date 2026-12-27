/* =============================================================================
 * ZeruX OS — Metin Düzenleyici: belge
 * File: user_apps/apps/editor/doc.h
 * =============================================================================
 * Metin, imleç, seçim, geri alma, dosya okuma/yazma. Pencere bilmez: penceresiz sınanabilir.
 * Konumlar bayt cinsindendir ve hep bir harfin başını gösterir; satır ve sütun 0'dan başlar.
 */
#ifndef ED_DOC_H
#define ED_DOC_H

#define DOC_MAX (1024 * 1024)            /* en büyük dosya */
#define DOC_TAB 4

enum { DOC_OK, DOC_ERR = -1, DOC_BINARY = -2, DOC_BIG = -3 };        /* DOC_ERR: neden errno'da */

int         doc_new(void);
int         doc_load(const char *path);                  /* başarısızsa açık belge değişmez */
int         doc_save(const char *path);                  /* yarıda kalırsa eski dosya bozulmaz */
int         doc_dirty(void);
int         doc_crlf(void);                              /* Windows satır sonu: kaydederken korunur */

const char *doc_text(void);                              /* '\0' ile biter */
int         doc_len(void);
int         doc_lines(void);
int         doc_line(int i);                             /* satırın başı; i = doc_lines() -> metnin sonu */
int         doc_line_end(int i);                         /* '\n' hariç */
int         doc_line_of(int pos);
int         doc_col(int pos);                            /* ekrandaki sütun: sekme DOC_TAB'ın katına gider */
int         doc_at(int line, int col);                   /* o yere en yakın konum */
int         doc_next(int pos);
int         doc_prev(int pos);
int         doc_word(int pos, int dir);                  /* bir sözcük ileri (1) / geri (-1) */

int         doc_cur(void);
int         doc_sel(int *from, int *to);                 /* seçim var mı */
void        doc_move(int pos, int extend);               /* extend: seçimi uzat */
void        doc_vmove(int lines, int extend);            /* yukarı/aşağı; istenen sütunu hatırlar */

int         doc_insert(const char *s, int n);            /* seçimin yerine; sığmazsa -1 */
int         doc_erase(int dir);                          /* seçimi, yoksa imlecin önünü (-1) / ardını (1) */
int         doc_undo(void);
int         doc_redo(void);
int         doc_find(const char *what, int from, int dir);   /* ASCII harf büyüklüğüne bakmaz, başa sarar; -1 = yok */

#endif /* ED_DOC_H */
