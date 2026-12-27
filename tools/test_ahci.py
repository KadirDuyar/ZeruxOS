#!/usr/bin/env python3
"""
ZeruX OS — "make test-ahci": SATA (AHCI) ve IDE diskler, bilgisayarı kapatma.

Kullanım: test_ahci.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

İki makine aynı anda, üçüncüsü onlardan sonra açılır:
  secim   aynı denetleyicide yabancı bir FAT32 disk, boş disk, CD sürücü ve ZeruX diski
  hata    hedef makine gibi q35; disk bazı sektörlerde hata verir (QEMU blkdebug)
  ide     BIOS'ta SATA'nın "IDE" kipi: ZeruX ikinci kanalda; birinci kanalda 200 GB'lık bölümlü disk
Yazılan dosyalar bu bilgisayarda, ZeruX'un kodu kullanılmadan okunup karşılaştırılır.
"""
import http.server
import os
import re
import shutil
import struct
import sys
import threading
import time

from test_net import HERE, PASSWORD, Report, Telnet, make_image, wait_boot
from test_usb import DATA, DataHandler, Machine, digest, fsck, make_stick, read_fat


def complaints(image, offset, build):
    """fsck.fat'ın söyledikleri; boş küme özetinin "bilinmiyor" olması ve son satırdaki sayılar hata değildir"""
    return [x for x in fsck(image, offset, build)[1].splitlines()
            if not x.startswith("Free cluster summary uninitialized") and not (" files, " in x and x.endswith(" clusters"))]


def test_choice(rep, m, image, offset, url, foreign, clean):
    log = m.log()
    rep.check("sata0:" in log and "sata1:" in log and "sata2:" in log and "not a disk" in log, "secim: uc disk bulundu, CD surucu atlandi")
    rep.check("disk     sata2" in log, "secim: acilis diski (ucuncu) sistem diski oldu")
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "secim: telnet girisi"):
        return
    start = time.monotonic()
    out = t.command(f"wget {url} /disk/fat0/veri.bin", 120)
    rep.check("bytes" in out, f"secim: 3 MB indirildi ({time.monotonic() - start:.1f} sn)", repr(out[-200:]))
    start = time.monotonic()
    out = t.command("cp /disk/fat0/veri.bin /disk/fat0/kopya.bin", 120)
    rep.check("cp:" not in out, f"secim: 3 MB kopyalandi ({time.monotonic() - start:.1f} sn)", repr(out))
    t.command("rm /disk/fat0/veri.bin", 30)
    t.close()
    time.sleep(2.5)                                     # geciktirilmiş yazma saniyede bir iner
    m.stop()
    rep.check(read_fat(image, offset, "kopya.bin") == DATA, "secim: kopya bu bilgisayarda bayt bayt ayni")
    rep.check(read_fat(image, offset, "veri.bin") is None, "secim: silinen dosya diskte de yok")
    after = complaints(image, offset, m.build)          # küçük bölümün küme sayısı uyarısı baştan da var
    rep.check(after == clean, "secim: fsck.fat yeni bir hata bulmadi", "\n".join(after))
    rep.check(all(digest(p) == h for p, h in foreign.items()), "secim: oteki disklere tek bayt yazilmadi")


def test_errors(rep, m):
    rep.check("disk     sata0" in m.log(), "hata: q35 makinesinde AHCI diskten acildi")
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "hata: telnet girisi"):
        return
    rep.check("gecici-tamam" in t.command("cat /disk/fat0/gecici.txt"), "hata: bir kez okunamayan sektor ikinci denemede okundu")
    rep.check("disk error" in m.log(), "hata: surucu hatayi gordu")
    out = t.command("cat /disk/fat0/kalici.txt")
    rep.check("kalici-veri" not in out, "hata: bozuk sektordeki dosya hata verdi", repr(out))
    rep.check("gecici-tamam" in t.command("cat /disk/fat0/gecici.txt"), "hata: bozuk sektorden sonra disk okunuyor")
    t.command("cp /disk/fat0/gecici.txt /disk/fat0/yeni.txt")
    rep.check("gecici-tamam" in t.command("cat /disk/fat0/yeni.txt") and "disk lost" not in m.log(), "hata: bozuk sektorden sonra diske yaziliyor")
    t.close()


def make_big(path):
    """200 GB (seyrek): NTFS, 137 GB'ın ötesinde genişletilmiş bölüm içinde ext4 ve FAT32"""
    gb = 1 << 21

    def table(f, at, *parts):
        f.seek(at * 512 + 446)
        for kind, start, count in parts:
            f.write(struct.pack("<B3xB3xII", 0, kind, start, count))
        f.seek(at * 512 + 510)
        f.write(b"\x55\xAA")

    with open(path, "wb") as f:
        f.truncate(200 * gb * 512)
        table(f, 0, (0x07, 2048, 10 * gb), (0x05, 150 * gb, 40 * gb))
        table(f, 150 * gb, (0x83, 2048, 20 * gb), (0x05, 30 * gb, 10 * gb))
        table(f, 180 * gb, (0x0C, 2048, 5 * gb))
        for at, data in ((2048 * 512 + 3, b"NTFS    "), ((150 * gb + 2048) * 512 + 1080, b"\x53\xEF"), ((180 * gb + 2048) * 512 + 82, b"FAT32   ")):
            f.seek(at)
            f.write(data)


def test_ide(rep, m, image, offset, clean):
    log = m.log()
    rep.check("disk     ata" in log and "port 0x170.0" in log, "ide: ikinci kanaldaki diskten acildi")
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "ide: telnet girisi"):
        return
    out = t.command("lsblk")
    rep.check(re.search(r"ata\d +204800 MB +QEMU HARDDISK", out) and "(system disk)" in out, "ide: birinci kanaldaki 200 GB disk bulundu", repr(out))
    rep.check(re.search(r"part 1 +10240 MB +NTFS.*part 2 +20480 MB +ext2/3/4.*part 3 +5120 MB +FAT32", out, re.S),
              "ide: bolumler ve 137 GB otesi okunuyor", repr(out))
    rep.check("not a disk" in log, "ide: CD surucu atlandi")
    rep.check("8086:" in t.command("lspci"), "ide: lspci")
    t.command("cp /disk/fat0/bin/ls.elf /disk/fat0/kopya.bin", 30)
    rep.check("acpi   power off: port 0x604" in log, "kapat: ACPI tablolarindan kapatma bilgisi okundu")
    t.send("shutdown\r\n")
    for _ in range(100):
        if m.qemu.poll() is not None:
            break
        time.sleep(0.1)
    rep.check(m.qemu.poll() is not None, "kapat: shutdown makineyi kapatti")
    m.stop()
    rep.check(read_fat(image, offset, "kopya.bin"), "kapat: kapanmadan once dosya diske indi")
    rep.check(complaints(image, offset, m.build) == clean, "ide: fsck.fat yeni bir hata bulmadi")


def plant(image, offset, name, text):
    """Kök dizindeki notes.txt gibi, tek sektörlük bir dosya ekler; verisinin sektörü döner"""
    with open(image, "r+b") as f:
        f.seek(offset)
        b = f.read(512)
        spc, reserved, fats = b[13], struct.unpack_from("<H", b, 14)[0], b[16]
        size, root = struct.unpack_from("<I", b, 36)[0], struct.unpack_from("<I", b, 44)[0]
        data = reserved + fats * size
        f.seek(offset + reserved * 512)
        fat = f.read(size * 512)
        free = max(i for i in range(2, 60000) if not struct.unpack_from("<I", fat, i * 4)[0])
        for k in range(fats):
            f.seek(offset + (reserved + k * size) * 512 + free * 4)
            f.write(struct.pack("<I", 0x0FFFFFFF))
        c = root
        while True:
            at = offset + (data + (c - 2) * spc) * 512
            f.seek(at)
            d = f.read(spc * 512)
            slot = next((i for i in range(0, len(d), 32) if d[i] in (0, 0xE5)), None)
            if slot is not None:
                break
            c = struct.unpack_from("<I", fat, c * 4)[0] & 0x0FFFFFFF
            if c >= 0x0FFFFFF8:
                raise RuntimeError("kok dizinde yer yok")
        base, _, ext = name.upper().partition(".")
        f.seek(at + slot)
        f.write(struct.pack("<11sB8xHHHHI", (base.ljust(8) + ext.ljust(3)).encode(), 0x20, free >> 16, 0, 0x21, free & 0xFFFF, len(text)))
        sector = offset // 512 + data + (free - 2) * spc
        f.seek(sector * 512)
        f.write(text.encode())
        return sector


def main():
    image, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    offset = fat_lba * 512
    rep = Report(os.path.join(build, "test-ahci.log"))
    make_image(image, fat_lba, build, "telnetd always /disk/fat0/bin/telnetd.elf 23")
    second = image + ".2"
    shutil.copyfile(image, second)
    once = plant(second, offset, "gecici.txt", "gecici-tamam\n")
    bad = plant(second, offset, "kalici.txt", "kalici-veri\n")

    clean = complaints(image, offset, build)
    foreign, blank = os.path.join(build, "ahci_fat.img"), os.path.join(build, "ahci_bos.img")
    make_stick(foreign, True)
    with open(blank, "wb") as f:
        f.truncate(8 << 20)
    before = {p: digest(p) for p in (foreign, blank)}

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), DataHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://{HERE}:{server.server_port}/veri.bin"

    disks = ["-device", "ich9-ahci,id=sata"]
    for i, path in enumerate((foreign, blank, image)):
        disks += ["-drive", f"if=none,id=d{i},format=raw,file={path}",
                  "-device", f"ide-hd,drive=d{i},bus=sata.{(0, 1, 4)[i]}" + (",bootindex=1" if i == 2 else "")]
    disks += ["-device", "ide-cd,bus=sata.2"]
    broken = ["-machine", "q35", "-blockdev",
              f"driver=raw,node-name=d0,file.driver=blkdebug,file.image.driver=file,file.image.filename={second},"
              f"file.inject-error.0.event=read_aio,file.inject-error.0.sector={once},file.inject-error.0.once=on,"
              f"file.inject-error.1.event=read_aio,file.inject-error.1.sector={bad},file.inject-error.1.once=off",
              "-device", "ide-hd,drive=d0,bus=ide.0,rerror=report,werror=report"]
    third, big = image + ".3", os.path.join(build, "ide_200gb.img")
    shutil.copyfile(image, third)
    make_big(big)
    ide = ["-drive", f"if=none,id=z,format=raw,file={third}", "-device", "ide-hd,drive=z,bus=ide.1,unit=0,bootindex=1",
           "-device", "ide-cd,bus=ide.1,unit=1",
           "-drive", f"if=none,id=b,format=raw,file={big}", "-device", "ide-hd,drive=b,bus=ide.0,unit=0"]
    machines = [Machine("secim", image, build, mem, [], disks, "ahci"), Machine("hata", second, build, mem, [], broken, "ahci")]
    tests = [lambda m: test_choice(rep, m, image, offset, url, before, clean), lambda m: test_errors(rep, m)]

    def run(m, test):
        try:
            if rep.check(wait_boot(m.port, m.qemu), f"{m.name}: acilis", f"bkz. {m.serial}"):
                test(m)
        except (OSError, EOFError) as e:
            rep.check(False, f"{m.name}: test yarida kaldi", f"{type(e).__name__}: {e}")

    threads = [threading.Thread(target=run, args=job) for job in zip(machines, tests)]
    for th in threads:
        th.start()
    for th in threads:
        th.join()
    try:
        machines.append(Machine("ide", third, build, mem, [], ide, "ahci"))
        run(machines[-1], lambda m: test_ide(rep, m, third, offset, clean))
    except OSError as e:
        rep.check(False, "ide: makine acilmadi", str(e))
    for m in machines:
        m.stop()
        rep.check(not any(x in m.log() for x in ("KERNEL PANIC", "kernel oops", "process fault")), f"{m.name}: panic, oops veya cokme yok",
                  f"bkz. {m.serial}")
    for p in (second, third, big, foreign, blank):
        os.unlink(p)
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} AHCI testi basarili ===")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
