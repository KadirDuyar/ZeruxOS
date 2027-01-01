#!/usr/bin/env python3
"""
ZeruX OS — "make test-usb": USB sürücülerinin QEMU'daki testi.

Kullanım: test_usb.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek> [ehci|uhci]

İki ZeruX aynı anda açılır:
  ehci   USB 2.0 denetleyicisi ve eşlikçileri: bölümlü bellek, takma/çıkarma, fare (masaüstü açık)
  uhci   USB 1.1 denetleyicisi: hub'ın arkasında bölümsüz bellek ve klavye (ekran kartı yok)
ZeruX'un yazdığı bellekler sonra bu bilgisayarda denetlenir: fsck.fat ve bağımsız bir FAT32 okuyucu.

QEMU split aktarımı (hızlı hub'ın arkasındaki yavaş cihaz) taklit etmez: o yol gerçek donanım ister.
Sonuçlar build/test-usb.log dosyasına da yazılır. Çıkış kodu: 0 = hepsi geçti.
"""
import atexit
import hashlib
import http.server
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time


from test_net import HERE, PASSWORD, Report, Telnet, free_port, make_image, wait_boot

STICK_MB = 64
DATA = os.urandom(3 * 1024 * 1024 + 777)


def make_stick(path, partitioned):
    """Boş FAT32 bellek. Bölümlü olanda dosya sistemi 2048. sektördedir."""
    start = 2048 if partitioned else 0
    with open(path, "wb") as f:
        f.truncate(STICK_MB << 20)
    if partitioned:
        subprocess.run(["sfdisk", "-q", path], input=f"start={start}, type=c\n", text=True, check=True)
    subprocess.run(["mkfs.fat", "-F", "32", "-s", "1", "-n", "BELLEK", "--offset", str(start), path,
                    str((STICK_MB << 10) - start // 2)], check=True, stdout=subprocess.DEVNULL)
    return start * 512


def fsck(path, offset, build):
    part = os.path.join(build, "usb_part.img")
    with open(path, "rb") as src, open(part, "wb") as dst:
        src.seek(offset)
        shutil.copyfileobj(src, dst)
    r = subprocess.run(["fsck.fat", "-n", part], capture_output=True, text=True)
    os.unlink(part)
    return r.returncode == 0, r.stdout + r.stderr


def read_fat(path, offset, name):
    """Kök dizindeki 8.3 adlı dosyanın içeriği (ZeruX'un kodundan bağımsız); yoksa None."""
    with open(path, "rb") as f:
        f.seek(offset)
        d = f.read()
    spc, reserved, fats = d[13], struct.unpack_from("<H", d, 14)[0], d[16]
    size, root = struct.unpack_from("<I", d, 36)[0], struct.unpack_from("<I", d, 44)[0]
    data = (reserved + fats * size) * 512

    def chain(c):
        out = bytearray()
        while 2 <= c < 0x0FFFFFF8:
            at = data + (c - 2) * spc * 512
            out += d[at:at + spc * 512]
            c = struct.unpack_from("<I", d, reserved * 512 + c * 4)[0] & 0x0FFFFFFF
        return bytes(out)

    base, _, ext = name.upper().partition(".")
    want = base.ljust(8).encode() + ext.ljust(3).encode()
    entries = chain(root)
    for i in range(0, len(entries), 32):
        e = entries[i:i + 32]
        if e[:11] == want and e[11] != 0x0F:
            hi, lo, length = struct.unpack_from("<H", e, 20)[0], struct.unpack_from("<H", e, 26)[0], struct.unpack_from("<I", e, 28)[0]
            return chain(hi << 16 | lo)[:length]
    return None


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


class Machine:
    """Bir QEMU ve onun monitörü"""

    def __init__(self, name, image, build, mem, args, disk=None, log="usb"):
        self.name, self.build = name, build
        self.serial = os.path.join(build, f"test-{log}-{name}.log")
        self.port, mon, uart = free_port(), free_port(), free_port()
        self.qemu = subprocess.Popen([
            os.environ.get("ZERUX_QEMU", "qemu-system-i386"), *(disk or ["-drive", f"format=raw,file={image}"]), "-m", mem, "-smp", "2", "-no-reboot", "-display", "none",
            "-monitor", f"tcp:127.0.0.1:{mon},server,nowait", "-serial", "chardev:uart",
            "-chardev", f"socket,id=uart,host=127.0.0.1,port={uart},server=on,wait=off,logfile={self.serial}",
            "-netdev", f"user,id=n1,hostfwd=tcp:127.0.0.1:{self.port}-:23", "-device", "rtl8139,netdev=n1", *args], stdin=subprocess.DEVNULL)
        atexit.register(self.qemu.kill)         # test yarıda kalırsa imajı kilitli bırakmasın
        for _ in range(50):
            try:
                self.mon = socket.create_connection(("127.0.0.1", mon), timeout=10)
                self.uart = socket.create_connection(("127.0.0.1", uart), timeout=10)
                break
            except OSError:
                time.sleep(0.1)
        threading.Thread(target=self._drain, daemon=True).start()
        self._answer()

    def _answer(self):
        got = b""
        while b"(qemu) " not in got:
            got += self.mon.recv(4096)
        return got.decode("utf-8", "replace")

    def _drain(self):
        try:                                    # çıktı günlük dosyasından okunur
            while self.uart.recv(4096):
                pass
        except OSError:
            pass

    def typed(self):
        """USB klavyeden gelip okunmayı bekleyen metin; yalnızca kernel konsolu okuyabilir"""
        before = len(self.log())
        self.uart.sendall(b"cat /wire/kbd\r")
        time.sleep(1)
        out = self.log()[before:]
        return out.split("kbd] ---", 1)[-1].split("------", 1)[0]

    def monitor(self, command):
        self.mon.sendall(command.encode() + b"\n")
        return self._answer()

    def log(self):
        with open(self.serial, encoding="utf-8", errors="replace") as f:
            return f.read()

    def wait_log(self, text, count=1, timeout=20):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self.log().count(text) >= count:
                return True
            time.sleep(0.2)
        return False

    def stop(self):
        self.qemu.terminate()
        try:
            self.qemu.wait(10)
        except subprocess.TimeoutExpired:
            self.qemu.kill()


class DataHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Length", str(len(DATA)))
        self.end_headers()
        self.wfile.write(DATA)

    def log_message(self, *args):
        pass


def screen(m):
    path = os.path.join(m.build, f"usb-{m.name}.ppm")
    m.monitor(f"screendump {path}")
    time.sleep(0.5)
    with open(path, "rb") as f:
        d = f.read()
    os.unlink(path)
    w, h = map(int, d.split(b"\n", 3)[1].split())
    return w, h, d[-w * h * 3:]


def lost_screen(m):
    """Siyah zemin, üstte iki kat büyük başlık, altta günlük satırları"""
    w, h, px = screen(m)
    lit = lambda top, bottom: sum(1 for i in range(top * w * 3, bottom * w * 3, 3) if px[i] > 150)
    return px.count(0) > len(px) * 0.8 and lit(24, 56) > 500 and lit(150, h) > 3000


def near(a, b, x, y, size=24):
    """İki ekran görüntüsü (x, y) çevresinde farklı mı?"""
    w, _, p = a
    q = b[2]
    return any(p[(r * w + x) * 3:(r * w + x + size) * 3] != q[(r * w + x) * 3:(r * w + x + size) * 3] for r in range(y, y + size))


def test_mouse(rep, m):
    found = re.search(r"Mouse #(\d+): QEMU (?:USB|HID) Mouse", m.monitor("info mice"))
    if not rep.check(found is not None and "mouse ready" in m.log(), "ehci: fare tanindi"):
        return
    m.monitor(f"mouse_set {found.group(1)}")
    for _ in range(12):
        m.monitor("mouse_move -120 -120")
        time.sleep(0.05)
    time.sleep(0.5)
    before = screen(m)
    for _ in range(4):
        m.monitor("mouse_move 100 75")
        time.sleep(0.05)
    time.sleep(0.5)
    after = screen(m)
    rep.check(near(before, after, 0, 0, 12) and near(before, after, 400, 300, 12), "ehci: fare imleci 400,300 ilerledi")


def test_ehci(rep, m, stick, url):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "ehci: telnet girisi"):
        return
    m.wait_log("mouse ready")
    m.wait_log("keyboard ready")
    out = t.command("lsusb")
    rep.check("ehci0" in out and "480 Mb/s  storage" in out, "ehci: lsusb bellegi gosteriyor", repr(out))
    rep.check(re.search(r"uhci\d device \d+ .* 12 Mb/s  hid", out) and re.search(r"ehci0 device \d+ .* 480 Mb/s  hid", out),
              "ehci: hizli fare EHCI'de, yavas klavye eslikci UHCI'de", repr(out))
    rep.check("/disk/usb0" in t.command("mount"), "ehci: bellek /disk/usb0 olarak baglandi")

    start = time.monotonic()
    out = t.command(f"wget {url} /disk/usb0/veri.bin", 120)
    rep.check("bytes" in out, f"ehci: 3 MB bellege yazildi ({time.monotonic() - start:.1f} sn)", repr(out[-200:]))
    start = time.monotonic()
    out = t.command("cp /disk/usb0/veri.bin /disk/fat0/veri.bin", 120)
    rep.check("cp:" not in out, f"ehci: bellekten diske kopyalandi ({time.monotonic() - start:.1f} sn)", repr(out))
    out = t.command("cp /disk/fat0/veri.bin /disk/usb0/geri.bin", 120)
    rep.check("cp:" not in out, "ehci: diskten bellege geri kopyalandi", repr(out))
    t.command("mkdir /disk/usb0/klasor")
    t.command("cp /disk/fat0/notes.txt /disk/usb0/klasor")
    rep.check("notes.txt" in t.command("ls /disk/usb0/klasor"), "ehci: klasor ve icine kopyalama")
    t.command("rm /disk/fat0/veri.bin", 30)

    text = t.command("cat /live/usb")
    rep.check(re.search(r"^storage\tusb-storage\t.*\tQEMU USB", text.replace("\r", ""), re.M) or "QEMU USB" in text, "ehci: aygit listesinde bellegin adi", repr(text))
    before = screen(m)
    other = Telnet(m.port)
    other.login(PASSWORD)
    other.send("events > /disk/usb0/acik.txt\r\n")                     # olay bekler: dosya açık kalır
    time.sleep(1)
    rep.check("in use" in t.command("eject"), "ehci: dosyasi acik bellek cikarilmaz")
    other.send("\x03")
    other.expect(other.prompt, 5)
    other.close()
    t.command("rm /disk/usb0/acik.txt")
    rep.check("can be removed" in t.command("eject") and "usb0" not in t.command("mount"), "ehci: guvenle cikarildi (eject)")
    rep.check("No USB drive" in t.command("eject") and "no such" in t.command("eject usb0"), "ehci: cikarilmis bellek bir daha cikarilmaz")
    time.sleep(0.5)
    rep.check(near(before, screen(m), 20, 50), "ehci: 'cikarilabilir' bildirimi sol ustte")
    text = t.command("cat /live/events")
    rep.check(0 < text.find(" disk mount /disk/usb0") < text.find(" disk umount /disk/usb0"), "ehci: takma ve cikarma olay kanalinda", repr(text))
    for name in ("veri.bin", "geri.bin"):
        rep.check(read_fat(*stick, name) == DATA, f"ehci: {name} bu bilgisayarda bayt bayt ayni")
    ok, text = fsck(*stick, m.build)
    rep.check(ok, "ehci: fsck.fat hata bulmadi", text[-600:])

    m.monitor("device_del bellek")
    rep.check(m.wait_log("removed"), "ehci: cikarilma fark edildi")
    time.sleep(6)
    quiet = screen(m)
    rep.check(not near(before, quiet, 20, 50), "ehci: bildirim kendiliginden kapanir")
    for i in range(3):                                  # üç kez tak çıkar
        m.monitor("drive_add 0 if=none,id=y%d,format=raw,file.locking=off,file=%s" % (i, stick[0]))
        m.monitor("device_add usb-storage,bus=ehci.0,drive=y%d,id=bellek%d" % (i, i))
        ok = m.wait_log("/disk/usb0 mounted", 2 + i)
        seen = "veri.bin" in t.command("ls /disk/usb0")
        if i == 0:
            time.sleep(0.5)
            rep.check(near(quiet, screen(m), 20, 50), "ehci: takilan bellek bildirildi")
        if i < 2:
            m.monitor(f"device_del bellek{i}")
            ok = ok and m.wait_log("/disk/usb0 unmounted (device removed)", 1 + i)
            ok = ok and "veri.bin" not in t.command("ls /disk/usb0")
        if not rep.check(ok and seen, f"ehci: yeniden takma {i + 1}"):
            return

    # Yazarken çekilirse: program hata alır, kernel ve öteki disk çalışmayı sürdürür
    t.send("cp /disk/usb0/veri.bin /disk/usb0/yarim.bin\r\n")
    time.sleep(0.15)
    m.monitor("device_del bellek2")
    out = t.expect("zerux:/# ", 60)
    rep.check(out is not None and m.wait_log("/disk/usb0 unmounted (device removed)", 3), "ehci: kopyalarken cekilince program hata alip bitti", repr(out))
    rep.check("bin" in t.command("ls /disk/fat0") and "storage" not in t.command("lsusb"), "ehci: cekildikten sonra sistem diski calisiyor")
    t.close()


def test_uhci(rep, m, stick, url):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "uhci: telnet girisi"):
        return
    m.wait_log("keyboard ready")
    out = t.command("lsusb")
    rep.check("hub port" in out and "12 Mb/s  storage" in out and "  hub" in out and "  hid" in out,
              "uhci: hub, arkasindaki bellek ve klavye tanindi", repr(out))
    out = t.command(f"wget {url} /disk/usb0/veri.bin", 180)
    rep.check("bytes" in out, "uhci: hub arkasindaki bellege yazildi", repr(out[-200:]))
    rep.check("can be removed" in t.command("umount /disk/usb0"), "uhci: guvenle cikarildi")
    rep.check(read_fat(*stick, "veri.bin") == DATA, "uhci: dosya bu bilgisayarda bayt bayt ayni")
    ok, text = fsck(*stick, m.build)
    rep.check(ok, "uhci: fsck.fat hata bulmadi", text[-600:])

    m.typed()                          # açılıştan kalan tuşlar
    for key in ("a", "shift-b", "1", "f", "spc", "z"):
        m.monitor(f"sendkey {key} 60")
        time.sleep(0.25)
    rep.check("aB1f z" in m.typed(), "uhci: USB klavyeden yazilan metin geldi")
    m.monitor("sendkey x 1500")
    time.sleep(2)
    n = m.typed().count("x")
    rep.check(10 <= n <= 40, f"uhci: basili tutulan tus yineleniyor ({n})")

    m.monitor("device_del hub")
    rep.check(m.wait_log("removed", 3) and "no USB devices" in t.command("lsusb"), "uhci: hub cekilince arkasindakiler de kalkti",
              t.command("lsusb"))
    m.monitor("device_add usb-kbd,bus=uhci.0,port=1,id=klavye2")
    rep.check(m.wait_log("keyboard ready", 2), "uhci: klavye yeniden takildi")
    m.typed()
    m.monitor("sendkey q 60")
    time.sleep(0.4)
    rep.check("q" in m.typed(), "uhci: yeni klavyeden tus geldi")
    t.close()


def test_boot(rep, m, image, foreign):
    """Sistem diski USB bellek: H55'teki gibi EHCI ve arkasında hub. Makinedeki SATA diske dokunulmamalı."""
    log = m.log()
    rep.check("disk     usb0" in log and "/disk/fat0 mounted" in log, "acilis: sistem diski USB bellek", log[-600:])
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "acilis: telnet girisi"):
        return
    rep.check("/disk/fat0" in t.command("mount") and "/disk/usb0" not in t.command("mount"), "acilis: bellek ikinci kez baglanmadi")
    t.command("cp /disk/fat0/bin/config.elf /disk/fat0/kopya.elf", 60)
    rep.check("cannot" in t.command("umount /disk/fat0") or "umount:" in t.command("umount /disk/fat0"), "acilis: sistem diski ayrilamaz")
    time.sleep(2.5)                                     # geciktirilmiş yazma saniyede bir iner
    with open("user_apps/bin/config.elf", "rb") as f:
        rep.check(read_fat(image, 2048 * 512, "kopya.elf") == f.read(), "acilis: bellege yazilan dosya bu bilgisayarda ayni")

    m.monitor("device_del sistem")
    rep.check(m.wait_log("the system disk was removed"), "acilis: sistem bellegi cekilince fark edildi")
    m.monitor(f"drive_add 0 if=none,id=yeni,format=raw,file.locking=off,file={foreign[0]}")
    m.monitor("device_add usb-storage,bus=ehci.0,port=2,drive=yeni")
    rep.check(m.wait_log("/disk/usb", 1) and m.wait_log("MB, ", 1), "acilis: baska bellek takilabiliyor")
    t.command("cp /disk/fat0/notes.txt /disk/fat0/a.txt", 30)
    rep.check(m.qemu.poll() is None, "acilis: bellek cekilince kernel ayakta")
    time.sleep(2.5)                                     # uyarı 2 saniye bekler
    rep.check(lost_screen(m), "acilis: ekranda uyari ve son gunluk satirlari")
    m.monitor("sendkey esc")
    time.sleep(1)
    rep.check(not lost_screen(m), "acilis: Esc masaustune doner")
    m.monitor(f"drive_add 0 if=none,id=geri,format=raw,file.locking=off,file={image}")
    m.monitor("device_add usb-storage,bus=ehci.0,port=1,drive=geri,id=geri")
    rep.check(m.wait_log("the system disk is back") and m.wait_log("/disk/fat0 mounted again"), "acilis: geri takilan sistem bellegi yeniden baglandi")
    out = t.command("cp /disk/fat0/notes.txt /disk/fat0/donus.txt", 30) + t.command("ls /disk/fat0")
    rep.check("donus.txt" in out, "acilis: geri takilinca okuma ve yazma surer", repr(out[-300:]))
    m.monitor("device_del geri")
    time.sleep(5)
    rep.check(lost_screen(m), "acilis: ikinci kopmada uyari yine cikar")
    m.monitor(f"drive_add 0 if=none,id=geri2,format=raw,file.locking=off,file={image}")
    m.monitor("device_add usb-storage,bus=ehci.0,port=1,drive=geri2")
    rep.check(m.wait_log("the system disk is back", 2), "acilis: ikinci kez geri baglandi")
    time.sleep(1.5)
    rep.check(not lost_screen(m), "acilis: bellek donunce uyari kendiliginden kalkar")
    m.stop()
    rep.check(all(digest(p) == h for p, h in foreign[1].items()), "acilis: oteki disklere tek bayt yazilmadi")


def main():
    if sys.argv[1] == "--bellek":                       # make run-usb: elle denemek için sanal bellek
        make_stick(sys.argv[2], False)
        return
    image, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rep = Report(os.path.join(build, "test-usb.log"))
    make_image(image, fat_lba, build, "telnetd always /disk/fat0/bin/telnetd.elf 23;desktop always /disk/fat0/bin/desktop.elf")
    second = image + ".2"
    shutil.copyfile(image, second)
    sticks = [os.path.join(build, f"usb{i}.img") for i in (1, 2)]
    offsets = [make_stick(p, i == 0) for i, p in enumerate(sticks)]
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), DataHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://{HERE}:{server.server_port}/veri.bin"

    only = sys.argv[5] if len(sys.argv) > 5 else None
    setups = [
        ("ehci", image, test_ehci, [
            "-device", "VGA,vgamem_mb=16,xres=1024,yres=768", "-device", "ich9-usb-ehci1,id=ehci,multifunction=on,addr=1d.7",
            "-device", "ich9-usb-uhci1,masterbus=ehci.0,firstport=0,multifunction=on,addr=1d.0",
            "-device", "ich9-usb-uhci2,masterbus=ehci.0,firstport=2,multifunction=on,addr=1d.1",
            "-device", "ich9-usb-uhci3,masterbus=ehci.0,firstport=4,multifunction=on,addr=1d.2",
            "-drive", f"if=none,id=x1,format=raw,file.locking=off,file={sticks[0]}",
            "-device", "usb-storage,bus=ehci.0,drive=x1,id=bellek", "-device", "usb-mouse,bus=ehci.0",
            "-device", "usb-kbd,bus=ehci.0,usb_version=1"]),
        ("uhci", second, test_uhci, [
            "-vga", "none", "-device", "piix3-usb-uhci,id=uhci", "-device", "usb-hub,bus=uhci.0,port=1,id=hub",
            "-drive", f"if=none,id=x2,format=raw,file.locking=off,file={sticks[1]}",
            "-device", "usb-storage,bus=uhci.0,port=1.1,drive=x2", "-device", "usb-kbd,bus=uhci.0,port=1.2"]),
    ]
    jobs = [(Machine(name, img, build, mem, args), test, i) for i, (name, img, test, args) in enumerate(setups) if only in (None, name)]

    def run(m, test, i):
        try:
            if not rep.check(wait_boot(m.port, m.qemu), f"{m.name}: acilis", f"bkz. {m.serial}"):
                return
            m.wait_log("/disk/usb0 mounted")
            test(rep, m, (sticks[i], offsets[i]), url)
            if i == 0:
                test_mouse(rep, m)
            rep.check(m.qemu.poll() is None, f"{m.name}: testlerden sonra hala calisiyor")
        except (OSError, EOFError) as e:
            rep.check(False, f"{m.name}: test yarida kaldi", f"{type(e).__name__}: {e}")

    threads = [threading.Thread(target=run, args=(m, t, i)) for m, t, i in jobs]
    for th in threads:
        th.start()
    for th in threads:
        th.join()
    if only in (None, "acilis"):                        # tek başına: açılış BIOS'un USB hızına bağlı
        other = os.path.join(build, "usb3.img")
        make_stick(other, True)
        shutil.copyfile(other, other + ".sata")
        shutil.copyfile(image, second)
        make_image(second, fat_lba, build, "telnetd always /disk/fat0/bin/telnetd.elf 23")
        m = Machine("acilis", None, build, mem, [
            "-device", "ich9-usb-ehci1,id=ehci,multifunction=on,addr=1d.7", "-device", "ich9-usb-uhci1,masterbus=ehci.0,firstport=0,multifunction=on,addr=1d.0",
            "-device", "usb-storage,bus=ehci.0,port=1,drive=s,id=sistem,bootindex=1", "-device", "ich9-ahci,id=sata", "-device", "ide-hd,bus=sata.0,drive=o"],
            ["-drive", f"if=none,id=s,format=raw,file.locking=off,file={second}", "-drive", f"if=none,id=o,format=raw,file={other}.sata"])
        jobs.append((m, None, None))
        try:
            if rep.check(wait_boot(m.port, m.qemu), "acilis: USB bellekten acildi", m.log()[-1500:]):
                test_boot(rep, m, second, (other, {p: digest(p) for p in (other, other + ".sata")}))
        except (OSError, EOFError) as e:
            rep.check(False, "acilis: test yarida kaldi", f"{type(e).__name__}: {e}")
    for m, _, _ in jobs:
        m.stop()
        rep.check(not any(x in m.log() for x in ("KERNEL PANIC", "kernel oops", "process fault")), f"{m.name}: panic, oops veya cokme yok",
                  f"bkz. {m.serial}")
    os.unlink(second)
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} USB testi basarili ===")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
