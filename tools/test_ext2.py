#!/usr/bin/env python3
"""
ZeruX OS — "make test-ext2": Linux bölümü (/linux), bu bilgisayarın ext2 araçlarıyla denetlenir.

Kullanım: test_ext2.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek> [blok|disk|bozuk|linux]

Makineler (aynı anda en çok üç tane; satır araları bölümleri ayırır):
  blok1k    1 KB blok; burada hazırlanan klasör ZeruX'ta okunur, ZeruX'un yazdığı burada okunur, 70 MB dosya
  blok4k    aynısı 4 KB blokla
  kesme     yazarken elektrik kesilir (QEMU öldürülür): kapatılmış dosyalar e2fsck'ten sonra tam olmalı

  usb       sistem belleği çekilip geri takılır
  yabanci   ikinci bölüm ext4, yanında ext2 bölümlü başka disk: ikisi de bağlanmaz, tek bayt yazılmaz
  salt      tanınmayan ro_compat özelliği: okunur, yazılmaz

  bozuk     rastgele bozulmuş bölüm: kernel ayakta kalmalı

  linux     yazılabilir bölümde linuxtest (yalnızca 64-bit): "make test"te Linux bölümü olmadığından klasör, bağ ve kilit denemeleri orada atlanır
"""
import hashlib
import http.server
import os
import random
import re
import shutil
import subprocess
import sys
import threading
import time

from mklinux import add_partition, make_ext2
from test_net import HERE, PASSWORD, Report, Telnet, make_image, wait_boot
from test_usb import DATA, DataHandler, Machine, digest, read_fat

os.environ["PATH"] += ":/sbin:/usr/sbin"
BIG = os.urandom(1 << 20) * 70               # 1 KB blokta üç katlı dolaylı bloğa ulaşır (66 MB)
MANY = 400
LINUXTEST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../user_apps/bin/linuxtest.elf")


def make_tree(root):
    """ZeruX'ta okunacak klasör"""
    os.makedirs(os.path.join(root, "derin/a/b/c"))
    os.makedirs(os.path.join(root, "cok"))

    def put(name, data):
        with open(os.path.join(root, name), "wb") as f:
            f.write(data)
    put("kucuk.txt", b"kucuk-icerik\n")
    put("Harf.txt", b"buyuk-harf\n")
    put("harf.txt", b"kucuk-harf\n")
    put("derin/a/b/c/son.txt", b"derindeki\n")
    put("veri.bin", DATA)
    for i in range(MANY):
        put(f"cok/dosya-{i:03d}", b"%d\n" % i)
    os.symlink("kucuk.txt", os.path.join(root, "bag"))
    os.symlink("/derin/" + "./" * 40 + "a/b/c/son.txt", os.path.join(root, "uzunbag"))
    os.symlink("derin/a", os.path.join(root, "klasorbag"))
    os.link(os.path.join(root, "kucuk.txt"), os.path.join(root, "es"))


class Linux:
    """İmajın Linux bölümü, bu bilgisayarın araçlarıyla"""

    def __init__(self, image, size_mb, root=None, *options):
        self.image, self.size = image, size_mb << 20
        self.offset = add_partition(image, size_mb)
        make_ext2(image, self.offset, size_mb, root, *options)
        self.target = f"{image}?offset={self.offset}"

    def fsck(self, mode="-fn"):
        r = subprocess.run(["e2fsck", mode, self.target], capture_output=True, text=True, errors="replace")
        return r.returncode, r.stdout + r.stderr

    def debugfs(self, command):
        return subprocess.run(["debugfs", "-R", command, self.target], capture_output=True).stdout

    def read(self, name):
        return self.debugfs(f"cat {name}")

    def clean(self):
        return b"Filesystem state:         clean\n" in self.debugfs("stats")

    def digest(self):
        with open(self.image, "rb") as f:
            f.seek(self.offset)
            return hashlib.sha256(f.read(self.size)).hexdigest()


def console(m, line):
    """Kernel konsolunda (seri kapı) bir komut: bağ kuran ve taşıyan kullanıcı programı yok"""
    before = len(m.log())
    m.uart.sendall(line.encode() + b"\r")
    time.sleep(1.5)
    return m.log()[before:]


def power_off(m, t):
    t.send("shutdown\r\n")
    for _ in range(300):
        if m.qemu.poll() is not None:
            return True
        time.sleep(0.1)
    return False


def check_fsck(rep, m, disk, what):
    code, text = disk.fsck()
    rep.check(code == 0, f"{m.name}: {what}", text[-1500:])


def test_both(rep, m, disk, url, big):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), f"{m.name}: telnet girisi"):
        return
    rep.check(re.search(r"/linux +\d+ MB ext2 ", t.command("mount")), f"{m.name}: /linux baglandi", t.command("mount"))
    rep.check("kucuk-icerik" in t.command("cat /linux/kucuk.txt") and "derindeki" in t.command("cat /linux/derin/a/b/c/son.txt"), f"{m.name}: Linux'un yazdigi dosyalar okundu")
    rep.check("buyuk-harf" in t.command("cat /linux/Harf.txt") and "kucuk-harf" in t.command("cat /linux/harf.txt"), f"{m.name}: harf buyuklugu ayirt edildi")
    rep.check("kucuk-icerik" in t.command("cat /linux/bag") and "derindeki" in t.command("cat /linux/uzunbag") and
              "derindeki" in t.command("cat /linux/klasorbag/b/c/son.txt"), f"{m.name}: Linux'un sembolik baglari izlendi")
    out = t.command("ls /linux/cok", 60)
    rep.check(len(set(re.findall(r"dosya-\d{3}", out))) == MANY, f"{m.name}: {MANY} dosyali klasor listelendi", f"{len(set(re.findall(r'dosya-[0-9]{3}', out)))}")
    t.command("cp /linux/veri.bin /disk/fat0/okunan.bin", 120)
    out = t.command(f"wget {url} /linux/yazilan.bin", 120)
    rep.check("bytes" in out, f"{m.name}: 3 MB indirildi", repr(out[-200:]))
    t.command("mkdir /linux/yeni")
    t.command("mkdir /linux/yeni/alt")
    t.command("cp /linux/yazilan.bin /linux/yeni/alt/kopya.bin", 120)
    t.command("cp /linux/kucuk.txt /linux/yeni/hedef.txt")
    t.command("cp /linux/harf.txt /linux/yeni/tasinan.txt")
    for i in range(0, MANY, 2):                          # dizin girdileri arasında delikler açılır
        t.send(f"rm /linux/cok/dosya-{i:03d}\r\n")
    out = "".join(t.expect(t.prompt, 30) or "(yanit yok)" for _ in range(0, MANY, 2))
    rep.check("rm: '" not in out and "yanit yok" not in out, f"{m.name}: 200 dosya silindi", repr(out[-800:]))
    if big:
        start = time.monotonic()
        t.command("cp /linux/veri.bin /linux/hiz.bin", 120)
        rep.line(f"       3 MB ext2 -> ext2: {time.monotonic() - start:.1f} sn")
        start = time.monotonic()
        t.command("cp /disk/fat0/okunan.bin /disk/fat0/hiz.bin", 120)
        rep.line(f"       3 MB FAT32 -> FAT32: {time.monotonic() - start:.1f} sn")
        start = time.monotonic()
        out = t.command("cp /linux/buyuk.bin /linux/buyuk2.bin", 600)
        rep.check("cp:" not in out, f"{m.name}: 70 MB kopyalandi ({time.monotonic() - start:.0f} sn)", repr(out))
        t.command("rm /linux/buyuk.bin", 120)
    out = console(m, "ln -s ../kucuk.txt /linux/yeni/kisabag") + console(m, "ln -s " + "./" * 50 + "hedef.txt /linux/yeni/uzunbag")
    out += console(m, "ln /linux/yeni/hedef.txt /linux/yeni/es") + console(m, "mv /linux/yeni/tasinan.txt /linux/yeni/hedef.txt")
    out += console(m, "mv /linux/derin/a /linux/yeni/a") + console(m, "rm /linux/es")
    rep.check("ln: " not in out and "mv: " not in out, f"{m.name}: bag kurma ve tasima", out)
    rep.check(power_off(m, t), f"{m.name}: kapandi")
    m.stop()
    check_fsck(rep, m, disk, "e2fsck hata bulmadi")
    rep.check(disk.clean(), f"{m.name}: kapanista temiz isaretlendi")
    rep.check(read_fat(m.image, m.fat, "okunan.bin") == DATA, f"{m.name}: Linux'un 3 MB'lik dosyasi ZeruX'ta ayni okundu")
    rep.check(disk.read("yazilan.bin") == DATA and disk.read("yeni/alt/kopya.bin") == DATA, f"{m.name}: ZeruX'un 3 MB'lik dosyalari burada ayni")
    rep.check(disk.read("yeni/hedef.txt") == b"kucuk-harf\n" and disk.read("yeni/es") == b"kucuk-icerik\n" and not disk.read("yeni/tasinan.txt"),
              f"{m.name}: ustune yazan rename, sabit bagin oteki adi eski icerikte")
    text = disk.debugfs("stat yeni/kisabag") + disk.debugfs("stat yeni/uzunbag")
    rep.check(b'Fast link dest: "../kucuk.txt"' in text and disk.read("yeni/uzunbag") == b"./" * 50 + b"hedef.txt", f"{m.name}: ZeruX'un sembolik baglari", repr(text))
    rep.check(disk.read("yeni/a/b/c/son.txt") == b"derindeki\n" and b"Links: 1 " in disk.debugfs("stat kucuk.txt"), f"{m.name}: tasinan klasor, azalan bag sayisi")
    left = re.findall(rb"^/[1-9]\d*/.*/dosya-(\d{3})/", disk.debugfs("ls -p cok"), re.M)     # inode 0: silinmiş girdi
    rep.check(sorted(int(x) for x in left) == list(range(1, MANY, 2)), f"{m.name}: silinenler yok, oteki 200 dosya duruyor", str(sorted(left)))
    if big:
        rep.check(disk.read("buyuk2.bin") == BIG and not disk.read("buyuk.bin"), f"{m.name}: 70 MB kopya burada ayni")


def test_cut(rep, m, disk, url, restart):
    for turn in range(3):
        t = Telnet(m.port)
        if not rep.check(t.login(PASSWORD), f"kesme: tur {turn + 1}, telnet girisi"):
            return
        t.command(f"wget {url} /linux/tam{turn}.bin", 120)      # kapanan dosya diske inmiş olmalı
        t.command(f"cp /linux/kucuk.txt /linux/not{turn}.txt")
        t.send(f"rm /linux/cok/dosya-00{turn}\r\ncp /linux/tam{turn}.bin /linux/yarim{turn}.bin\r\n")
        time.sleep((0.05, 0.4, 1.3)[turn])
        m.qemu.kill()
        m.qemu.wait()
        dirty = not disk.clean()
        code, text = disk.fsck("-fy")
        rep.check(code in (0, 1) and dirty, f"kesme: tur {turn + 1}, e2fsck onardi (kod {code})", text[-1500:])
        ok = all(disk.read(f"tam{i}.bin") == DATA and disk.read(f"not{i}.txt") == b"kucuk-icerik\n" for i in range(turn + 1))
        rep.check(ok and disk.read("kucuk.txt") == b"kucuk-icerik\n", f"kesme: tur {turn + 1}, kapatilmis dosyalar tam", text[-1500:])
        if turn < 2:
            m = restart()
            rep.check(wait_boot(m.port, m.qemu), f"kesme: tur {turn + 1}, yeniden acildi")


def test_usb(rep, m, disk):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "usb: telnet girisi"):
        return
    rep.check("kucuk-icerik" in t.command("cat /linux/kucuk.txt"), "usb: bellekteki Linux bolumu okundu")
    t.command("cp /linux/veri.bin /linux/once.bin", 120)
    m.monitor("device_del sistem")
    rep.check(m.wait_log("the system disk was removed"), "usb: cekildi")
    rep.check("kucuk-icerik" not in t.command("cat /linux/kucuk.txt"), "usb: cekilince okuma hata verir")
    m.monitor(f"drive_add 0 if=none,id=geri,format=raw,file.locking=off,file={m.image}")
    m.monitor("device_add usb-storage,bus=ehci.0,port=1,drive=geri")
    rep.check(m.wait_log("the system disk is back") and m.wait_log("/linux mounted", 2), "usb: geri takilinca yeniden baglandi")
    t.command("cp /linux/veri.bin /linux/sonra.bin", 120)
    rep.check("closed" in console(m, "umount /linux"), "usb: /linux ayrildi")
    m.stop()
    code, text = disk.fsck("-fy")
    rep.check(code in (0, 1) and disk.read("once.bin") == DATA and disk.read("sonra.bin") == DATA, f"usb: iki kopya da tam (e2fsck {code})", text[-1500:])


def test_foreign(rep, m, disk, before, other):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "yabanci: telnet girisi"):
        return
    rep.check("/linux" not in t.command("mount") and "unsupported features" in m.log(), "yabanci: ext4 bolumu baglanmadi")
    rep.check("ext2/3/4" in t.command("lsblk"), "yabanci: oteki diskin bolumu yalnizca taniniyor")
    t.command("cp /disk/fat0/notes.txt /linux/x.txt")
    rep.check(power_off(m, t), "yabanci: kapandi")
    m.stop()
    rep.check(disk.digest() == before and digest(other[0]) == other[1], "yabanci: ext4 bolumune ve oteki diske tek bayt yazilmadi")


def test_read_only(rep, m, disk, before):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "salt: telnet girisi"):
        return
    rep.check("read-only" in t.command("mount") and "kucuk-icerik" in t.command("cat /linux/kucuk.txt"), "salt: salt okunur baglandi, okunuyor")
    t.command("cp /linux/kucuk.txt /linux/x.txt")
    t.command("rm /linux/kucuk.txt")
    rep.check(power_off(m, t), "salt: kapandi")
    m.stop()
    rep.check(disk.digest() == before, "salt: tek bayt yazilmadi")


def damage(disk, seed):
    """Superblock dışındaki ilk 400 KB'a (haritalar, inode tablosu, dizinler) ve rastgele bloklara 60 bozuk bayt"""
    rnd = random.Random(seed)
    with open(disk.image, "r+b") as f:
        for i in range(60):
            f.seek(disk.offset + (rnd.randrange(4096, 400 << 10) if i < 50 else rnd.randrange(4096, disk.size)))
            f.write(bytes([rnd.randrange(256)]))


def test_damaged(rep, m):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), f"{m.name}: telnet girisi"):
        return
    for line in ("ls /linux", "ls /linux/cok", "cat /linux/kucuk.txt", "cat /linux/uzunbag", "cp /linux/veri.bin /linux/y.bin", "mkdir /linux/k",
                 "rm /linux/veri.bin", "ls /linux/derin/a", "rm /linux/cok/dosya-001", "cp /linux/harf.txt /linux/k/h.txt"):
        t.command(line, 60)
    rep.check("bin" in t.command("ls /disk/fat0"), f"{m.name}: bozuk bolumden sonra sistem calisiyor")
    rep.check(power_off(m, t), f"{m.name}: kapandi")


def test_linux(rep, m, disk):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "linux: telnet girisi"):
        return
    out = t.command("linuxtest", 100)
    passed, failed = re.findall(r"\[PASS\] linux: ([^\r\n]*)", out), re.findall(r"\[FAIL\] linux: ([^\r\n]*)", out)
    failed = [x for x in failed if x not in ("argumanlar", "ortam degiskeni")]     # systest'in verdiği argümanları ister
    rep.check("linuxtest: " in out and len(passed) > 100 and not failed, f"linux: linuxtest yazilabilir bolumde ({len(passed)} deneme)", "; ".join(failed) or repr(out[-300:]))
    rep.check("cok acik dosya varken derin klasorler arasi tasima" in passed, "linux: dosya kaydi kullanilirken baskasina verilmez")
    rep.check(power_off(m, t), "linux: kapandi")
    check_fsck(rep, m, disk, "linuxtest'ten sonra bolum saglam")


def main():
    base, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rep = Report(os.path.join(build, "test-ext2.log"))
    make_image(base, fat_lba, build, "telnetd always /disk/fat0/bin/telnetd.elf 23")
    root = os.path.join(build, "ext2-kok")
    shutil.rmtree(root, ignore_errors=True)
    make_tree(root)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), DataHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://{HERE}:{server.server_port}/veri.bin"
    images, machines = [], []
    only = sys.argv[5] if len(sys.argv) > 5 else None

    def image(name):
        path = f"{base}.{name}"
        shutil.copyfile(base, path)
        images.append(path)
        return path

    def boot(name, path, args=(), disk=None):
        m = Machine(name, path, build, mem, list(args), disk, "ext2")
        m.image, m.fat = path, fat_lba * 512
        machines.append(m)
        return m

    def run(name, disk, test, args=(), drive=None):
        try:
            m = boot(name, disk.image, args, drive)
            if rep.check(wait_boot(m.port, m.qemu), f"{name}: acilis", f"bkz. {m.serial}"):
                test(m)
        except (OSError, EOFError, subprocess.SubprocessError) as e:
            rep.check(False, f"{name}: test yarida kaldi", f"{type(e).__name__}: {e}")
        for x in machines:
            if x.name == name:
                x.stop()

    def together(*jobs):
        threads = [threading.Thread(target=run, args=job) for job in jobs]
        for th in threads:
            th.start()
        for th in threads:
            th.join()
        while images:
            os.unlink(images.pop())

    if only in (None, "blok"):
        with open(os.path.join(root, "buyuk.bin"), "wb") as f:
            f.write(BIG)
        small = Linux(image("1k"), 200, root, "-b", "1024")
        os.unlink(os.path.join(root, "buyuk.bin"))
        large, cut = Linux(image("4k"), 128, root, "-b", "4096"), Linux(image("kesme"), 128, root)
        together(("blok1k", small, lambda m: test_both(rep, m, small, url, True)),
                 ("blok4k", large, lambda m: test_both(rep, m, large, url, False)),
                 ("kesme", cut, lambda m: test_cut(rep, m, cut, url, lambda: boot("kesme", cut.image))))

    if only in (None, "disk"):
        stick = Linux(image("usb"), 64, root)
        alien = Linux(image("ext4"), 64, root, "-O", "extents,has_journal")
        other = image("oteki")
        Linux(other, 64, root)
        with open(other, "r+b") as f:                        # imzası farklı: açılış diski değil
            f.seek(440)
            f.write(os.urandom(4))
        alien_before, other_before = alien.digest(), digest(other)
        solid = Linux(image("salt"), 64, root, "-O", "huge_file")
        solid_before = solid.digest()
        together(("usb", stick, lambda m: test_usb(rep, m, stick),
                  ["-device", "ich9-usb-ehci1,id=ehci,multifunction=on,addr=1d.7", "-device", "ich9-usb-uhci1,masterbus=ehci.0,firstport=0,multifunction=on,addr=1d.0",
                   "-device", "usb-storage,bus=ehci.0,port=1,drive=s,id=sistem,bootindex=1"],
                  ["-drive", f"if=none,id=s,format=raw,file.locking=off,file={stick.image}"]),
                 ("yabanci", alien, lambda m: test_foreign(rep, m, alien, alien_before, (other, other_before)),
                  ["-drive", f"if=ide,index=2,media=disk,format=raw,file={other}"]),
                 ("salt", solid, lambda m: test_read_only(rep, m, solid, solid_before)))

    if only in (None, "bozuk"):
        broken = [Linux(image(f"bozuk{i}"), 64, root, "-b", ("1024", "4096", "4096")[i]) for i in range(3)]
        for i, disk in enumerate(broken):
            damage(disk, i + 1)
        together(*[(f"bozuk{i}", disk, lambda m: test_damaged(rep, m)) for i, disk in enumerate(broken)])

    if only in (None, "linux") and os.path.exists(LINUXTEST):
        os.makedirs(os.path.join(root, "bin"))
        os.makedirs(os.path.join(root, "tmp"))
        shutil.copy(LINUXTEST, os.path.join(root, "bin/linuxtest"))
        ext2 = Linux(image("linux"), 128, root)
        together(("linux", ext2, lambda m: test_linux(rep, m, ext2)))

    for name in sorted({m.name for m in machines}):
        m = next(x for x in machines if x.name == name)
        rep.check(not any(x in m.log() for x in ("KERNEL PANIC", "kernel oops", "process fault")[:2 if name == "linux" else 3]), f"{name}: panic, oops veya cokme yok", f"bkz. {m.serial}")
    shutil.rmtree(root)
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} ext2 testi basarili ===")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
