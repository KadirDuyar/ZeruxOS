#!/usr/bin/env python3
"""
ZeruX OS — "make test-xbridge": Linux penceresinin köprüsü (user_apps/linux/xbridge.c).

Kullanım: test_xbridge.py <xbridge.elf>

Köprü sıradan bir Linux programıdır: burada ZeruX'suz, bu bilgisayarın Xvfb'siyle sınanır. Karşısındaki X programı
bu dosyanın kendisidir ("pencere" argümanıyla, tkinter). Xvfb ya da tkinter yoksa test atlanır.
"""
import mmap
import os
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import time

KEY, KEY_UP, MOVE, BUTTON, WHEEL, RESIZE, CLOSE, SHOWN, SIZE, FRAME, TITLE, FULL, FAIL = *range(1, 9), *range(16, 21)
SHIFT, CTRL = 1, 2
MAX = 1280, 720
TEXT = "aA1!ığİŞü€/?é"


def window(log_path):
    import tkinter as tk
    root, log = tk.Tk(), open(log_path, "w", buffering=1, encoding="utf-8")
    root.title("Deneme ğüş")
    entry = tk.Entry(root)
    entry.place(x=10, y=10, width=400, height=40)
    entry.focus_force()
    entry.bind("<FocusIn>", lambda e: print("odak", file=log))
    entry.bind("<KeyRelease>", lambda e: print("metin", entry.get(), file=log))
    root.bind("<Button>", lambda e: print("dugme", e.num, e.x_root, e.y_root, e.state & 5, file=log))
    root.bind("<Control-k>", lambda e: print("ctrl-k", file=log))
    root.bind("<Configure>", lambda e: e.widget is root and print("boy", e.width, e.height, file=log))
    root.protocol("WM_DELETE_WINDOW", lambda: (print("kapan", file=log), root.destroy()))
    tk.Label(root, bg="#ff0000").place(x=100, y=100, width=50, height=50)
    root.mainloop()


class Bridge:
    def __init__(self, path, *program):
        self.fd = os.memfd_create("ekran")
        os.ftruncate(self.fd, MAX[0] * MAX[1] * 4)
        self.pixels = mmap.mmap(self.fd, MAX[0] * MAX[1] * 4)
        self.p = subprocess.Popen([path, *map(str, (self.fd, *MAX, 800, 600)), *program], stdin=subprocess.PIPE, stdout=subprocess.PIPE, pass_fds=[self.fd])
        self.size, self.title, self.fail, self.frames, self.ended = (0, 0), "", 0, 0, False

    def send(self, kind, a=0, b=0, c=0):
        self.p.stdin.write(struct.pack("<Iiii", kind, a, b, c))
        self.p.stdin.flush()

    def key(self, ch, code=None, mods=0):
        code = code if code is not None else ord(ch) if ord(ch) < 128 else 0
        self.send(KEY, code, ord(ch), mods)
        self.send(KEY_UP, code, ord(ch), mods)

    def run(self, until, timeout=15):
        """until() doğru olana kadar iletileri işler"""
        end, out = time.monotonic() + timeout, self.p.stdout.fileno()
        while not until() and not self.ended and time.monotonic() < end:
            if not select.select([out], [], [], 0.05)[0]:
                continue
            head = os.read(out, 16)
            if len(head) < 16:
                self.ended = True
                break
            kind, a, b, _ = struct.unpack("<Iiii", head)
            if kind == FRAME:
                self.frames += 1
                self.send(SHOWN)
            elif kind == SIZE:
                self.size = a, b
            elif kind == TITLE:
                self.title = os.read(out, a).decode()
            elif kind == FAIL:
                self.fail = a
        return until()

    def pixel(self, x, y):
        at = (y * self.size[0] + x) * 4
        return self.pixels[at:at + 3]


def main(path):
    try:
        import tkinter  # noqa: F401
    except ImportError:
        tkinter = None
    if not shutil.which("Xvfb") or not tkinter:
        print("[ATLA] test-xbridge: Xvfb ya da tkinter yok")
        return 0
    bad = 0

    def check(ok, what, detail=""):
        nonlocal bad
        bad += not ok
        print(f"[{'PASS' if ok else 'FAIL'}] kopru: {what}{'' if ok else '  ' + detail}", flush=True)

    with tempfile.TemporaryDirectory() as folder:
        log = os.path.join(folder, "pencere")
        seen = lambda text: os.path.exists(log) and text in open(log, encoding="utf-8").read()
        b = Bridge(path, sys.executable, os.path.abspath(__file__), "pencere", log)
        red = lambda: b.size[0] and b.pixel(120, 120) == b"\x00\x00\xff"
        check(b.run(lambda: red() and b.size == (800, 600)), "pencere ortak bellekte goruldu", str(b.size))
        check(b.run(lambda: b.title == "Deneme ğüş"), "baslik UTF-8 geldi", b.title)
        check(b.run(lambda: seen("odak")), "acilan pencere odagi aldi")
        for ch in TEXT:
            b.key(ch)
        check(b.run(lambda: seen("metin " + TEXT)), "ABD duzeninde olmayan harfler de yazilir", repr(open(log, encoding="utf-8").read()))
        b.key("\x0b", ord("k"), CTRL)
        check(b.run(lambda: seen("ctrl-k")), "Ctrl+harf")
        b.send(MOVE, 300, 200)
        b.send(BUTTON, 1, 1, SHIFT)
        b.send(BUTTON, 1, 0, SHIFT)
        b.send(WHEEL, -1)
        check(b.run(lambda: seen("dugme 1 300 200 1") and seen("dugme 5 300 200 0")), "fare: yer, dugme, Shift, tekerlek")
        sizes = (1000, 500), (700, 700), MAX
        for w, h in sizes:
            b.send(RESIZE, w, h)
            check(b.run(lambda: b.size == (w, h) and seen(f"boy {w} {h}") and red()), f"ekran {w}x{h} oldu, program uydu", str(b.size))
        b.send(CLOSE)
        check(b.run(lambda: seen("kapan") and b.ended) and b.p.wait(5) == 0, "kapanma istegi programa gitti, kopru de kapandi")

        b = Bridge(path, "/yok/program")
        check(b.run(lambda: b.fail == 3), "olmayan program bildirilir", str(b.fail))
        b.p.wait(5)
        b = Bridge(path, "sleep", "60")
        b.run(lambda: b.size == (800, 600))
        b.p.stdin.close()
        try:
            check(b.p.wait(12) == 0, "ZeruX tarafi kapaninca kopru ve program da kapanir")
        except subprocess.TimeoutExpired:
            b.p.kill()
            check(False, "ZeruX tarafi kapaninca kopru ve program da kapanir")
    print(f"=== SONUC: {'basarili' if not bad else str(bad) + ' hata'} ===")
    return bad != 0


if __name__ == "__main__":
    if sys.argv[1] == "pencere":
        window(sys.argv[2])
    else:
        sys.exit(main(os.path.abspath(sys.argv[1])))
