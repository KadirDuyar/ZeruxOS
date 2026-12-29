/* cc — bildirimler, ifadeler, deyimler (bkz. cc.h) */
#include "cc.h"
#include "string.h"

#define SYM_MAX   1024
#define FUNC_MAX  256
#define FIX_MAX   8192
#define PARAM_MAX 8
#define CASE_MAX  256
#define NEST_MAX  40                 /* iç içe geçme sınırı: derleyicinin kendi özyinelemesi */

enum { S_LOCAL, S_GLOBAL, S_FUNC };
typedef struct { char name[NAME_MAX]; int kind, type, val; } sym_t;     /* val: ebp'ye uzaklık | program tabanına uzaklık | işlev sırası */
typedef struct { char name[NAME_MAX]; int ret, n, any, at, param[PARAM_MAX]; } func_t;

static sym_t  g_syms[SYM_MAX];
static func_t g_funcs[FUNC_MAX];
static struct { int at, func; } g_fix[FIX_MAX];                        /* çağrıların adresleri sonda yazılır */
static int    g_sym_n, g_func_n, g_fix_n;
static int    g_user_sym, g_user_func;                                 /* hazır işlevlerden sonraki ilk sıra */
static int    g_scope, g_local, g_frame, g_ret, g_nest;
static int    g_in_func, g_loops, g_breaks, g_continues, g_can_break;
static struct { int value, at; } g_cases[CASE_MAX];
static int    g_case_n, g_default, g_in_switch;

static val_t assign(void);
static val_t unary(void);

static void deeper(void) { if (++g_nest > NEST_MAX) die("nested too deeply"); }

/* ── Adlar ──────────────────────────────────────────────────────────────── */

static sym_t *find(const char *name, int from) {
    for (int i = g_sym_n - 1; i >= from; i--) if (!strcmp(g_syms[i].name, name)) return &g_syms[i];
    return 0;
}

static sym_t *declare(const char *name, int kind, int type, int val) {
    if (find(name, g_scope)) die("'%s' is already defined", name);
    if (g_sym_n == SYM_MAX) die("too many names");
    sym_t *s = &g_syms[g_sym_n++];
    strcpy(s->name, name);
    s->kind = kind;
    s->type = type;
    s->val = val;
    return s;
}

/* ── Sabit ifadeler: dizi boyu, case, genel değişkenin ilk değeri ───────── */

typedef struct { int is_float, i; double d; } const_t;

static int precedence(int op) {
    switch (op) {
        case '*': case '/': case '%': return 10;
        case '+': case '-': return 9;
        case T2('<', '<'): case T2('>', '>'): return 8;
        case '<': case '>': case T2('<', '='): case T2('>', '='): return 7;
        case T2('=', '='): case T2('!', '='): return 6;
        case '&': return 5;
        case '^': return 4;
        case '|': return 3;
        case T2('&', '&'): return 2;
        case T2('|', '|'): return 1;
    }
    return 0;
}

static const_t const_expr(int min) {
    const_t l = { 0, 0, 0 };
    deeper();
    if (g_tok == T_NUM) { l.i = g_num; lex_next(); }
    else if (g_tok == T_FNUM) { l.is_float = 1; l.d = g_fnum; lex_next(); }
    else if (lex_accept('(')) { l = const_expr(1); lex_expect(')'); }
    else if (lex_accept('-')) { l = const_expr(11); l.i = (int)(0u - (uint32_t)l.i); l.d = -l.d; }
    else die("constant expected");
    if (!l.is_float) l.d = l.i;
    for (int op; (op = g_tok) && precedence(op) >= min && precedence(op) >= 8; ) {
        lex_next();
        const_t r = const_expr(precedence(op) + 1);
        uint32_t a = (uint32_t)l.i, b = (uint32_t)r.i;
        if (l.is_float || r.is_float) {
            if (op == '+') l.d += r.d; else if (op == '-') l.d -= r.d; else if (op == '*') l.d *= r.d;
            else if (op == '/' && r.d != 0) l.d /= r.d; else die("bad constant");
            l.is_float = 1;
            continue;
        }
        if (op == '+') l.i = (int)(a + b); else if (op == '-') l.i = (int)(a - b); else if (op == '*') l.i = (int)(a * b);
        else if (op == T2('<', '<')) l.i = (int)(a << (b & 31)); else if (op == T2('>', '>')) l.i = l.i >> (b & 31);
        else if (r.i == 0 || (r.i == -1 && a == 0x80000000u)) die("division by zero");
        else l.i = op == '/' ? l.i / r.i : l.i % r.i;
        l.d = l.i;
    }
    g_nest--;
    return l;
}

static int const_int(void) {
    const_t c = const_expr(1);
    if (c.is_float) die("whole number expected");
    return c.i;
}

/* ── Türler ─────────────────────────────────────────────────────────────── */

static int is_type(void) { return g_tok >= K_INT && g_tok <= K_STATIC; }

static int base_type(void) {
    int t = -1;
    for (; is_type(); lex_next()) {
        if (g_tok == K_STATIC && g_in_func) die("static variables in a function are not supported");
        int now = g_tok == K_INT ? INT : g_tok == K_CHAR ? CHAR : g_tok == K_FLOAT ? FLOAT : g_tok == K_VOID ? VOID : -1;
        if (now >= 0 && t >= 0 && !(now == INT && t == INT)) die("two types in one declaration");
        if (now >= 0) t = now;
    }
    if (t < 0) die("type expected");
    return t;
}

static int stars(int t) {
    while (lex_accept('*')) { t = type_make(PTR, t, 0); while (lex_accept(K_CONST)) { } }
    return t;
}

static void take_name(char *out) {
    if (g_tok != T_ID) die("name expected");
    strcpy(out, g_id);
    lex_next();
}

/* [3][4]. İlk boy boş bırakılabilir: *open = 1 ve eleman türü döner */
static int dims(int t, int *open) {
    if (!lex_accept('[')) return t;
    if (open && lex_accept(']')) { *open = 1; return dims(t, 0); }
    int n = const_int();
    lex_expect(']');
    return type_make(ARR, dims(t, 0), n);
}

/* ── İfadeler ───────────────────────────────────────────────────────────── */

static val_t expr(void) {
    val_t v = assign();
    while (lex_accept(',')) v = assign();
    return v;
}

static val_t call(int index) {
    int at, n = 0;
    W(0x81, 0xEC);                                                      /* sub esp, bağımsız değişkenler */
    at = g_code_n;
    put32(0);
    for (; g_tok != ')'; n++) {
        if (n) lex_expect(',');
        val_t v = rvalue(assign());
        if (n < g_funcs[index].n) convert(v, g_funcs[index].param[n], 0);
        else if (!g_funcs[index].any) die("too many arguments for '%s'", g_funcs[index].name);
        else if (v.t == INT) widen();                                   /* sistem çağrısı yazmacın tamamına bakar */
        W(0x89, 0x84, 0x24);
        put32((uint32_t)(n * WORD));
    }
    lex_next();
    if (n < g_funcs[index].n) die("too few arguments for '%s'", g_funcs[index].name);
    n *= WORD;
    memcpy(g_code + at, &n, 4);
    if (g_fix_n == FIX_MAX) die("too many calls");
    E(0xE8);
    g_fix[g_fix_n].at = g_code_n;
    g_fix[g_fix_n++].func = index;
    put32(0);
    W(0x81, 0xC4);
    put32((uint32_t)n);
    return (val_t){ g_funcs[index].ret, 0, 0 };
}

static val_t primary(void) {
    val_t v = { INT, 0, 0 };
    if (g_tok == T_NUM) { v.zero = !g_num; load_imm((uint32_t)g_num); lex_next(); return v; }
    if (g_tok == T_FNUM) {
        uint32_t bits;
        memcpy(&bits, &g_fnum, 4);
        load_imm(bits);
        lex_next();
        v.t = FLOAT;
        return v;
    }
    if (g_tok == T_STR) {
        v.t = type_make(ARR, CHAR, g_str_len + 1);
        v.lv = 1;
        load_address(ro_string(g_str, g_str_len));
        lex_next();
        return v;
    }
    if (lex_accept('(')) { v = expr(); lex_expect(')'); return v; }
    char name[NAME_MAX];
    if (g_tok != T_ID) die("expression expected");
    take_name(name);
    if (!g_user_sym && !strcmp(name, "__asm")) {                        /* yalnızca hazır işlevlerde: ham komut baytları */
        lex_expect('(');
        put_raw((uint32_t)g_num);
        lex_next();
        lex_expect(')');
        return v;
    }
    sym_t *s = find(name, 0);
    if (!s) die("'%s' is not declared", name);
    if (s->kind == S_FUNC) {
        if (!lex_accept('(')) die("'%s' is a function; call it with ()", name);
        return call(s->val);
    }
    if (g_tok == '(') die("'%s' is not a function", name);
    if (s->kind == S_LOCAL) load_local(s->val); else load_address((uint32_t)s->val);
    return (val_t){ s->type, 1, 0 };
}

static void need_variable(val_t v) {
    if (!v.lv || g_types[v.t].kind == ARR) die("a variable is expected here");
}

/* ++ ve --: eax'te değişkenin adresi var */
static val_t step(val_t v, int op, int post) {
    need_variable(v);
    W(0x89, 0xC1);
    val_t old = rvalue(v);
    E(0x50, 0x51, 0x50);                                                /* eski değer; adres; işlemin solu */
    load_imm(1);
    val_t now = binop(op, old, (val_t){ INT, 0, 0 });
    convert(now, v.t, 0);
    E(0x59);
    store(v.t);
    if (post) E(0x58); else E(0x5A);
    return old;
}

static val_t postfix(void) {
    val_t v = primary();
    for (;;) {
        if (lex_accept('[')) {
            v = rvalue(v);
            if (g_types[v.t].kind != PTR) die("[] needs an array or a pointer");
            E(0x50);
            val_t i = rvalue(expr());
            if (i.t != INT) die("array index must be a whole number");
            lex_expect(']');
            v = binop('+', v, i);
            v = (val_t){ g_types[v.t].ref, 1, 0 };
        }
        else if (lex_accept(T2('+', '+'))) v = step(v, '+', 1);
        else if (lex_accept(T2('-', '-'))) v = step(v, '-', 1);
        else return v;
    }
}

static int size_of(void) {
    int t;
    if (g_tok == '(') {
        lex_next();
        if (is_type()) { t = dims(stars(base_type()), 0); lex_expect(')'); return g_types[t].size; }
        int code = g_code_n, fix = g_fix_n;                             /* ifade hesaplanmaz, yalnızca türü alınır */
        t = expr().t;
        g_code_n = code;
        g_fix_n = fix;
        lex_expect(')');
        return g_types[t].size;
    }
    int code = g_code_n, fix = g_fix_n;
    t = unary().t;
    g_code_n = code;
    g_fix_n = fix;
    return g_types[t].size;
}

static val_t unary_inner(void) {
    int op = g_tok;
    val_t v;
    switch (op) {
        case '-': case '+': case '~':
            lex_next();
            v = rvalue(unary());
            if (g_types[v.t].kind == PTR || (op == '~' && v.t == FLOAT)) die("this operator does not work with this type");
            if (op == '~') E(0xF7, 0xD0);
            if (op == '-' && v.t == FLOAT) E(0x35, 0x00, 0x00, 0x00, 0x80);
            if (op == '-' && v.t == INT) E(0xF7, 0xD8);
            v.zero = 0;
            return v;
        case '!':
            lex_next();
            truth(rvalue(unary()));
            E(0x0F, 0x94, 0xC0, 0x0F, 0xB6, 0xC0);
            return (val_t){ INT, 0, 0 };
        case '*':
            lex_next();
            v = rvalue(unary());
            if (g_types[v.t].kind != PTR || g_types[v.t].ref == VOID) die("* needs a pointer");
            return (val_t){ g_types[v.t].ref, 1, 0 };
        case '&':
            lex_next();
            v = unary();
            if (!v.lv) die("& needs a variable");
            return (val_t){ type_make(PTR, v.t, 0), 0, 0 };
        case T2('+', '+'): case T2('-', '-'):
            lex_next();
            return step(unary(), op & 0xFF, 0);
        case K_SIZEOF:
            lex_next();
            load_imm((uint32_t)size_of());
            return (val_t){ INT, 0, 0 };
        case '(': {
            lex_state_t s;
            lex_save(&s);
            lex_next();
            if (!is_type()) { lex_restore(&s); break; }
            int t = stars(base_type());
            lex_expect(')');
            v = unary();
            if (t == VOID && v.t == VOID) return v;
            v = rvalue(v);
            convert(v, t, 1);
            return (val_t){ t == CHAR ? INT : t, 0, v.zero && t != FLOAT };
        }
    }
    return postfix();
}

static val_t unary(void) {
    deeper();
    val_t v = unary_inner();
    g_nest--;
    return v;
}

static val_t binary(int min) {
    val_t l = unary();
    for (int op, prec; (prec = precedence(op = g_tok)) >= min && prec; ) {
        lex_next();
        l = rvalue(l);
        if (prec <= 2) {                                                /* && ve ||: sağ taraf gerekmiyorsa hesaplanmaz */
            truth(l);
            int skip = jump(prec == 2 ? 0x84 : 0x85, 0);
            truth(rvalue(binary(prec + 1)));
            patch(skip, g_code_n);
            E(0x0F, 0x95, 0xC0, 0x0F, 0xB6, 0xC0);
            l = (val_t){ INT, 0, 0 };
            continue;
        }
        E(0x50);
        l = binop(op, l, rvalue(binary(prec + 1)));
    }
    return l;
}

static val_t ternary(void) {
    val_t c = binary(1);
    if (g_tok != '?') return c;
    lex_next();
    truth(rvalue(c));
    int other = jump(0x84, 0);
    val_t a = expr();
    if (a.t != VOID) a = rvalue(a);
    int end = jump(0, 0);
    lex_expect(':');
    patch(other, g_code_n);
    val_t b = assign();
    if (b.t != VOID) b = rvalue(b);
    if (a.t == INT && b.t == FLOAT) {                                   /* ilk yarının değeri ancak şimdi çevrilebilir */
        int done = jump(0, 0);
        patch(end, g_code_n);
        convert(a, FLOAT, 0);
        patch(done, g_code_n);
        return b;
    }
    int from_zero = g_types[a.t].kind != PTR && a.zero && g_types[b.t].kind == PTR;
    if (!from_zero && a.t != b.t) convert(b, a.t, 0);
    patch(end, g_code_n);
    if (from_zero) return b;
    a.zero = 0;
    return a;
}

static val_t assign(void) {
    deeper();
    val_t l = ternary();
    int op = g_tok, base = 0;
    switch (op) {
        case T2('+', '='): case T2('-', '='): case T2('*', '='): case T2('/', '='): case T2('%', '='):
        case T2('&', '='): case T2('|', '='): case T2('^', '='): base = op & 0xFF; break;
        case T3('<', '<', '='): case T3('>', '>', '='): base = op & 0xFFFF; break;
    }
    if (op == '=' || base) {
        need_variable(l);
        lex_next();
        E(0x50);
        val_t old = { INT, 0, 0 }, r;
        if (base) { old = rvalue(l); E(0x50); }
        r = rvalue(assign());
        if (base) r = binop(base, old, r);
        convert(r, l.t, 0);
        E(0x59);
        store(l.t);
        l = (val_t){ l.t == CHAR ? INT : l.t, 0, 0 };
    }
    g_nest--;
    return l;
}

/* ── İlk değerler ───────────────────────────────────────────────────────── */

/* int a[] = { ... } için eleman sayısı: metin önce sayılır, sonra baştan okunur */
static int count_items(void) {
    if (g_tok == T_STR) return g_str_len + 1;
    lex_state_t s;
    lex_save(&s);
    lex_expect('{');
    int n = 0, depth = 0;
    while (g_tok != '}' || depth) {
        if (g_tok == T_EOF) die("'}' expected");
        if (!depth && g_tok != ',' && !n) n = 1;
        if (g_tok == '{' || g_tok == '(' || g_tok == '[') depth++;
        if (g_tok == '}' || g_tok == ')' || g_tok == ']') depth--;
        int comma = !depth && g_tok == ',';
        lex_next();
        if (comma && !(g_tok == '}' && !depth)) n++;
    }
    lex_restore(&s);
    return n;
}

/* Yerel (at: ebp'ye uzaklık) ya da genel (at: g_data içindeki yer) değişkene ilk değer. Diziler önceden sıfırlanmıştır */
static void init(int t, int at, int global) {
    const type_t *ty = &g_types[t];
    deeper();
    if (ty->kind == ARR && ty->ref == CHAR && g_tok == T_STR) {
        int n = g_str_len + 1 < ty->len ? g_str_len + 1 : ty->len;
        if (g_str_len > ty->len) die("text is longer than the array");
        if (global) memcpy(g_data + at, g_str, n);                      /* lex sonuna 0 koymaz: aşağıda */
        else {
            W(0xBE); put_word(BASE + ro_string(g_str, g_str_len));      /* mov esi; lea edi; mov ecx; rep movsb */
            W(0x8D, 0xBD); put32((uint32_t)at);
            E(0xB9); put32((uint32_t)n);
            E(0xF3, 0xA4);
        }
        if (global && g_str_len < ty->len) g_data[at + g_str_len] = 0;
        lex_next();
    } else if (ty->kind == ARR) {
        int ref = ty->ref, len = ty->len, size = g_types[ref].size;
        lex_expect('{');
        for (int i = 0; g_tok != '}'; i++) {
            if (i == len) die("too many values for the array");
            init(ref, at + i * size, global);
            if (!lex_accept(',') && g_tok != '}') die("',' or '}' expected");
        }
        lex_next();
    } else if (!global) {
        load_local(at);
        E(0x50);
        convert(rvalue(assign()), t, 0);
        E(0x59);
        store(t);
    } else if (g_tok == T_STR) {
        if (ty->kind != PTR || ty->ref != CHAR) die("number expected, but this is text");
        uint64_t a = BASE + ro_string(g_str, g_str_len);
        memcpy(g_data + at, &a, WORD);
        lex_next();
    } else {
        const_t c = const_expr(1);
        if (ty->kind == PTR && (c.is_float || c.i)) die("pointer expected, but this is a number");
        if (t == FLOAT) { float f = (float)c.d; memcpy(g_data + at, &f, 4); }
        else {
            int64_t v = c.is_float ? (int)c.d : c.i;
            memcpy(g_data + at, &v, ty->size);
        }
    }
    g_nest--;
}

/* int a = 1, *b, c[3]; Ad okunmadan önce çağrılır; ilk adın türü t */
static void variable(int t, const char *name) {
    int open = 0;
    t = dims(t, &open);
    if (open) {
        lex_expect('=');
        t = type_make(ARR, t, count_items());
    }
    if (t == VOID) die("a variable cannot be void");
    int size = g_types[t].size, has = open || lex_accept('=');
    if (g_in_func) {
        if (size > FRAME_MAX - g_local) die("local variables are bigger than %d KB; move the array out of the function", FRAME_MAX / 1024);
        g_local += (size + WORD - 1) & -WORD;
        if (g_local > g_frame) g_frame = g_local;
        declare(name, S_LOCAL, t, -g_local);
        if (has && g_types[t].kind == ARR) {
            W(0x8D, 0xBD); put32((uint32_t)-g_local);                   /* lea edi; mov ecx; xor eax, eax; rep stosb */
            E(0xB9); put32((uint32_t)size);
            E(0x31, 0xC0, 0xF3, 0xAA);
        }
        if (has) init(t, -g_local, 0);
        return;
    }
    size = (size + WORD - 1) & -WORD;
    int *used = has ? &g_data_n : &g_bss_n;
    if (size > (has ? DATA_MAX : BSS_MAX) - *used) die("global variables are too big");
    int at = *used;
    *used += size;
    declare(name, S_GLOBAL, t, (int)((has ? DATA_AT : BSS_AT) + (uint32_t)at));
    if (has) init(t, at, 1);
}

static void declaration(void) {
    int base = base_type();
    do {
        char name[NAME_MAX];
        int t = stars(base);
        take_name(name);
        variable(t, name);
    } while (lex_accept(','));
    lex_expect(';');
}

/* ── Deyimler ───────────────────────────────────────────────────────────── */

static void statement(void);

typedef struct { int sym, scope, local; } scope_t;
static scope_t scope_open(void) {
    scope_t s = { g_sym_n, g_scope, g_local };
    g_scope = g_sym_n;
    return s;
}
static void scope_close(scope_t s) { g_sym_n = s.sym; g_scope = s.scope; g_local = s.local; }

static int condition(void) {                                            /* yanlışsa atlanan zincir */
    lex_expect('(');
    truth(rvalue(expr()));
    lex_expect(')');
    return jump(0x84, 0);
}

/* Döngü gövdesi: break ve continue zincirlerini verir */
static void body(int *breaks, int *continues) {
    int b = g_breaks, c = g_continues, can = g_can_break;
    g_breaks = g_continues = 0;
    g_loops++;
    g_can_break = 1;
    statement();
    g_loops--;
    g_can_break = can;
    *breaks = g_breaks;
    *continues = g_continues;
    g_breaks = b;
    g_continues = c;
}

static void block(void) {                                               /* '{' okundu */
    scope_t s = scope_open();
    while (g_tok != '}') {
        if (g_tok == T_EOF) die("'}' expected: a block is not closed");
        if (is_type()) declaration(); else statement();
    }
    lex_next();
    scope_close(s);
}

static void loop_for(void) {
    scope_t s = scope_open();
    int out = 0, b, c;
    lex_expect('(');
    if (is_type()) declaration();
    else { if (g_tok != ';') expr(); lex_expect(';'); }
    int test = g_code_n;
    if (g_tok != ';') { truth(rvalue(expr())); out = jump(0x84, 0); }
    lex_expect(';');
    int to_body = jump(0, 0), next = g_code_n;
    if (g_tok != ')') expr();
    lex_expect(')');
    patch(jump(0, 0), test);
    patch(to_body, g_code_n);
    body(&b, &c);
    patch(c, next);
    patch(jump(0, 0), next);
    patch(b, g_code_n);
    patch(out, g_code_n);
    scope_close(s);
}

static void switch_statement(void) {
    int first = g_case_n, def = g_default, breaks = g_breaks, can = g_can_break, in = g_in_switch;
    lex_expect('(');
    if (rvalue(expr()).t != INT) die("switch needs a whole number");
    lex_expect(')');
    int choose = jump(0, 0);
    g_default = g_breaks = 0;
    g_can_break = g_in_switch = 1;
    statement();
    int end = jump(0, 0);
    patch(choose, g_code_n);
    for (int i = first; i < g_case_n; i++) {
        E(0x3D); put32((uint32_t)g_cases[i].value);                     /* cmp eax, değer */
        patch(jump(0x84, 0), g_cases[i].at);
        for (int k = first; k < i; k++) if (g_cases[k].value == g_cases[i].value) die("the same case twice: %d", g_cases[i].value);
    }
    if (g_default) patch(jump(0, 0), g_default);
    patch(end, g_code_n);
    patch(g_breaks, g_code_n);
    g_case_n = first;
    g_default = def;
    g_breaks = breaks;
    g_can_break = can;
    g_in_switch = in;
}

static void statement_inner(void) {
    int b, c, at, out;
    switch (g_tok) {
        case '{': lex_next(); block(); return;
        case ';': lex_next(); return;
        case K_IF: {
            int end = 0;
            do {                                                        /* else if zinciri: iç içe sayılmaz */
                lex_next();
                out = condition();
                statement();
                if (g_tok != K_ELSE) { patch(out, g_code_n); break; }
                end = jump(0, end);
                patch(out, g_code_n);
                lex_next();
                if (g_tok != K_IF) statement();
                else continue;
                break;
            } while (1);
            patch(end, g_code_n);
            return;
        }
        case K_WHILE:
            lex_next();
            at = g_code_n;
            out = condition();
            body(&b, &c);
            patch(c, at);
            patch(jump(0, 0), at);
            patch(b, g_code_n);
            patch(out, g_code_n);
            return;
        case K_DO:
            lex_next();
            at = g_code_n;
            body(&b, &c);
            patch(c, g_code_n);
            if (!lex_accept(K_WHILE)) die("'while' expected after do");
            out = condition();
            patch(jump(0, 0), at);
            patch(out, g_code_n);
            patch(b, g_code_n);
            lex_expect(';');
            return;
        case K_FOR: lex_next(); loop_for(); return;
        case K_SWITCH: lex_next(); switch_statement(); return;
        case K_CASE: case K_DEFAULT:
            if (!g_in_switch) die("case is outside of a switch");
            if (g_tok == K_DEFAULT) {
                if (g_default) die("default is used twice");
                lex_next();
                g_default = g_code_n;
            } else {
                lex_next();
                if (g_case_n == CASE_MAX) die("too many cases");
                g_cases[g_case_n].value = const_int();
                g_cases[g_case_n++].at = g_code_n;
            }
            lex_expect(':');
            return;
        case K_BREAK:
            if (!g_can_break) die("break is outside of a loop");
            lex_next();
            g_breaks = jump(0, g_breaks);
            break;
        case K_CONTINUE:
            if (!g_loops) die("continue is outside of a loop");
            lex_next();
            g_continues = jump(0, g_continues);
            break;
        case K_RETURN:
            lex_next();
            if (g_tok != ';') {
                if (g_ret == VOID) die("a void function cannot return a value");
                convert(rvalue(expr()), g_ret, 0);
            } else if (g_ret != VOID) die("return needs a value");
            E(0xC9, 0xC3);
            break;
        case K_ELSE: die("else without if");
        default:
            if (is_type()) die("a declaration needs { } here");
            expr();
    }
    lex_expect(';');
}

static void statement(void) {
    deeper();
    statement_inner();
    g_nest--;
}

/* ── İşlevler ───────────────────────────────────────────────────────────── */

static int func_add(const char *name) {
    if (g_func_n == FUNC_MAX) die("too many functions");
    memset(&g_funcs[g_func_n], 0, sizeof(func_t));
    strcpy(g_funcs[g_func_n].name, name);
    g_funcs[g_func_n].at = -1;
    return g_func_n++;
}

static void function(int ret, const char *name) {                       /* '(' okundu */
    char names[PARAM_MAX][NAME_MAX];
    func_t f;
    memset(&f, 0, sizeof(f));
    f.ret = ret;
    if (g_tok == K_VOID) {
        lex_state_t s;
        lex_save(&s);
        lex_next();
        if (g_tok != ')') lex_restore(&s);
    }
    while (g_tok != ')') {
        if (f.n || f.any) lex_expect(',');
        if (lex_accept(T3('.', '.', '.'))) { f.any = 1; break; }
        if (f.n == PARAM_MAX) die("more than %d parameters", PARAM_MAX);
        int open = 0, t = stars(base_type());
        names[f.n][0] = '\0';
        if (g_tok == T_ID) take_name(names[f.n]);
        t = dims(t, &open);
        if (open) t = type_make(PTR, t, 0);
        else if (g_types[t].kind == ARR) t = type_make(PTR, g_types[t].ref, 0);
        if (t == VOID) die("a parameter cannot be void");
        f.param[f.n++] = t;
    }
    lex_expect(')');

    sym_t *s = find(name, g_user_sym);
    if (s && s->kind != S_FUNC) die("'%s' is already defined", name);
    int index = s ? s->val : func_add(name);
    func_t *g = &g_funcs[index];
    if (!s) declare(name, S_FUNC, INT, index);
    else if (g->ret != f.ret || g->n != f.n || g->any != f.any || memcmp(g->param, f.param, sizeof(f.param)))
        die("'%s' does not match its earlier declaration", name);
    g->ret = f.ret;
    g->n = f.n;
    g->any = f.any;
    memcpy(g->param, f.param, sizeof(f.param));
    if (lex_accept(';')) return;

    if (g_tok != '{') die("'{' or ';' expected");
    if (g->at >= 0) die("'%s' is already defined", name);
    lex_next();
    g->at = g_code_n;
    scope_t outer = scope_open();
    g_in_func = 1;
    g_ret = ret;
    g_local = g_frame = 0;
    for (int i = 0; i < f.n; i++) {
        if (!names[i][0]) die("parameter %d has no name", i + 1);
        declare(names[i], S_LOCAL, f.param[i], (2 + i) * WORD);
    }
    E(0x55);
    W(0x89, 0xE5);
    W(0x81, 0xEC);                                                      /* push ebp; mov ebp, esp; sub esp, yerel */
    int frame = g_code_n;
    put32(0);
    block();
    memcpy(g_code + frame, &g_frame, 4);
    E(0x31, 0xC0, 0xC9, 0xC3);                                          /* return yazılmamışsa 0 */
    g_in_func = 0;
    scope_close(outer);
}

void parse_unit(void) {
    while (g_tok != T_EOF) {
        int base = base_type();
        if (lex_accept(';')) continue;
        for (int first = 1; ; first = 0) {
            char name[NAME_MAX];
            int t = stars(base);
            take_name(name);
            if (first && lex_accept('(')) { function(t, name); break; }
            variable(t, name);
            if (lex_accept(',')) continue;
            lex_expect(';');
            break;
        }
    }
}

/* Hazır işlevler bitti: program aynı adları yeniden tanımlayabilir */
void parse_runtime_done(void) {
    g_user_sym = g_scope = g_sym_n;
    g_user_func = g_func_n;
}

static int resolve(const char *name, int from, int to) {
    for (int i = from; i < to; i++) if (g_funcs[i].at >= 0 && !strcmp(g_funcs[i].name, name)) return g_funcs[i].at;
    return -1;
}

static void call_to(int at) { E(0xE8); put32((uint32_t)(at - (g_code_n + 4))); }

uint32_t parse_finish(void) {
    int start = resolve("main", g_user_func, g_func_n);
    if (start < 0) die("there is no main function");
    for (int i = 0; i < g_fix_n; i++) {
        const func_t *f = &g_funcs[g_fix[i].func];
        int at = f->at >= 0 ? f->at : resolve(f->name, 0, g_user_func); /* yalnızca bildirilmiş hazır işlev */
        if (at < 0) die("'%s' is declared but not defined", f->name);
        int rel = at - (g_fix[i].at + 4);
        memcpy(g_code + g_fix[i].at, &rel, 4);
    }
    uint32_t entry = CODE_AT + (uint32_t)g_code_n;
    W(0x8B, 0x04, 0x24);                                                /* eax = argc, ecx = argv; ebp = 0; push */
    if (g_m64) E(0x48, 0x8B, 0x4C, 0x24, 0x08); else E(0x8B, 0x4C, 0x24, 0x04);
    E(0x31, 0xED, 0x51, 0x50);
    call_to(start);
    E(0x50);
    call_to(resolve("exit", 0, g_user_func));
    return entry;
}
