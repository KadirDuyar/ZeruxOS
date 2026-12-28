#!/usr/bin/env python3
"""
ZeruX OS — QEMU'yu çalıştırır ve her çalıştırmanın loglarını ayrı bir klasöre toplar.

Kullanım: run_logged.py <log klasörü> <qemu komutu...>
          run_logged.py --ozet <oturum klasörü>      (özeti yeniden çıkarır)

  logs/2026-12-27_143501/
    zerux.log    kernel'in bütün çıktısı, debug satırları dahil (port 0xE9)
    qemu.log     QEMU'nun gördüğü CPU sıfırlamaları ve hatalı aygıt erişimleri
    hatalar.log  ikisinden çıkarılan özet; adresler fonksiyon adına çevrilmiş
  logs/son       en son oturuma kısayol

Dosyalar sistem çalışırken yazılır: başka bir terminalde
    tail -f logs/son/zerux.log
"""
import os
import re
import signal
import subprocess
import sys
import time

ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
LEVEL = re.compile(r"\[ *\d+\.\d{3}\] ([EW]) ")
FAULT = re.compile(r"\*\*\* (KERNEL PANIC|kernel oops|process fault):")
TASK = re.compile(r"task\s*: pid=\d+ '([^']*)' \((user|kernel)")
ADDR = re.compile(r"0x[0-9a-f]{8,16}")
FAULT_MAX_LINES = 18


def symbol(elf, addr):
    """Adresi fonksiyon adına çevirir; bilinmiyorsa boş."""
    if not os.path.exists(elf):
        return ""
    try:
        out = subprocess.run(["addr2line", "-f", "-e", elf, addr],
                             capture_output=True, text=True, timeout=10).stdout.split("\n")[0]
    except (OSError, subprocess.TimeoutExpired):
        return ""
    return "" if out in ("", "??") else out


def analyze(text, qemu_text="", resolve=symbol):
    """(özet satırları, sayılar) döndürür."""
    lines = [ANSI.sub("", l).rstrip("\r") for l in text.split("\n")]
    count = {"panic": 0, "oops": 0, "cokme": 0, "hata": 0, "uyari": 0, "test": 0}
    kinds = {"KERNEL PANIC": "panic", "kernel oops": "oops", "process fault": "cokme"}
    faults, messages = [], {}

    i = 0
    while i < len(lines):
        line = lines[i]
        fault = FAULT.search(line)
        if fault:
            count[kinds[fault.group(1)]] += 1
            block = [line]
            while len(block) < FAULT_MAX_LINES and i + 1 < len(lines) and lines[i + 1].startswith("  "):
                i += 1
                block.append(lines[i])
            task = next((m for m in map(TASK.search, block) if m), None)
            elf = "build/kernel.elf"
            if task and task.group(2) == "user" and fault.group(1) == "process fault":
                elf = f"user_apps/bin/{os.path.splitext(task.group(1))[0].lower()}.elf"
            for row in block:
                faults.append(row)
                if re.match(r"\s+(ip|stack)\s*:", row):
                    names = [(a, resolve(elf, a)) for a in ADDR.findall(row)]
                    faults += [f"             {a} = {n}" for a, n in names if n]
            faults.append("")
        else:
            level = LEVEL.search(line)
            key = None
            if level:
                key = "hata" if level.group(1) == "E" else "uyari"
            elif "[FAIL]" in line:
                key = "test"
            if key:
                count[key] += 1
                # Aynı mesaj tekrarlanıyorsa ilkini göster, kaç kez geldiğini yaz
                same = re.sub(r"^.*?\[ *\d+\.\d{3}\] ", "", line)
                messages.setdefault(same, [line, 0])[1] += 1
        i += 1

    triple = qemu_text.count("Triple fault")
    out = [f"kernel panic: {count['panic']}, oops: {count['oops']}, cokme (program): {count['cokme']}, "
           f"hata: {count['hata']}, uyari: {count['uyari']}, basarisiz test: {count['test']}, "
           f"triple fault: {triple}"]
    if triple:
        out.append("Triple fault: CPU rapor yazamadan sifirlandi. Ayrinti: qemu.log")
    if not text.strip():
        out.append("zerux.log bos: kernel hic baslamadi (veya eski bir imaj calisti).")
    if faults:
        out += ["", "== Cokme raporlari ==", ""] + faults
    if messages:
        out += ["", "== Hata ve uyarilar =="]
        out += [first + (f"   (x{n})" if n > 1 else "") for first, n in messages.values()]
    count["triple"] = triple
    return out, count


def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def summarize(folder):
    out, _ = analyze(read(os.path.join(folder, "zerux.log")), read(os.path.join(folder, "qemu.log")))
    with open(os.path.join(folder, "hatalar.log"), "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")
    print(f"\n[LOG] {out[0]}")
    print(f"[LOG] klasor: {folder}")


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    if sys.argv[1] == "--ozet":
        summarize(sys.argv[2])
        return 0

    root, cmd = sys.argv[1], sys.argv[2:]
    name = time.strftime("%Y-%m-%d_%H%M%S")
    folder = os.path.join(root, name)
    os.makedirs(folder, exist_ok=True)
    last = os.path.join(root, "son")
    try:
        if os.path.islink(last):
            os.unlink(last)
        os.symlink(name, last)
    except OSError:
        pass                    # paylaşılan klasörler sembolik bağ desteklemeyebilir

    cmd += ["-debugcon", "file:" + os.path.join(folder, "zerux.log"),
            "-d", "cpu_reset,guest_errors", "-D", os.path.join(folder, "qemu.log")]
    # Ctrl+C QEMU'yu kapatır; bu program özeti yazmak için ayakta kalır
    signal.signal(signal.SIGINT, lambda *_: None)
    code = 1
    try:
        code = subprocess.call(cmd)
    except FileNotFoundError:
        print(f"[LOG] bulunamadi: {cmd[0]}")
    summarize(folder)
    return code


if __name__ == "__main__":
    sys.exit(main())
