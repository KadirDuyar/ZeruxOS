/* cc — x86 kodu: yükleme, saklama, dönüşüm, işlemler (bkz. cc.h) */
#include "cc.h"
#include "string.h"

#define TYPE_MAX 256

uint8_t g_code[CODE_MAX], g_ro[RO_MAX], g_data[DATA_MAX];
int     g_code_n, g_ro_n, g_data_n, g_bss_n;

type_t g_types[TYPE_MAX] = { { VOID, 0, 0, 1 }, { CHAR, 0, 0, 1 }, { INT, 0, 0, 4 }, { FLOAT, 0, 0, 4 } };
static int g_type_n = 4;

/* Aynı tür hep aynı numarayı alır: türler == ile karşılaştırılır */
int type_make(int kind, int ref, int len) {
    for (int i = 4; i < g_type_n; i++) if (g_types[i].kind == kind && g_types[i].ref == ref && g_types[i].len == len) return i;
    if (g_type_n == TYPE_MAX) die("too many types");
    if (kind == ARR && (len <= 0 || len > BSS_MAX / g_types[ref].size)) die("bad array size");
    g_types[g_type_n] = (type_t){ kind, ref, len, kind == PTR ? 4 : len * g_types[ref].size };
    return g_type_n++;
}

void put(const uint8_t *bytes, int n) {
    if (g_code_n + n > CODE_MAX) die("program is too big");
    memcpy(g_code + g_code_n, bytes, n);
    g_code_n += n;
}

void put32(uint32_t v) { put((const uint8_t *)&v, 4); }
void put_raw(uint32_t v) { for (; v; v >>= 8) { uint8_t b = (uint8_t)v; put(&b, 1); } }

uint32_t ro_string(const char *s, int len) {
    if (g_ro_n + len + 1 > RO_MAX) die("too much text");
    uint32_t at = RO_BASE + (uint32_t)g_ro_n;
    memcpy(g_ro + g_ro_n, s, len);
    g_ro[g_ro_n + len] = 0;
    g_ro_n += len + 1;
    return at;
}

/* Hedefi henüz bilinmeyen atlamalar bir zincirdir: her birinin adres alanı bir öncekinin yerini tutar */
int jump(int cc, int chain) {
    if (cc) { uint8_t b[2] = { 0x0F, (uint8_t)cc }; put(b, 2); }
    else E(0xE9);
    put32((uint32_t)chain);
    return g_code_n - 4;
}

void patch(int chain, int target) {
    while (chain) {
        int next;
        memcpy(&next, g_code + chain, 4);
        int rel = target - (chain + 4);
        memcpy(g_code + chain, &rel, 4);
        chain = next;
    }
}

void load_imm(uint32_t v)   { E(0xB8); put32(v); }
void load_local(int offset) { E(0x8D, 0x85); put32((uint32_t)offset); }

val_t rvalue(val_t v) {
    const type_t *t = &g_types[v.t];
    if (t->kind == VOID) die("value expected, but this is void");
    if (v.lv) {
        if (t->kind == ARR) v.t = type_make(PTR, t->ref, 0);        /* dizinin değeri ilk elemanının adresi */
        else if (t->kind == CHAR) E(0x0F, 0xBE, 0x00);              /* movsx eax, byte [eax] */
        else E(0x8B, 0x00);
    }
    if (v.t == CHAR) v.t = INT;
    v.lv = 0;
    return v;
}

void truth(val_t v) {
    if (v.t == FLOAT) E(0x01, 0xC0);                                /* add eax, eax: -0.0 da sıfırdır */
    else E(0x85, 0xC0);
}

static void int_to_float(void) { E(0x50, 0xDB, 0x04, 0x24, 0xD9, 0x1C, 0x24, 0x58); }

/* C kesirli kısmı atar; fistp yuvarlar: denetim sözcüğü kesmeye alınıp geri konur */
static void float_to_int(void) {
    E(0x50, 0xD9, 0x04, 0x24,                                       /* push eax; fld [esp]      */
      0x83, 0xEC, 0x04, 0xD9, 0x3C, 0x24,                           /* sub esp, 4; fnstcw [esp] */
      0x66, 0x8B, 0x0C, 0x24, 0x66, 0x81, 0xC9, 0x00, 0x0C,         /* mov cx, [esp]; or cx, 0xC00 */
      0x66, 0x89, 0x4C, 0x24, 0x02, 0xD9, 0x6C, 0x24, 0x02,         /* mov [esp+2], cx; fldcw [esp+2] */
      0xDB, 0x5C, 0x24, 0x04, 0xD9, 0x2C, 0x24,                     /* fistp [esp+4]; fldcw [esp] */
      0x83, 0xC4, 0x04, 0x58);
}

void convert(val_t v, int to, int explicit_cast) {
    int from = g_types[v.t].kind, kind = g_types[to].kind;
    if (kind == ARR) die("an array cannot be assigned");
    if (v.t == to || (kind == VOID && explicit_cast)) return;
    if (kind == VOID) die("value expected, but this is void");
    if (from == PTR || kind == PTR) {
        if (from == FLOAT || kind == FLOAT) die("a pointer and a float cannot be converted");
        if (explicit_cast) { if (kind == CHAR) E(0x0F, 0xBE, 0xC0); return; }
        if (from == PTR && kind == PTR && (g_types[v.t].ref == VOID || g_types[to].ref == VOID)) return;
        if (kind == PTR && v.zero) return;
        if (from == PTR && kind == PTR) die("pointers to different types");
        die(from == PTR ? "number expected, but this is a pointer or an array" : "pointer expected, but this is a number");
    }
    if (from == FLOAT) float_to_int();
    else if (kind == FLOAT) int_to_float();
    if (kind == CHAR) E(0x0F, 0xBE, 0xC0);                          /* movsx eax, al */
}

void store(int type) {
    if (type == CHAR) E(0x88, 0x01);
    else E(0x89, 0x01);
}

static val_t setcc(int cc) {
    uint8_t b[6] = { 0x0F, (uint8_t)cc, 0xC0, 0x0F, 0xB6, 0xC0 };   /* setcc al; movzx eax, al */
    put(b, 6);
    return (val_t){ INT, 0, 0 };
}

static val_t float_op(int op, val_t l, val_t r) {
    if (r.t != FLOAT) int_to_float();
    if (l.t != FLOAT) E(0xDB, 0x04, 0x24, 0xD9, 0x1C, 0x24);
    E(0x50);                                                        /* [esp] = r, [esp+4] = l */
    int math = op == '+' ? 0x04 : op == '-' ? 0x24 : op == '*' ? 0x0C : op == '/' ? 0x34 : 0;
    if (math) {
        uint8_t b[3] = { 0xD8, (uint8_t)math, 0x24 };
        E(0xD9, 0x44, 0x24, 0x04);
        put(b, 3);
        E(0xD9, 0x5C, 0x24, 0x04, 0x83, 0xC4, 0x04, 0x58);
        return (val_t){ FLOAT, 0, 0 };
    }
    int less = op == '<' || op == T2('<', '=');
    if (less) E(0xD9, 0x44, 0x24, 0x04, 0xD9, 0x04, 0x24);
    else      E(0xD9, 0x04, 0x24, 0xD9, 0x44, 0x24, 0x04);
    E(0xDF, 0xE9, 0xDD, 0xD8);                                      /* fucomip st1; fstp st0 */
    val_t v = { INT, 0, 0 };
    /* Sayı olmayan (nan) değer hiçbir şeye eşit, hiçbir şeyden büyük ya da küçük değildir */
    if (op == '<' || op == '>') v = setcc(0x97);
    else if (op == T2('<', '=') || op == T2('>', '=')) v = setcc(0x93);
    else if (op == T2('=', '=')) E(0x0F, 0x94, 0xC0, 0x0F, 0x9B, 0xC1, 0x20, 0xC8, 0x0F, 0xB6, 0xC0);
    else if (op == T2('!', '=')) E(0x0F, 0x95, 0xC0, 0x0F, 0x9A, 0xC1, 0x08, 0xC8, 0x0F, 0xB6, 0xC0);
    else die("this operator does not work with float");
    E(0x83, 0xC4, 0x08);
    return v;
}

static int compare_cc(int op, int is_unsigned) {
    switch (op) {
        case T2('=', '='): return 0x94;
        case T2('!', '='): return 0x95;
        case '<':          return is_unsigned ? 0x92 : 0x9C;
        case '>':          return is_unsigned ? 0x97 : 0x9F;
        case T2('<', '='): return is_unsigned ? 0x96 : 0x9E;
        case T2('>', '='): return is_unsigned ? 0x93 : 0x9D;
    }
    return 0;
}

static int step_of(int ptr) {
    if (g_types[ptr].ref == VOID) die("arithmetic on a void pointer");
    return g_types[g_types[ptr].ref].size;
}

static void scale(int size) { if (size != 1) { E(0x69, 0xC0); put32((uint32_t)size); } }

val_t binop(int op, val_t l, val_t r) {
    int lp = g_types[l.t].kind == PTR, rp = g_types[r.t].kind == PTR, cc = compare_cc(op, lp || rp);
    if (lp || rp) {
        if (l.t == FLOAT || r.t == FLOAT) die("a pointer and a float cannot be used together");
        if (cc) {
            if (!(lp && rp) && !(lp ? r.zero : l.zero)) die("comparison of a pointer and a number");
            E(0x89, 0xC1, 0x58, 0x39, 0xC8);
            return setcc(cc);
        }
        if (op == '-' && lp && rp) {
            if (l.t != r.t) die("pointers to different types");
            E(0x89, 0xC1, 0x58, 0x29, 0xC8, 0x99, 0xB9);
            put32((uint32_t)step_of(l.t));
            E(0xF7, 0xF9);
            return (val_t){ INT, 0, 0 };
        }
        if ((op != '+' && op != '-') || (lp && rp) || (op == '-' && rp)) die("this operator does not work with pointers");
        if (lp) scale(step_of(l.t));
        E(0x89, 0xC1, 0x58);
        if (rp) scale(step_of(r.t));
        if (op == '+') E(0x01, 0xC8); else E(0x29, 0xC8);
        return (val_t){ lp ? l.t : r.t, 0, 0 };
    }
    if (l.t == FLOAT || r.t == FLOAT) return float_op(op, l, r);
    E(0x89, 0xC1, 0x58);                                            /* mov ecx, eax; pop eax */
    if (cc) { E(0x39, 0xC8); return setcc(cc); }
    switch (op) {
        case '+': E(0x01, 0xC8); break;
        case '-': E(0x29, 0xC8); break;
        case '*': E(0x0F, 0xAF, 0xC1); break;
        case '/': E(0x99, 0xF7, 0xF9); break;
        case '%': E(0x99, 0xF7, 0xF9, 0x89, 0xD0); break;
        case '&': E(0x21, 0xC8); break;
        case '|': E(0x09, 0xC8); break;
        case '^': E(0x31, 0xC8); break;
        case T2('<', '<'): E(0xD3, 0xE0); break;
        case T2('>', '>'): E(0xD3, 0xF8); break;
        default: die("unknown operator");
    }
    return (val_t){ INT, 0, 0 };
}
