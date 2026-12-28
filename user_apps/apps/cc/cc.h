/* =============================================================================
 * ZeruX OS — cc: küçük C derleyicisi
 * File: user_apps/apps/cc/cc.h
 * =============================================================================
 * Tek geçişlidir: kaynak okunurken makine kodu üretilir; ayrı bir assembler ya da linker yoktur.
 *   lex.c    kaynak metin → simgeler, #define
 *   gen.c    x86 kodu, tür dönüşümleri, işlemler
 *   parse.c  bildirimler, ifadeler, deyimler
 *   rt.c     printf, scanf gibi hazır işlevler (aynı dilde yazılıdır, her programla birlikte derlenir)
 *   main.c   komut satırı ve ELF dosyası
 * İfadenin değeri eax'tedir; float da eax'te bit olarak taşınır, hesap x87'de yapılır.
 */
#ifndef _CC_H
#define _CC_H

#include <stdint.h>

/* Bölümlerin adresleri sabittir: başvurular sonradan düzeltilmek zorunda kalmaz */
#define CODE_BASE 0x50000000u
#define RO_BASE   0x50080000u
#define DATA_BASE 0x50100000u
#define BSS_BASE  0x50200000u
#define CODE_MAX  (256 * 1024)
#define RO_MAX    (64 * 1024)
#define DATA_MAX  (64 * 1024)
#define BSS_MAX   (4 * 1024 * 1024)
#define FRAME_MAX (16 * 1024)           /* yığın 8 MB; tek işlevde bundan çoğu yanlışlıktır */
#define SRC_MAX   (128 * 1024)
#define NAME_MAX  32
#define STR_MAX   1024

/* ── Simgeler ── İşleçler kendi karakterleridir: '+', T2('+','=')  */
#define T2(a, b)    ((a) | (b) << 8)
#define T3(a, b, c) ((a) | (b) << 8 | (c) << 16)
enum { T_EOF = 0, T_NUM = 0x1000000, T_FNUM, T_STR, T_ID,
       K_INT, K_CHAR, K_FLOAT, K_VOID, K_CONST, K_STATIC, K_IF, K_ELSE, K_WHILE, K_DO, K_FOR, K_BREAK, K_CONTINUE,
       K_RETURN, K_SIZEOF, K_SWITCH, K_CASE, K_DEFAULT, K_UNSUPPORTED };

typedef struct { const char *p; int line, tok, depth; } lex_state_t;

extern int      g_tok, g_num, g_str_len;      /* o anki simge, sayı, metnin boyu */
extern float    g_fnum;
extern char     g_id[NAME_MAX], g_str[STR_MAX];

void lex_open(const char *file, const char *text);
void lex_next(void);
void lex_expect(int tok);
int  lex_accept(int tok);
void lex_save(lex_state_t *s);
void lex_restore(const lex_state_t *s);
void die(const char *format, ...) __attribute__((noreturn, format(printf, 1, 2)));

/* ── Türler ── */
enum { VOID, CHAR, INT, FLOAT, PTR, ARR };       /* ilk dördü tür numarasıdır da */
typedef struct { int kind, ref, len, size; } type_t;
extern type_t g_types[];
int type_make(int kind, int ref, int len);

/* Bir ifadenin sonucu. lv: eax'te değer değil adresi var; zero: sabit 0 (işaretçiye atanabilir) */
typedef struct { int t, lv, zero; } val_t;

/* ── Üretilen program ── */
extern uint8_t g_code[], g_ro[], g_data[];
extern int     g_code_n, g_ro_n, g_data_n, g_bss_n;

void     put(const uint8_t *bytes, int n);
#define  E(...) do { static const uint8_t b_[] = { __VA_ARGS__ }; put(b_, sizeof(b_)); } while (0)
void     put32(uint32_t v);
void     put_raw(uint32_t v);                     /* sıfıra kadar olan baytları */
uint32_t ro_string(const char *s, int len);       /* sonuna 0 koyar, adresini verir */
int      jump(int cc, int chain);                 /* cc: 0 koşulsuz, 0x84 jz, 0x85 jnz. Zincirin yeni başı */
void     patch(int chain, int target);
void     load_imm(uint32_t v);
void     load_local(int offset);                  /* adresi */
val_t    rvalue(val_t v);
void     truth(val_t v);                          /* ZF = değer sıfır mı */
void     convert(val_t v, int to, int explicit_cast);
void     store(int type);                         /* [ecx] = eax */
val_t    binop(int op, val_t l, val_t r);         /* yığının tepesi l, eax r */

/* ── Derleme ── */
extern const char RUNTIME[];
void     parse_unit(void);                        /* lex_open ile açılan metnin tamamı */
void     parse_runtime_done(void);
uint32_t parse_finish(void);                      /* giriş noktasının adresi */

int cc_test(const char *self);

#endif
