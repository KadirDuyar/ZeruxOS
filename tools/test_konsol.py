#!/usr/bin/env python3
"""
ZeruX OS — "make test-konsol": seri konsolun parolası (cfg/console.cfg).

Kullanım: test_konsol.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

Aynı disk iki kez açılır: ilkinde kilit açılır, ikincisinde makine kilitli başlar ve kilit kapatılır.
Üçüncü açılışta makine log yazarken sıfırlanır: diske inmemiş satırlar sonraki açılışta boot-1.log'a eklenmelidir.
Seri hattan geçen her bayt build/test-konsol.log dosyasındadır; parola orada hiç görünmemelidir.
"""
import os
import re
import socket
import subprocess
import sys
import time

from test_net import PASSWORD, Report, make_image

PROMPT = "zerux:/# "
ASK = "system password: "


class Console:
    def __init__(self, image, build, mem, log, extra=(), reset=False):
        path = os.path.join(build, "konsol.sock")
        if os.path.exists(path):
            os.unlink(path)
        self.qemu = subprocess.Popen([os.environ.get("ZERUX_QEMU", "qemu-system-i386"), "-drive", f"format=raw,file={image}", "-m", mem, "-smp", "2", *([] if reset else ["-no-reboot"]), "-display", "none",
                                      "-serial", f"unix:{path},server", *extra], stdin=subprocess.DEVNULL)
        self.sock = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                self.sock.connect(path)
                break
            except OSError:
                time.sleep(0.1)
        self.sock.settimeout(0.2)
        self.log, self.text, self.mark = log, "", 0

    def expect(self, needle, timeout=30):
        """Son gönderilenden sonra needle gelene kadarki metin, gelmezse None"""
        end = time.monotonic() + timeout
        while needle not in self.text[self.mark:]:
            if time.monotonic() > end:
                return None
            try:
                data = self.sock.recv(4096).decode(errors="replace")
            except socket.timeout:
                continue
            self.log.write(data)
            self.text += data
        return self.text[self.mark:]

    def send(self, line):
        self.mark = len(self.text)
        for c in line + "\r":                    # UART'ın 16 baytlık kuyruğu taşmasın
            self.sock.sendall(c.encode())
            time.sleep(0.02)

    def ask(self, line, needle, timeout=30):
        self.send(line)
        return self.expect(needle, timeout)

    def stop(self):
        self.qemu.kill()
        self.qemu.wait()
        self.sock.close()


def main():
    image, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    make_image(image, fat_lba, build, "desktop never /disk/fat0/bin/login.elf")
    rep = Report(os.path.join(build, "test-konsol-sonuc.log"))
    with open(os.path.join(build, "test-konsol.log"), "w", encoding="utf-8") as log:
        c = Console(image, build, mem, log)
        try:
            rep.check(c.expect(PROMPT, 60) and ASK not in c.text, "konsol: varsayilan kapali, parolasiz acilir")
            rep.check("console.password = yes" in (c.ask("config console.password yes", PROMPT) or ""), "konsol: kilit acildi")
            out = c.ask("version", ASK) or ""
            rep.check(out and "ZeruX OS" not in out, "konsol: sonraki komut calismadan parola istendi", repr(out))
            rep.check("Wrong password" in (c.ask("yanlisparola", ASK) or ""), "konsol: yanlis parola reddedildi")
            rep.check(c.ask(PASSWORD, PROMPT), "konsol: dogru parola acti")
            rep.check(re.search(r"^system\s*$", c.ask("whoami", PROMPT) or "", re.M), "konsol: acilinca komutlar calisiyor")
            rep.check(c.ask("lock", ASK) and c.ask(PASSWORD, PROMPT), "konsol: lock yeniden kilitler")
            time.sleep(3)                        # geciktirilmiş yazma saniyede bir iner
            rep.check(PASSWORD not in c.text and "yanlisparola" not in c.text, "konsol: parola seri hatta gorunmedi")
            rep.check("password: " + "*" * len(PASSWORD) in c.text and "\x1b[" not in c.text, "konsol: yazilan parola yildiz olarak gorunuyor")
        finally:
            c.stop()
        c = Console(image, build, mem, log)
        try:
            rep.check(c.expect(ASK, 60) and PROMPT not in c.text, "konsol: yeniden acilista kilitli")
            rep.check(c.ask(PASSWORD, PROMPT) and "= no" in (c.ask("config console.password no", PROMPT) or "") and
                      re.search(r"^system\s*$", c.ask("whoami", PROMPT) or "", re.M), "konsol: kilit kapatildi")
            time.sleep(4)                        # bu açılışın logu da diske insin
        finally:
            c.stop()
        monitor = os.path.join(build, "konsol-monitor.sock")
        if os.path.exists(monitor):
            os.unlink(monitor)
        c = Console(image, build, mem, log, ("-monitor", f"unix:{monitor},server,nowait"), reset=True)
        try:
            c.expect(PROMPT, 60)
            with socket.socket(socket.AF_UNIX) as m:
                m.connect(monitor)
                for letter in "yarim-kalan-satir-" * 3:      # yankısı loga girer; son harfler diske inmeden sıfırlanır
                    c.sock.sendall(letter.encode())
                    time.sleep(0.02)
                m.sendall(b"system_reset\n")
                time.sleep(0.5)
            c.mark = len(c.text)
            rep.check(c.expect(PROMPT, 60), "log: sifirlamadan sonra yeniden acildi")
            time.sleep(6)
        finally:
            c.stop()
        from test_testall import read_file       # o da buradaki Console'u kullanır
        now, old = (read_file(image, fat_lba, f"var/log/{name}.log") or "" for name in ("boot", "boot-1"))
        rep.check(old.startswith("=== ZeruX") and re.search(r"kept in RAM ===\n.*-satir-", old, re.S) and "\0" not in old, "log: yarim kalan oturumun son satirlari boot-1.log'a eklendi", repr(old[-300:]))
        rep.check(now.startswith("=== ZeruX") and "did not shut down" in now and "kernel" in now, "log: yeni acilisin kendi dosyasi var", repr(now[:300]))
        rep.check(read_file(image, fat_lba, "var/log/boot-3.log"), "log: onceki acilislarin dosyalari duruyor")
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} konsol testi basarili ===")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
