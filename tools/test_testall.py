#!/usr/bin/env python3
"""
ZeruX OS — "make test-testall": gerçek makinede kullanılan "testall" komutu, dağıtılan imajın aynısıyla.

Kullanım: test_testall.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

Komut seri konsoldan başlatılır; sonuç ekrandan değil, diskteki var/log/test.log dosyasından okunur. Dosya bir kez de
testler sürerken okunur: makine yarıda kilitlenirse elde kalacak olan odur. Çıktı: build/test-testall*.log
"""
import os
import re
import struct
import sys
import time

from test_konsol import Console, PROMPT
from test_net import Report


MACHINE = ("-smp", "4", "-device", "VGA,vgamem_mb=16,xres=1024,yres=768", "-vga", "none", "-netdev", "user,id=n1", "-device", "rtl8139,netdev=n1",
           "-audiodev", "none,id=a1", "-device", "intel-hda", "-device", "hda-output,audiodev=a1")


def read_file(image, fat_lba, path):
    """FAT32 bölümündeki dosyanın içeriği (uzun adlarla), yoksa None"""
    with open(image, "rb") as f:
        f.seek(fat_lba * 512)
        boot = f.read(512)
        per, reserved, copies = boot[13], struct.unpack_from("<H", boot, 14)[0], boot[16]
        size, root = struct.unpack_from("<I", boot, 36)[0], struct.unpack_from("<I", boot, 44)[0]
        f.seek((fat_lba + reserved) * 512)
        fat = f.read(size * 512)

        def chain(c):
            out = b""
            while 2 <= c < 0x0FFFFFF8:
                f.seek((fat_lba + reserved + copies * size + (c - 2) * per) * 512)
                out += f.read(per * 512)
                c = struct.unpack_from("<I", fat, c * 4)[0] & 0x0FFFFFFF
            return out

        data = chain(root)
        for part in path.split("/"):
            found, long = None, ""
            for at in range(0, len(data), 32):
                e = data[at:at + 32]
                if e[0] == 0:
                    break
                if e[0] == 0xE5:
                    long = ""
                elif e[11] == 0x0F:
                    long = (e[1:11] + e[14:26] + e[28:32]).decode("utf-16-le", "replace").split("\0")[0] + long
                else:
                    short = e[:8].decode("latin-1").strip() + ("." + e[8:11].decode("latin-1").strip() if e[8:11].strip() else "")
                    if part.lower() in (long.lower(), short.lower()):
                        found = e
                        break
                    long = ""
            if not found:
                return None
            length = struct.unpack_from("<I", found, 28)[0]
            data = chain(struct.unpack_from("<H", found, 20)[0] << 16 | struct.unpack_from("<H", found, 26)[0])
        return data[:length].decode("utf-8", "replace")


def main():
    image, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rep = Report(os.path.join(build, "test-testall-sonuc.log"))
    with open(os.path.join(build, "test-testall-seri.log"), "w", encoding="utf-8", buffering=1) as log:
        c = Console(image, build, mem, log, MACHINE)
        try:
            rep.check(c.expect(PROMPT, 60), "testall: sistem acildi")
            c.expect("session opened", 60)
            c.send("testall")
            if not rep.check(c.expect("[1/6]", 20), "testall: komut basladi", repr(c.text[c.mark:][-300:])):
                return 1
            rep.check(c.expect("[4/6]", 300), "testall: kernel asamasi bitti")
            time.sleep(4)                                # geciktirilen yazma saniyede bir iner
            half = read_file(image, fat_lba, "var/log/test.log") or ""
            rep.check("kernel testi basarili ===" in half,
                      "testall: kernel testinin sonuclari testler surerken diskte", repr(half[-300:]))
            rep.check(c.expect("Done: ", 600), "testall: sonuna kadar calisti")
            c.expect("test.log", 10)
        finally:
            c.stop()
    text = read_file(image, fat_lba, "var/log/test.log") or ""
    with open(os.path.join(build, "test-testall.log"), "w", encoding="utf-8") as out:
        out.write(text)
    end = re.search(r"=== TESTALL BITTI: (\d+) gecti, (\d+) kaldi, (\d+) atlandi, \d+ sn ===\n$", text)
    rep.check(end and int(end.group(2)) == 0 and int(end.group(1)) > 850, "testall: hepsi gecti", end.group(0).strip() if end else repr(text[-300:]))
    rep.check(end and len(re.findall(r"^\[PASS\]", text, re.M)) == int(end.group(1)), "testall: sayilar dosyadaki satirlarla ayni")
    rep.check("okunamadan silindi" not in text, "testall: kernel logundan satir kaybolmadi")
    rep.check(all(x in text for x in ("kernel testi basarili", "sistem testi basarili", "=== ZeruX sistem testi", "diske 4 MB", "--- lspci")),
              "testall: butun asamalar dosyada")
    faults = [x for x in ("KERNEL PANIC", "lockup") if x in text]
    rep.check(not faults, "testall: panik ya da kilitlenme yok", str(faults))
    if end:
        rep.line("       " + end.group(0).strip())
    for line in re.findall(r"^\[(?:FAIL|SKIP)\].*", text, re.M):
        rep.line("       " + line)
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} testall testi basarili ===")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
