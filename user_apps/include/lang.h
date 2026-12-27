/* =============================================================================
 * ZeruX OS — Arayüz dili
 * File: user_apps/include/lang.h
 * =============================================================================
 * Kaynaktaki metin İngilizcedir ve çevirinin anahtarı da odur: tr("Open") İngilizcede olduğu gibi döner,
 * başka dilde /disk/fat0/cfg/lang/<dil>.txt içindeki karşılığı döner (kaynağı user_apps/lang/).
 *
 * Yeni metin: koda tr("..."), user_apps/lang/tr.txt'ye bir satır. Unutulursa imaj oluşmaz (tools/check_lang.py).
 * Kernel iletileri, servis kayıtları ve FTP yanıtları her zaman İngilizcedir.
 *
 * Dil: LANG ortam değişkeni, yoksa cfg/lang.cfg ("LANG=tr"), yoksa İngilizce. Program ilk metinde okur;
 * açık program dilini değiştirmez.
 */
#ifndef _LANG_H
#define _LANG_H

const char *tr(const char *en) __attribute__((format_arg(1)));

/* Sabit tablodaki metin: denetim görsün diye. Kullanıldığı yerde tr() ile çevrilir */
#define TR_N(s) s

typedef struct { const char *code, *name; } lang_t;
extern const lang_t LANGS[];             /* sonu { 0, 0 } */

const char *lang_code(void);             /* seçili dil: "en", "tr" */
int         lang_set(const char *code);  /* sistemin dili; ZX_CAP_USERS. 0 | -1 (errno) */
void        lang_refresh(void);          /* uzun süre açık kalan program: dil değiştiyse yenisine geçer */
int         lang_pair_ok(const char *en, const char *text);  /* %s, %d ... aynı sırada mı */

#endif /* _LANG_H */
