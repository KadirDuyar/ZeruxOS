/* cc — kaynak metni simgelere ayırır, #define adlarını açar (bkz. cc.h) */
#include "cc.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

#define MACRO_MAX  128
#define MACRO_TEXT 8192
#define DEPTH_MAX  8

int   g_tok, g_num, g_str_len;
float g_fnum;
char  g_id[NAME_MAX], g_str[STR_MAX];

static const char *g_file, *g_p;
static int         g_line, g_depth, g_line_start;
static const char *g_back[DEPTH_MAX];               /* açılan #define bitince dönülecek yer */
static struct { char name[NAME_MAX]; const char *text; } g_macros[MACRO_MAX];
static int         g_macro_n, g_text_n;
static char        g_text[MACRO_TEXT];

static const struct { const char *name; int tok; } KEYWORDS[] = {
    { "int", K_INT }, { "long", K_INT }, { "char", K_CHAR }, { "float", K_FLOAT }, { "void", K_VOID },
    { "const", K_CONST }, { "signed", K_CONST }, { "static", K_STATIC },
    { "if", K_IF }, { "else", K_ELSE }, { "while", K_WHILE }, { "do", K_DO }, { "for", K_FOR },
    { "break", K_BREAK }, { "continue", K_CONTINUE }, { "return", K_RETURN }, { "sizeof", K_SIZEOF },
    { "switch", K_SWITCH }, { "case", K_CASE }, { "default", K_DEFAULT },
    { "double", K_UNSUPPORTED }, { "unsigned", K_UNSUPPORTED }, { "short", K_UNSUPPORTED }, { "struct", K_UNSUPPORTED },
    { "union", K_UNSUPPORTED }, { "enum", K_UNSUPPORTED }, { "typedef", K_UNSUPPORTED }, { "goto", K_UNSUPPORTED },
    { "extern", K_UNSUPPORTED },
};

void die(const char *format, ...) {
    char msg[160];
    va_list ap;
    va_start(ap, format);
    vsnprintf(msg, sizeof(msg), format, ap);
    va_end(ap);
    dprintf(2, "%s:%d: error: %s\n", g_file, g_line, msg);
    exit(1);
}

void lex_open(const char *file, const char *text) {
    g_file = file;
    g_p = text;
    g_line = 1;
    g_depth = 0;
    g_line_start = 1;
    lex_next();
}

void lex_save(lex_state_t *s) { s->p = g_p; s->line = g_line; s->tok = g_tok; s->depth = g_depth; }
void lex_restore(const lex_state_t *s) { g_p = s->p; g_line = s->line; g_tok = s->tok; g_depth = s->depth; }

static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_name(int c)  { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || is_digit(c); }
static int hex(int c) {
    if (is_digit(c)) return c - '0';
    c |= 32;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static void name(char *out) {
    int n = 0;
    while (is_name(*g_p)) {
        if (n == NAME_MAX - 1) die("name is longer than %d characters", NAME_MAX - 1);
        out[n++] = *g_p++;
    }
    out[n] = '\0';
}

/* '#' ile başlayan satır: include yok sayılır (işlevler hazır gelir), define saklanır */
static void directive(void) {
    char word[NAME_MAX];
    g_p++;
    while (*g_p == ' ' || *g_p == '\t') g_p++;
    name(word);
    while (*g_p == ' ' || *g_p == '\t') g_p++;
    if (!strcmp(word, "include")) {
        if (*g_p != '<') die("only #include <...> is supported");
        while (*g_p && *g_p != '\n') g_p++;
        return;
    }
    if (strcmp(word, "define")) die("#%s is not supported", word);
    if (g_macro_n == MACRO_MAX) die("too many #define lines");
    name(g_macros[g_macro_n].name);
    if (!g_macros[g_macro_n].name[0]) die("name expected after #define");
    if (*g_p == '(') die("#define with parameters is not supported");
    g_macros[g_macro_n++].text = g_text + g_text_n;
    int quote = 0;
    for (; *g_p && *g_p != '\n'; g_p++) {
        if (!quote && g_p[0] == '/' && (g_p[1] == '/' || g_p[1] == '*')) break;       /* açıklama metne girmez */
        if (*g_p == '\\' && quote && g_p[1] && g_p[1] != '\n' && g_text_n < MACRO_TEXT - 2) g_text[g_text_n++] = *g_p++;
        else if (*g_p == quote) quote = 0;
        else if (!quote && (*g_p == '"' || *g_p == '\'')) quote = *g_p;
        if (g_text_n >= MACRO_TEXT - 2) die("#define texts are too long");
        g_text[g_text_n++] = *g_p;
    }
    g_text[g_text_n++] = '\0';
}

/* Boşluk, açıklama ve # satırları. Biten #define metninden kaynağa döner */
static void skip(void) {
    for (;;) {
        if (*g_p == '\n') { g_p++; if (!g_depth) { g_line++; g_line_start = 1; } }
        else if (*g_p == ' ' || *g_p == '\t' || *g_p == '\r') g_p++;
        else if (g_p[0] == '/' && g_p[1] == '/') while (*g_p && *g_p != '\n') g_p++;
        else if (g_p[0] == '/' && g_p[1] == '*') {
            for (g_p += 2; *g_p && !(g_p[0] == '*' && g_p[1] == '/'); g_p++) if (*g_p == '\n') g_line++;
            if (!*g_p) die("comment is not closed");
            g_p += 2;
        }
        else if (*g_p == '#' && g_line_start && !g_depth) directive();
        else if (!*g_p && g_depth) g_p = g_back[--g_depth];
        else return;
    }
}

static int escape(void) {
    int c = *g_p++;
    switch (c) {
        case 'n': return '\n';
        case 't': return '\t';
        case 'r': return '\r';
        case 'a': return 7;
        case 'b': return 8;
        case 'e': return 27;
        case '\\': case '\'': case '"': case '?': return c;
        case 'x': {
            int v = 0, n = 0;
            for (; n < 2 && hex(*g_p) >= 0; n++) v = v * 16 + hex(*g_p++);
            if (!n) die("hex digit expected after \\x");
            return v;
        }
    }
    if (c < '0' || c > '7') die("unknown escape in text");
    int v = c - '0';
    for (int n = 1; n < 3 && *g_p >= '0' && *g_p <= '7'; n++) v = v * 8 + *g_p++ - '0';
    return v;
}

static void number(void) {
    g_tok = T_NUM;
    uint32_t v = 0;
    if (g_p[0] == '0' && (g_p[1] | 32) == 'x') {
        int n = 0;
        for (g_p += 2; hex(*g_p) >= 0; g_p++, n++) v = v * 16 + (uint32_t)hex(*g_p);
        if (!n || n > 8) die("bad hex number");
    } else {
        const char *start = g_p;
        while (is_digit(*g_p)) g_p++;
        if (*g_p == '.' || (*g_p | 32) == 'e') {
            double d = 0, scale = 1;
            for (const char *q = start; q < g_p; q++) d = d * 10 + (*q - '0');
            if (*g_p == '.') for (g_p++; is_digit(*g_p); g_p++) { scale /= 10; d += (*g_p - '0') * scale; }
            if ((*g_p | 32) == 'e') {
                g_p++;
                int neg = *g_p == '-', e = 0;
                if (*g_p == '-' || *g_p == '+') g_p++;
                if (!is_digit(*g_p)) die("bad number");
                for (; is_digit(*g_p); g_p++) if (e < 100) e = e * 10 + (*g_p - '0');
                for (; e > 0 && e < 100; e--) d = neg ? d / 10 : d * 10;
                if (e >= 100) d = neg ? 0 : 1e300 * 1e300;
            }
            if ((*g_p | 32) == 'f') g_p++;
            g_tok = T_FNUM;
            g_fnum = (float)d;
        } else {
            for (const char *q = start; q < g_p; q++) {
                if (v > 214748364u || (v == 214748364u && *q > '8')) die("number does not fit in int");
                v = v * 10 + (uint32_t)(*q - '0');
            }
            if ((*g_p | 32) == 'l') g_p++;
        }
    }
    if (is_name(*g_p)) die("bad number");
    g_num = (int)v;
}

void lex_next(void) {
    skip();
    g_line_start = 0;
    char c = *g_p;
    if (!c) { g_tok = T_EOF; return; }
    if (is_digit(c) || (c == '.' && is_digit(g_p[1]))) { number(); return; }
    if (is_name(c)) {
        name(g_id);
        for (int i = g_macro_n - 1; i >= 0; i--) {
            if (strcmp(g_macros[i].name, g_id)) continue;
            if (g_depth == DEPTH_MAX) die("#define '%s' expands into itself", g_id);
            g_back[g_depth++] = g_p;
            g_p = g_macros[i].text;
            lex_next();
            return;
        }
        g_tok = T_ID;
        for (unsigned i = 0; i < sizeof(KEYWORDS) / sizeof(KEYWORDS[0]); i++) if (!strcmp(KEYWORDS[i].name, g_id)) g_tok = KEYWORDS[i].tok;
        if (g_tok == K_UNSUPPORTED) die("'%s' is not supported%s", g_id, !strcmp(g_id, "double") ? "; use float" : "");
        return;
    }
    if (c == '"') {
        g_tok = T_STR;
        g_str_len = 0;
        while (*g_p == '"') {                                    /* yan yana yazılan metinler birleşir */
            for (g_p++; *g_p != '"'; ) {
                if (!*g_p || *g_p == '\n') die("text is not closed");
                if (g_str_len == STR_MAX - 1) die("text is longer than %d characters", STR_MAX - 1);
                int ch = *g_p++;
                g_str[g_str_len++] = (char)(ch == '\\' ? escape() : ch);
            }
            g_p++;
            skip();
        }
        return;
    }
    if (c == '\'') {
        g_p++;
        if (!*g_p || *g_p == '\n' || *g_p == '\'') die("bad character");
        int ch = *g_p++;
        g_num = (signed char)(ch == '\\' ? escape() : ch);
        if (*g_p++ != '\'') die("bad character");
        g_tok = T_NUM;
        return;
    }
    static const char OPS[][4] = { "...", "<<=", ">>=", "==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "++", "--",
                                   "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=" };
    for (unsigned i = 0; i < sizeof(OPS) / sizeof(OPS[0]); i++) {
        int n = strlen(OPS[i]);
        if (strncmp(g_p, OPS[i], n)) continue;
        g_tok = T3(OPS[i][0], OPS[i][1], OPS[i][2]);
        g_p += n;
        return;
    }
    if (!strchr("+-*/%=<>!~&|^?:;,(){}[]", c)) die("unexpected character '%c'", c);
    g_tok = c;
    g_p++;
}

int lex_accept(int tok) {
    if (g_tok != tok) return 0;
    lex_next();
    return 1;
}

void lex_expect(int tok) {
    if (g_tok != tok) die("'%c' expected", tok);
    lex_next();
}
