#!/usr/bin/env python3
"""
ZeruX OS — "make test" sonucunu özetler.

Kullanım: test_report.py <seri port logu> <QEMU çıkış kodu>

Kernel (kernel/tests/selftest.c) isa-debug-exit portuna v yazar, QEMU
(v << 1) | 1 koduyla kapanır: v = 16 başarılı, 17+n = n hata, 126 = panic.
Başarı için hem çıkış kodu hem de logdaki bitiş satırı aranır; böylece hiç
açılmayan bir sistem yanlışlıkla "geçti" sayılmaz.
"""
import sys

EXIT_PASS = (16 << 1) | 1
EXIT_PANIC = (126 << 1) | 1
EXIT_TIMEOUT = 124          # timeout(1)


def main():
    path, code = sys.argv[1], int(sys.argv[2])
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = [line.rstrip() for line in f]
    except OSError as e:
        lines = []
        print(f"[TEST] log okunamadi: {e}")

    passed = sum("[PASS]" in line for line in lines)
    failed = [i for i, line in enumerate(lines) if "[FAIL]" in line]
    finished = any("=== TEST BITTI:" in line for line in lines)

    for i in failed:
        print(lines[i])
        # Testin hemen altına yazdığı ayrıntı satırı
        if i + 1 < len(lines) and lines[i + 1].startswith("       "):
            print(lines[i + 1])

    print(f"[TEST] {passed} gecti, {len(failed)} kaldi  (tam cikti: {path})")

    if code == EXIT_PASS and finished and not failed:
        print("[TEST] BASARILI")
        return 0

    if code == EXIT_PANIC:
        print("[TEST] BASARISIZ: kernel panic")
        show_from = next((i for i, l in enumerate(lines) if "KERNEL PANIC" in l), len(lines) - 20)
    elif code == EXIT_TIMEOUT:
        print("[TEST] BASARISIZ: zaman asimi (sistem takildi). Son satirlar:")
        show_from = len(lines) - 20
    elif not finished:
        print(f"[TEST] BASARISIZ: testler tamamlanmadan QEMU kapandi (kod {code}). Son satirlar:")
        show_from = len(lines) - 20
    else:
        print("[TEST] BASARISIZ")
        return 1

    for line in lines[max(0, show_from):][:40]:
        print("  | " + line)
    return 1


if __name__ == "__main__":
    sys.exit(main())
