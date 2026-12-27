#!/usr/bin/env python3
"""
ZeruX OS — çalışan gerçek bir ZeruX makinesini ağdan dener (telnet ve FTP).

Kullanım: test_uzak.py <adres>

Hesap adını ve parolasını sorar; parola ekranda görünmez, hiçbir dosyaya yazılmaz. Makinede yalnızca
"uzaktest.bin" dosyasını oluşturur ve siler. Sonuç ve donanım çıktıları (dmesg, lsusb, sound all ...)
logs/uzak-<tarih>.log dosyasındadır.
"""
import ftplib
import getpass
import io
import os
import re
import secrets
import sys
import time

import test_net
from test_net import Report, Telnet

NAME, SIZE = "uzaktest.bin", 1024 * 1024
HARDWARE = ("version", "lsblk", "lspci", "lsusb", "mount", "meminfo", "ps", "service", "ifconfig", "netstat", "who", "cat /live/netstats")
ADMIN = ("dmesg boot", "dmesg", "sound all")                              # sudo ister; ses çalarken alınır


def ask(t, *texts, timeout=10):
    """texts'ten biri (sistemin dili bilinmez) gelene kadar bekler"""
    end = time.monotonic() + timeout
    while time.monotonic() < end and not t.closed:
        if any(t.expect(x, 0.3) for x in texts):
            return True
    return False


def login(port, user, password):
    t = Telnet(port)
    if ask(t, "login: ", "kullanıcı: "):
        t.send(user + "\r\n")
        if ask(t, "password: ", "parola: "):
            t.send(password + "\r\n")
            t.prompt = f"{user}@zerux:/" + ("# " if user == "system" else "$ ")
            if t.expect(t.prompt):
                return t
    t.close()
    return None


def check_telnet(rep, port, user, password):
    t = login(port, user, password)
    if not rep.check(t, f"telnet: {user} giriyor", "ad ya da parola yanlis; yoneticiyken 'system' uzaktan giremez"):
        return
    rep.check(f"\n{user}\r\n" in t.command("whoami"), "telnet: whoami")
    ms = []
    for i in range(20):
        start = time.monotonic()
        if f"\nyanki{i}\r\n" not in t.command(f"echo yanki{i}"):
            break
        ms.append((time.monotonic() - start) * 1000)
    rep.check(len(ms) == 20, "telnet: 20 komut ust uste", f"{len(ms)} yanit")
    rep.line(f"       ortalama {sum(ms) / max(1, len(ms)):.0f} ms, en uzun {max(ms, default=0):.0f} ms")
    others = [login(port, user, password) for _ in range(2)]
    rep.check(all(others), "telnet: ayni anda uc oturum")
    for o in others:
        if o:
            o.close()
    if user != "system":
        out = t.command("cat /disk/fat0/cfg/login.cfg").split("\n", 1)[-1]
        rep.check(re.search(r"(?i)no permission|permission denied|izni yok|yetki", out), "yetki: sistem dosyasi okunamaz", repr(out))
    t.close()


def check_ftp(rep, port, user, password, factory=ftplib.FTP):
    """Yönetici girer ve dosya taşır; standart hesap reddedilir"""
    ftp = factory()
    ftp.connect(test_net.HOST, port, timeout=30)
    try:
        ftp.login(user, password)
    except ftplib.error_perm as e:
        rep.line(f"[ATLA] ftp: {user} giremedi: {e}")
        rep.line("       FTP yalnizca yonetici hesabini kabul eder; dosya aktarimi bu hesapla denenmedi")
        ftp.close()
        return False
    rep.check(True, f"ftp: {user} giriyor")
    data, back = secrets.token_bytes(SIZE), io.BytesIO()
    start = time.monotonic()
    ftp.storbinary(f"STOR {NAME}", io.BytesIO(data))
    middle = time.monotonic()
    ftp.retrbinary(f"RETR {NAME}", back.write)
    end = time.monotonic()
    rep.check(back.getvalue() == data, "ftp: 1 MB gidip bozulmadan dondu", f"{len(back.getvalue())} bayt")
    rep.line(f"       yukleme {SIZE / 1024 / (middle - start):.0f} KB/s, indirme {SIZE / 1024 / (end - middle):.0f} KB/s")
    rep.check(ftp.size(NAME) == SIZE and NAME in ftp.nlst(), "ftp: dosya listede, boyu dogru")
    ftp.quit()
    return True


def sudo(t, line, password, timeout=20):
    """Çıktı | "" (parola sorulmadı: yönetici değil)"""
    t.send(f"sudo {line}\r\n")
    if not ask(t, "password for ", "parolası: ", timeout=3):
        return ""
    t.send(password + "\r\n")
    return t.expect(t.prompt, timeout) or ""


def clean(rep, port, user, password):
    t = login(port, user, password)
    if t:
        if user == "system":
            t.command(f"rm /disk/fat0/{NAME}")
        else:
            sudo(t, f"rm /disk/fat0/{NAME}", password)
        rep.check(NAME not in t.command("ls /disk/fat0"), "temizlik: deneme dosyasi silindi")
        t.close()


def hardware(rep, port, user, password):
    t = login(port, user, password)
    if not t:
        return
    empty = []
    for line in HARDWARE:
        out = t.command(line, 20).split("\n", 1)[-1].replace("\r", "")
        rep.file.write(f"\n===== {line}\n{out}\n")
        if out.count("\n") < 1:
            empty.append(line)
    for line in ADMIN:
        if line == "sound all":
            t.send("play notify\r\n")                  # komut bitince istem gelir; döküm başka oturumdan alınır
            other = login(port, user, password)
            out = (other.command(line, 20) if user == "system" else sudo(other, line, password)) if other else ""
            if other:
                other.close()
            t.expect(t.prompt)
        else:
            out = t.command(line, 20) if user == "system" else sudo(t, line, password)
        rep.file.write(f"\n===== {line}\n{out.replace(chr(13), '')}\n")
        if out.count("\n") < 3:
            empty.append(line)
    rep.check(not empty, "donanim: ciktilar kaydedildi", f"bos: {empty} (dmesg ve sound all yonetici hesabi ister)")
    t.close()


def main():
    if len(sys.argv) != 2:
        sys.exit("kullanim: python3 tools/test_uzak.py <ZeruX adresi>")
    test_net.HOST = sys.argv[1]
    user = input("Hesap adi: ").strip()
    password = getpass.getpass("Parola: ")
    os.makedirs("logs", exist_ok=True)
    path = os.path.join("logs", time.strftime("uzak-%Y%m%d-%H%M%S.log"))
    rep = Report(path)
    for name, test in (("telnet", check_telnet), ("ftp", check_ftp)):
        try:
            if test(rep, {"telnet": 23, "ftp": 2121}[name], user, password) and name == "ftp":
                clean(rep, 23, user, password)
        except (OSError, EOFError, ftplib.Error) as e:
            rep.check(False, f"{name}: test yarida kaldi", f"{type(e).__name__}: {e}")
    try:
        hardware(rep, 23, user, password)
    except OSError as e:
        rep.check(False, "donanim: ciktilar alinamadi", str(e))
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} uzak test basarili === ({path})")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
