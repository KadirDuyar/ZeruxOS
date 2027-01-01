#!/usr/bin/env python3
"""
ZeruX OS — "make test-ekran": panik ekranı, klavye ışıkları, fare tekerleği, ekran görüntüsü.

Kullanım: test_ekran.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

Dört makine açılır (ikişer ikişer). Panik bilerek yaptırılır (boot.cfg: inject=13); ışık komutları USB
klavyenin pcap kaydından ve QEMU'nun PS/2 izinden, ekran "screendump" çıktısından okunur.
"""
import os
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import zlib

from test_net import PASSWORD, Report, Telnet, free_port, make_image, wait_boot
from test_usb import read_fat

SERVICES = "telnetd always /disk/fat0/bin/telnetd.elf 23"
LOCK = threading.Lock()                          # make_image ortam değişkenlerini okur


class Machine:
    def __init__(self, name, base, fat_lba, build, mem, extra, **env):
        self.name, self.build, self.port = name, build, free_port()
        self.fat = fat_lba * 512
        self.image, self.serial = f"{base}.{name}", os.path.join(build, f"test-ekran-{name}.log")
        shutil.copy(base, self.image)
        with LOCK:
            os.environ.update(env)
            make_image(self.image, fat_lba, build, SERVICES)
            for key in env:
                del os.environ[key]
        sock = os.path.join(build, f"ekran-{name}.sock")
        for path in (sock, self.serial):
            if os.path.exists(path):
                os.unlink(path)
        self.err = open(os.path.join(build, f"test-ekran-{name}.iz"), "w+", encoding="utf-8", errors="replace")
        self.qemu = subprocess.Popen(
            [os.environ.get("ZERUX_QEMU", "qemu-system-i386"), "-drive", f"format=raw,file={self.image}", "-m", mem, "-smp", "2", "-no-reboot", "-display", "none",
             "-device", "VGA,vgamem_mb=16,xres=1024,yres=768", "-serial", f"file:{self.serial}", "-monitor", f"unix:{sock},server,nowait",
             "-netdev", f"user,id=n1,hostfwd=tcp:127.0.0.1:{self.port}-:23", "-device", "rtl8139,netdev=n1", *extra],
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=self.err)
        self.mon = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                self.mon.connect(sock)
                break
            except OSError:
                time.sleep(0.1)
        self.mon.settimeout(3)
        self.ask("")

    def ask(self, command):
        """Monitör komutunun çıktısı"""
        if command:
            self.mon.sendall((command + "\n").encode())
        out = ""
        while not out.endswith("(qemu) "):
            out += self.mon.recv(65536).decode(errors="replace")
        return out

    def log(self):
        return open(self.serial, encoding="utf-8", errors="replace").read()

    def wait_log(self, text, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end and self.qemu.poll() is None:
            if text in self.log():
                return True
            time.sleep(0.2)
        return text in self.log()

    def screen(self):
        """(en, boy, RGB baytları)"""
        path = os.path.join(self.build, f"test-ekran-{self.name}.ppm")
        self.ask(f"screendump {path}")
        data = open(path, "rb").read()
        _, size, _, pixels = data.split(b"\n", 3)
        w, h = map(int, size.split())
        return w, h, pixels

    def settled(self, before=None, timeout=6):
        """Ekran before'dan farklı ve durgun olunca görüntüsü; değişmezse None"""
        end, last = time.monotonic() + timeout, None
        while time.monotonic() < end:
            now = self.window()
            if now == last and now != before:
                return now
            last = now
            time.sleep(0.4)
        return None

    def window(self):
        """Görev çubuğu (saat) ve fare imlecinin gezdiği alan dışında kalan ekran"""
        w, h, p = self.screen()
        return p[w * 3 * 40:w * 3 * (h - 100)]

    def stop(self):
        if self.qemu.poll() is None:
            self.qemu.kill()
        self.qemu.wait()
        self.mon.close()
        self.err.close()
        os.unlink(self.image)


def led_reports(pcap):
    """USB klavyeye giden SET_REPORT(ışık) baytları, sırasıyla"""
    data, at, out = open(pcap, "rb").read(), 24, []
    while at + 16 <= len(data):
        n = struct.unpack_from("<I", data, at + 8)[0]
        rec = data[at + 16:at + 16 + n]
        at += 16 + n
        if len(rec) > 64 and rec[8:9] == b"S" and rec[40:48] == bytes([0x21, 9, 0, 2, 0, 0, 1, 0]):
            out.append(rec[64])
    return out


def blinks(seen):
    """Üç ışık birlikte en az üç kez yandı ve söndü"""
    return sum(a == 7 and b == 0 for a, b in zip(seen, seen[1:])) >= 3


def black_screen(pixels):
    return pixels.count(b"\0\0\0") > len(pixels) // 3 * 0.9 and pixels[:3] == b"\0\0\0" and b"\xff\xff\xff" in pixels


def test_panic(rep, m, pcap, shots):
    n = m.name
    if not rep.check(m.wait_log("System halted.", 90), f"{n}: kernel panic oldu", m.log()[-300:]):
        return
    time.sleep(2.5)
    w, h, shots[n] = m.screen()
    rep.check(black_screen(shots[n]), f"{n}: siyah ekran ve yazi")
    if n == "panik-tr":                          # boot.cfg: panic_reboot=9
        try:
            m.qemu.wait(25)
        except subprocess.TimeoutExpired:
            pass
        rep.check(m.qemu.poll() is not None, f"{n}: panic_reboot suresi dolunca yeniden baslatir")
    else:
        time.sleep(4)
        rep.check(m.qemu.poll() is None, f"{n}: panic_reboot yoksa bekler")
        m.err.seek(0)
        trace = [l for l in m.err.read().splitlines() if "ps2_set_ledstate" in l]
        rep.check(blinks([int(l.split()[-1], 0) for l in trace]), f"{n}: PS/2 klavyenin uc isigi yanip soner", repr(trace[-4:]))
    m.qemu.kill()
    m.qemu.wait()
    seen = led_reports(pcap)
    rep.check(blinks(seen), f"{n}: USB klavyenin uc isigi yanip soner", repr(seen))
    rep.check(m.log().count("*** KERNEL PANIC") == 1, f"{n}: tek rapor")


def png_pixels(data):
    """(en, boy, RGB baytları): ZeruX'un yazdığı 8 bit RGB PNG. Yapısı ya da CRC'si bozuksa ValueError"""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("imza")
    at, packed, size = 8, b"", None
    while at < len(data):
        n, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + n]
        if struct.unpack_from(">I", data, at + 8 + n)[0] != zlib.crc32(kind + body):
            raise ValueError(f"CRC {kind}")
        if kind == b"IHDR":
            size = struct.unpack(">II", body[:8])
        packed += body if kind == b"IDAT" else b""
        at += 12 + n
    raw, (w, h) = zlib.decompress(packed), size
    out, up = bytearray(), bytearray(w * 3)
    for y in range(h):
        kind, row = raw[y * (w * 3 + 1)], bytearray(raw[y * (w * 3 + 1) + 1:(y + 1) * (w * 3 + 1)])
        for i in range(w * 3):
            row[i] = (row[i] + (up[i] if kind == 2 else row[i - 3] if i > 2 else 0)) & 255
        out += row
        up = row
    return w, h, bytes(out)


def test_shot(rep, m):
    """PrtSc: dosya diskten okunur, QEMU'nun gördüğü ekranla karşılaştırılır"""
    n, shots = m.name, []
    t = Telnet(m.port)                                                   # ilk oturum açık terminal programını bekliyor
    if not rep.check(t.login(PASSWORD), f"{n}: ikinci oturum"):
        return
    pictures = "/disk/fat0/users/system/pictures"
    for i, key in enumerate(("print", "alt-print")):
        w, h, screen = m.screen()
        m.ask(f"sendkey {key}")
        names = []
        for _ in range(40):
            time.sleep(0.5)
            names = [x for x in t.command(f"ls {pictures}").replace("\r", " ").replace("\n", " ").split() if x.startswith("screenshot-")]
            if len(names) > i:
                break
        if not rep.check(len(names) == i + 1, f"{n}: {key} dosya olusturdu", str(names)):
            return
        time.sleep(2.5)                                                  # yazma bitsin
        new = [x for x in names if x not in shots][0]
        shots.append(new)
        t.command(f"cp {pictures}/{new} /disk/fat0/shot{i}.png", 30)
        time.sleep(2.5)
        try:
            pw, ph, pixels = png_pixels(read_fat(m.image, m.fat, f"shot{i}.png") or b"")
        except (ValueError, struct.error, zlib.error) as e:
            rep.check(False, f"{n}: {key} PNG saglam", repr(e))
            return
        if i == 0:
            same = sum(a == b for a, b in zip(pixels[::7], screen[::7])) / max(1, len(screen[::7]))
            rep.check((pw, ph) == (w, h) and same > 0.98, f"{n}: PNG ekranla ayni", f"{pw}x{ph}, %{same * 100:.1f}")
        else:
            row = pixels[:pw * 3]
            rep.check(pw < w and ph < h and screen.find(row[30:-30]) >= 0, f"{n}: Alt+PrtSc yalnizca ondeki pencere", f"{pw}x{ph}")
    time.sleep(6)                                                        # "kaydedildi" bildirimi kapansın
    t.close()


def test_boot_cursor(rep, m):
    """Masaüstü gelene kadar imleç görünmemeli: siyah "booting..." ekranında yazıdan başka şey olmaz"""
    seen = bad = 0
    m.ask("cont")                                                        # makine duruk başladı: ilk kareler kaçmasın
    end = time.monotonic() + 60
    while time.monotonic() < end and "ready in" not in m.log():
        w, h, p = m.screen()
        if w == 1024 and any(p[w * 3 * 20:w * 3 * 36]) and not any(p[w * 3 * (h - 40):]):
            seen += 1
            bad += any(p[w * 3 * 40:])
        time.sleep(0.01)
    rep.check(seen and not bad, f"{m.name}: acilis resminden once fare imleci yok", f"{seen} kare, {bad} hatali")


def test_goodbye(rep, m):
    """Önce yalnızca ekran (arkasından kapatma gelmezse masaüstü döner), sonra gerçekten kapatma"""
    n, before, t = m.name, m.settled(), Telnet(m.port)                   # ilk oturum terminal programını bekliyor
    if not rep.check(t.login(PASSWORD), f"{n}: kapatma icin oturum"):
        return
    t.send("shutdown screen\r\n")
    time.sleep(1)
    rep.check(black_screen(m.screen()[2]), f"{n}: kapaniyor yazisi hemen cikar")
    time.sleep(17)
    rep.check(m.settled() == before, f"{n}: kapatma gelmezse masaustu geri gelir")
    t.send("editor\r\n")                                                  # kaydedilmemiş belge kapanmayı durdurmalı
    rep.check(m.settled(before, 10), f"{n}: duzenleyici acildi")
    for key in "abc":
        m.ask(f"sendkey {key}")
        time.sleep(0.15)
    for _ in range(4):
        m.ask("mouse_move 500 -500")                                     # sağ üst köşe: kapatma düğmesi
        time.sleep(0.06)

    def click():
        for down in (1, 0):
            m.ask(f"mouse_button {down}")
            time.sleep(0.2)

    click()
    click()
    time.sleep(3)
    rep.check(m.qemu.poll() is None and not black_screen(m.screen()[2]), f"{n}: kaydedilmemis belge varken kapanmaz")
    click()
    try:
        m.qemu.wait(20)
    except subprocess.TimeoutExpired:
        pass
    rep.check(m.qemu.poll() is not None, f"{n}: ucuncu tik yine de kapatir")


def test_wheel(rep, m):
    n = m.name
    if n == "fare-ps2":
        test_boot_cursor(rep, m)
    if not rep.check(wait_boot(m.port, m.qemu), f"{n}: acilis", f"bkz. {m.serial}"):
        return
    if n == "fare-usb":
        rep.check(m.wait_log("mouse ready (wheel)", 10), f"{n}: tekerlek rapor tanimindan bulundu")
        mice = [l for l in m.ask("info mice").splitlines() if "HID Mouse" in l]
        m.ask("mouse_set " + mice[0].split("#")[1].split(":")[0])
    t = Telnet(m.port)
    rep.check(t.login(PASSWORD), f"{n}: oturum")
    first = m.settled()
    t.send("terminal\r\n")
    if not rep.check(m.settled(first, 10), f"{n}: terminal acildi"):
        return
    for key in ("h", "e", "l", "p", "ret"):
        m.ask(f"sendkey {key}")
        time.sleep(0.15)
    time.sleep(1.5)
    for step in ("-400 -400",) * 4 + ("90 80",) * 4:                     # imleç terminalin ortasında
        m.ask(f"mouse_move {step}")
        time.sleep(0.06)
    bottom = m.settled()
    m.ask("mouse_move 0 0 1")
    up = m.settled(bottom)
    rep.check(up, f"{n}: tekerlek yukari: terminal gecmise kayar")
    m.ask("mouse_move 0 0 -1")
    rep.check(m.settled(up) == bottom, f"{n}: tekerlek asagi: ayni yere doner")
    m.ask("mouse_move 0 0 1")
    m.settled(bottom)
    m.ask("mouse_move 8 0")
    time.sleep(0.5)
    m.ask("mouse_move -8 0")
    rep.check(m.settled(bottom) == up, f"{n}: hareketten sonra paket sirasi kaymadi")
    test_shot(rep, m)
    if n == "fare-ps2":
        test_goodbye(rep, m)
    t.close()


def main():
    base, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rep, shots = Report(os.path.join(build, "test-ekran-sonuc.log")), {}
    pcap = {n: os.path.join(build, f"test-ekran-{n}.pcap") for n in ("panik-en", "panik-tr")}
    plans = [
        [("panik-en", ["-trace", "ps2_set_ledstate", "-device", "piix3-usb-uhci,id=u", "-device", f"usb-kbd,bus=u.0,pcap={pcap['panik-en']}"],
          {"ZERUX_BOOT_CFG": "inject=13"}),
         ("panik-tr", ["-device", "usb-ehci,id=u", "-device", f"usb-kbd,bus=u.0,usb_version=2,pcap={pcap['panik-tr']}"],
          {"ZERUX_BOOT_CFG": "inject=13;panic_reboot=9", "ZERUX_LANG": "tr"})],
        [("fare-ps2", ["-S"], {}), ("fare-usb", ["-device", "piix3-usb-uhci,id=u", "-device", "usb-mouse,bus=u.0"], {})],
    ]
    for plan in plans:
        machines = [Machine(name, base, fat_lba, build, mem, extra, **env) for name, extra, env in plan]

        def run(m):
            try:
                if m.name in pcap:
                    test_panic(rep, m, pcap[m.name], shots)
                else:
                    test_wheel(rep, m)
                    rep.check(not any(x in m.log() for x in ("KERNEL PANIC", "kernel oops", "process fault")), f"{m.name}: panic, oops veya cokme yok")
            except Exception as e:                                       # noqa: BLE001 — öteki makinenin sonucu kaybolmasın
                rep.check(False, f"{m.name}: test yarida kaldi", repr(e))

        threads = [threading.Thread(target=run, args=(m,)) for m in machines]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        for m in machines:
            m.stop()
    rep.check(len(shots) == 2 and shots["panik-en"] != shots["panik-tr"], "panik: ekran sistemin dilinde")
    os.unlink(base)
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} ekran testi basarili ===")
    sys.exit(1 if rep.failed else 0)


if __name__ == "__main__":
    main()
