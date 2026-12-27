#!/usr/bin/env python3
"""
ZeruX OS — libsound tablolarını üretir (sonuçlar hazır; yalnızca değiştirmek için gerekir).

Kullanım: python3 tablo_uret.py <minimp3.h>      zs_tables.h dosyasını yazar

ISO 11172-3 / 13818-3'ün sayısal tabloları (Huffman, ölçek bantları, sentez penceresi) CC0
(kamu malı) lisanslı minimp3'ten okunur: https://github.com/lieff/minimp3
Trigonometrik tablolar ve yeniden örnekleme süzgeci burada hesaplanır.
"""
import math
import os
import re
import sys

src = open(sys.argv[1]).read()


def grab(decl):
    """'decl[...] = { ... };' içindeki tam sayılar"""
    at = src.index(decl)
    body = src[src.index("{", at):src.index(";", at)]
    return [int(v) for v in re.findall(r"-?\d+", body)]


out = ["/* tablo_uret.py uretti; elle degistirmeyin.",
       " * Huffman, olcek bandi ve pencere degerleri: ISO 11172-3 / 13818-3 (CC0 lisansli minimp3 uzerinden). */",
       "#ifndef ZS_TABLES_H", "#define ZS_TABLES_H", "", "#include <stdint.h>", ""]


def emit(ctype, name, dims, vals):
    out.append(f"static const {ctype} {name}{dims} = {{")
    for i in range(0, len(vals), 14):
        out.append("    " + ", ".join(str(v) for v in vals[i:i + 14]) + ",")
    out.append("};")


huff = grab("static const int16_t tabs[]")
emit("int16_t", "zt_huff", f"[{len(huff)}]", huff)
emit("uint8_t", "zt_quad_a", "[28]", grab("static const uint8_t tab32[]"))
emit("uint8_t", "zt_quad_b", "[16]", grab("static const uint8_t tab33[]"))
emit("int16_t", "zt_huff_at", "[32]", grab("static const int16_t tabindex[2*16]"))
emit("uint8_t", "zt_linbits", "[32]", grab("static const uint8_t g_linbits[]"))
long_, short, mixed = (grab(f"static const uint8_t g_scf_{k}[8]")[n:] for k, n in (("long", 0), ("short", 0), ("mixed", 0)))
for vals, w in ((long_, 23), (short, 40), (mixed, 40)):          # her satır 576 çizgiyi kapsamalı
    assert len(vals) == 8 * w or w == 40, (len(vals), w)
# Sıfırla biten satırlar; eksik satırları C derleyicisi sıfırla tamamlıyordu
def rows(vals, w):
    res, row = [], []
    for v in vals:
        row.append(v)
        if v == 0:
            assert sum(row) == 576
            res += row + [0] * (w - len(row))
            row = []
    assert len(res) == 8 * w
    return res
emit("uint8_t", "zt_band_long", "[8 * 40]", rows(long_, 40))
emit("uint8_t", "zt_band_short", "[8 * 40]", rows(short, 40))
emit("uint8_t", "zt_band_mixed", "[8 * 40]", rows(mixed, 40))
emit("uint8_t", "zt_scf_parts", "[3 * 28]", grab("static const uint8_t g_scf_partitions[3][28]"))
emit("uint8_t", "zt_scf_mod", "[24]", grab("static const uint8_t g_mod[6*4]"))

# Sentez penceresi D[512], 1/65536 biriminde. minimp3 bunu katlanmış tutar: satır j = 1..15,
# sırayla D[j + 32k], D[j + 32(15-k)]. j = 0 ve 16 satırları standardın kendisinden.
win = grab("static const float g_win[]")
assert len(win) == 240
D = [None] * 512
for j in range(1, 16):
    for k in range(8):
        D[j + 32 * k], D[j + 32 * (15 - k)] = win[(j - 1) * 16 + 2 * k], win[(j - 1) * 16 + 2 * k + 1]
for i, v in enumerate((0, -29, 213, -459, 2037, -5153, 6574, -37489, 75038, 37489, 6574, 5153, 2037, 459, 213, 29)):
    D[32 * i] = v
for i, v in zip((16, 80, 144, 208, 272, 336, 400, 464), (-5, 146, -45, -9975, 64019, 9727, 1567, 104)):
    D[i] = v
flip = lambda i: -1 if (i // 64) & 1 else 1                       # alttaki süzgeç simetriktir
for i in range(1, 512):
    if D[i] is None:
        D[i] = D[512 - i] * flip(512 - i) * flip(i)
h = [D[i] * flip(i) for i in range(512)]
assert all(h[i] == h[512 - i] for i in range(1, 512))
assert max(abs(h[i - 1] - 2 * h[i] + h[i + 1]) for i in range(1, 511)) < 100       # pürüzsüz: işaretler doğru
emit("int32_t", "zt_window", "[512]", D)

Q = lambda v, q: round(v * (1 << q))
emit("int32_t", "zt_cos64", "[128]", [Q(math.cos(n * math.pi / 64), 28) for n in range(128)])
emit("int32_t", "zt_cos72", "[144]", [Q(math.cos(n * math.pi / 72), 28) for n in range(144)])
s36 = lambda i: math.sin(math.pi / 36 * (i + .5))
s12 = lambda i: math.sin(math.pi / 12 * (i + .5))
w = [s36(i) for i in range(36)]
w += [s36(i) if i < 18 else 1 if i < 24 else s12(i - 18) if i < 30 else 0 for i in range(36)]
w += [s12(i) if i < 12 else 0 for i in range(36)]
w += [0 if i < 6 else s12(i - 6) if i < 12 else 1 if i < 18 else s36(i) for i in range(36)]
emit("int32_t", "zt_imdct_win", "[4 * 36]", [Q(v, 30) for v in w])
ci = (-0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037)
emit("int32_t", "zt_alias_cs", "[8]", [Q(1 / math.sqrt(1 + c * c), 30) for c in ci])
emit("int32_t", "zt_alias_ca", "[8]", [Q(c / math.sqrt(1 + c * c), 30) for c in ci])
pan = [math.tan(p * math.pi / 12) if p < 6 else None for p in range(7)]
emit("int32_t", "zt_pan", "[14]", [Q(v, 30) for t in pan for v in ((1, 0) if t is None else (t / (1 + t), 1 / (1 + t)))])
emit("int32_t", "zt_root4", "[4]", [Q(2 ** (k / 4), 30) if k < 4 else 0 for k in range(4)])
emit("uint32_t", "zt_pow43", "[1028]", [Q(n ** (4 / 3), 17) for n in range(1028)])

# Yeniden örnekleme süzgeci: Kaiser pencereli sinc'in tek kanadı, Q15
ZERO, STEPS, BETA, CUT = 16, 128, 8.0, 0.945
def i0(x):
    t = s = 1.0
    k = 1
    while t > s * 1e-12:
        t *= (x / (2 * k)) ** 2
        s += t
        k += 1
    return s
def sinc(t):
    if t >= ZERO: return 0.0
    x = math.pi * CUT * t
    return CUT * (math.sin(x) / x if t else 1.0) * i0(BETA * math.sqrt(1 - (t / ZERO) ** 2)) / i0(BETA)
g = sinc(0) + 2 * sum(sinc(k) for k in range(1, ZERO))
out += ["", f"#define ZT_SINC_ZERO  {ZERO}", f"#define ZT_SINC_STEPS {STEPS}"]
emit("int16_t", "zt_sinc", "[ZT_SINC_ZERO * ZT_SINC_STEPS + 2]", [Q(sinc(i / STEPS) / g, 15) for i in range(ZERO * STEPS + 1)] + [0])
out += ["", "#endif /* ZS_TABLES_H */", ""]
open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "zs_tables.h"), "w").write("\n".join(out))
