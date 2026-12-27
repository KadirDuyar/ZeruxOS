#!/usr/bin/env python3
"""Arayüz metinlerini denetler (mkfat32.py her imajda çağırır; elle: python3 tools/check_lang.py).

Hata sayılanlar: tr()/TR_N() metninin çevirisi yok, çeviri artık kullanılmıyor, % biçimleri uymuyor,
kaynakta çevrilmeden kalmış Türkçe harfli metin var (kendini sınama iletileri dışında)."""
import glob
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "user_apps")
TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\])+\'', re.S)
CALL = re.compile(r'\b(?:tr|TR_N)\(\s*$')
SPEC = re.compile(r"%(?:%|[^a-zA-Z%]*([a-zA-Z]))")
TESTS = ("abitest", "guitest", "sectest", "stress", "systest", "testapp", "zuidemo")


def specs(text):
    return [m[1] for m in SPEC.finditer(text) if m[1]]


def source_keys():
    keys, bad = {}, []
    for path in sorted(glob.glob(os.path.join(ROOT, "**", "*.c"), recursive=True)):
        if os.path.basename(path)[:-2] in TESTS:
            continue
        text = open(path, encoding="utf-8-sig").read()
        name, tokens = os.path.relpath(path, ROOT), [m for m in TOKEN.finditer(text)]
        end, key = -1, None
        for m in tokens:
            if m[0][0] != '"':
                continue
            where = f"{name}:{text.count(chr(10), 0, m.start()) + 1}"
            if key is not None and not text[end:m.start()].strip():      # "a" "b": tek metin
                key += m[0][1:-1]
                keys[key] = keys.pop(key[:len(key) - len(m[0]) + 2])
            elif CALL.search(text, max(0, m.start() - 40), m.start()):
                key = m[0][1:-1]
                keys.setdefault(key, where)
            else:
                key = None
                begin = max(text.rfind(c, 0, m.start()) for c in ";{}")
                if re.search("[ığüşöçİĞÜŞÖÇ]", m[0]) and "app_check" not in text[begin:m.start()] and "lang-ok" not in text[m.end():text.find("\n", m.end())]:
                    bad.append(f"{where}: cevrilmemis metin {m[0]}")
            end = m.end()
    return keys, bad


def check():
    keys, bad = source_keys()
    for path in sorted(glob.glob(os.path.join(ROOT, "lang", "*.txt"))):
        name, table = os.path.basename(path), {}
        for n, line in enumerate(open(path, encoding="utf-8").read().split("\n"), 1):
            if not line or line[0] == "#":
                continue
            en, tab, value = line.partition("\t")
            if not tab or not value or en in table:
                bad.append(f"{name}:{n}: bozuk ya da yinelenen satir")
            elif specs(en) != specs(value):
                bad.append(f"{name}:{n}: % bicimleri ayni degil: {en}")
            table[en] = value
        bad += [f"{name}: cevirisi yok ({where}): {k}" for k, where in keys.items() if k not in table]
        bad += [f"{name}: artik kullanilmiyor: {k}" for k in table if k not in keys]
        if len(table) > 2000:
            bad.append(f"{name}: cok fazla satir (lang.c SLOTS)")
    return bad


if __name__ == "__main__":
    problems = check()
    print("\n".join(problems) or "dil denetimi: tamam")
    sys.exit(bool(problems))
