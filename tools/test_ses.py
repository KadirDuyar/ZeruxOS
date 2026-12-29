#!/usr/bin/env python3
"""
ZeruX OS — "make test-ses": ses kütüphanesi ve HD Audio sürücüsü.

Kullanım: test_ses.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

Bu bilgisayarda (gcc, ASan + UBSan): libsound testleri, bozuk dosyalar, codec katmanı bir ALC662 modeline karşı.
QEMU'da iki makine aynı anda:
  komut   intel-hda: açılış sesi, 'ses' ve 'sound' komutları, aynı anda çalan iki program, çalarken öldürülen program
  muzik   hedef makine gibi q35 + ich9-intel-hda: masaüstü açılırken Müzik uygulaması MP3 çalar, sonra kapat düğmesi
QEMU sesi hoparlöre değil dosyaya yazar; dosyadaki ses ölçülür ve bu bilgisayarda üretilenle karşılaştırılır.
"""
import array
import glob
import math
import os
import re
import shutil
import subprocess
import sys
import threading
import time

from test_net import PASSWORD, Report, Telnet, make_image, wait_boot
from test_usb import Machine

RATE = 48000
FUZZ_JOBS, FUZZ_ROUNDS = 2, 1000
TELNETD = "telnetd always /disk/fat0/bin/telnetd.elf 23"
MP3 = "/disk/fat0/users/system/music/ton.mp3"          # 880 Hz, 2 sn, 44100 Hz


def wav(path):
    """Sol kanal. QEMU başlıktaki boyu kapanırken yazar: dosyanın sonuna kadar okunur"""
    with open(path, "rb") as f:
        raw = f.read()
    return array.array("h", raw[44:44 + (len(raw) - 44) // 4 * 4])[::2]


def segments(s, gap=5000, level=12):
    """En az 0,1 sn sessizlikle ayrılmış sesler [(baş, son)]"""
    out, start, last = [], None, 0
    for i, v in enumerate(s):
        if abs(v) > level:
            if start is None:
                start = i
            elif i - last > gap:
                out.append((start, last + 1))
                start = i
            last = i
    return out + ([(start, last + 1)] if start is not None else [])


def difference(part, ref):
    """İki sesi hizalar; en büyük örnek farkı"""
    first = next(i for i, v in enumerate(ref) if abs(v) > 12)
    return min(max((abs(a - b) for a, b in zip(part, ref[max(first + k, 0):])), default=99999) for k in range(-8, 9))


QEMU_DROP = 2048        # bilgisayar yetişemeyince QEMU'nun sanal kartı tamponunu (8192 bayt) atar


def dropped(part, ref, trace):
    """QEMU'nun attığını kendi izinde söylediği tek tampon dışında ses aynı mı"""
    with open(trace, errors="replace") as f:
        if "hda_audio_overrun" not in f.read():
            return False
    ref = ref[next(i for i, v in enumerate(ref) if abs(v) > 12):]
    at = next((i for i, (a, b) in enumerate(zip(part, ref)) if abs(a - b) > 8), len(part))
    rest = ref[at + QEMU_DROP:]
    return len(rest) > RATE // 10 and all(abs(a - b) <= 8 for a, b in zip(part[at:], rest)) and abs(len(part) - at - len(rest)) < 1000


def tone(x):
    """(frekans, genlik, gürültü dB)"""
    ups = [i + x[i] / (x[i] - x[i + 1]) for i in range(len(x) - 1) if x[i] < 0 <= x[i + 1]]
    f = (len(ups) - 1) * RATE / (ups[-1] - ups[0])
    n, w = len(x), 2 * math.pi * f / RATE
    a = 2 / n * sum(v * math.sin(w * i) for i, v in enumerate(x))
    b = 2 / n * sum(v * math.cos(w * i) for i, v in enumerate(x))
    e = sum((v - a * math.sin(w * i) - b * math.cos(w * i)) ** 2 for i, v in enumerate(x)) / n
    return f, math.hypot(a, b), 10 * math.log10(e / ((a * a + b * b) / 2))


def check_tone(rep, s, seg, what):
    a, b = seg
    if b - a < RATE:
        return rep.check(False, what, f"{(b - a) / RATE:.2f} sn")
    f, amp, noise = tone(s[a + 4800:b - 4800])
    return rep.check(abs(f - 880) < 0.5 and noise < -45 and abs((b - a) / RATE - 2) < 0.1,
                     f"{what}: {f:.1f} Hz, bozulma {noise:.0f} dB, {(b - a) / RATE:.2f} sn", f"genlik {amp:.0f}")


# ── Bu bilgisayarda ──────────────────────────────────────────────────────────

def host_tests(rep, work, ready):
    cc = ["gcc", "-g", "-O1", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    lib = [p for p in sorted(glob.glob("user_apps/libsound/*.c")) if not p.endswith("zs_play.c")]
    exe, codec = os.path.join(work, "test_lib"), os.path.join(work, "test_codec")
    builds = [subprocess.Popen([*cc, "-idirafter", "user_apps/include", "tools/ses/test_lib.c", *lib, "-lm", "-o", exe]),
              subprocess.Popen([*cc, "-Ikernel/include", "tools/ses/test_codec.c", "kernel/drivers/hda_codec.c", "-o", codec])]
    built = [p.wait() == 0 for p in builds]
    if built[0]:
        subprocess.run([exe, "sfx", work], stdout=subprocess.DEVNULL, check=False)
    ready.set()
    if not rep.check(all(built), "bilgisayar: testler derlendi"):
        return
    # BIOS'un jak bilgisi yazmadığı kart: bütün jaklar "kullanılmıyor"
    bare = os.path.join(work, "alc662_bos.txt")
    with open("tools/ses/alc662.txt", encoding="ascii") as src, open(bare, "w", encoding="ascii") as dst:
        dst.write(re.sub(r"Pin Default 0x\w+", "Pin Default 0x411111f0", src.read()))
    jobs = [("kutuphane", [exe]), ("ALC662 modeli", [codec, "tools/ses/alc662.txt", bare])]
    jobs += [(f"bozuk dosyalar {i + 1}", [exe, "fuzz", str(FUZZ_ROUNDS), str(i + 1), "tools/ses/ton.mp3", os.path.join(work, "click.wav")])
             for i in range(FUZZ_JOBS)]
    procs = [(name, subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)) for name, cmd in jobs]
    for name, p in procs:
        out = p.communicate()[0]
        n = out.count("[PASS]")
        rep.check(p.returncode == 0 and n > 0 and "[FAIL]" not in out, f"bilgisayar: {name}, {n} denetim", out[-1500:])


# ── QEMU'da ──────────────────────────────────────────────────────────────────

def test_commands(rep, m, out, work):
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "komut: telnet girisi"):
        return
    time.sleep(4)                                       # açılış sesi bitsin
    text = t.command("sound")
    rep.check("QEMU HDA" in text and "output 0" in text and " 0 late writes" in text, "komut: 'sound' aygiti gosteriyor, acilis sesi gecikmedi", repr(text))
    text = t.command(f"play {MP3} 100", 20)
    rep.check("MP3, 44100 Hz" in text, "komut: MP3 acildi", repr(text))
    time.sleep(1)

    other = Telnet(m.port)
    other.login(PASSWORD)
    other.send(f"play {MP3} 100\r\n")
    other.expect("Hz", 10)
    time.sleep(0.5)
    t.command("play notify 100", 20)
    text = other.expect("zerux:/# ", 10)
    rep.check(text is not None, "komut: MP3 calarken sistem sesi de calindi")
    time.sleep(1)
    other.send(f"play {MP3} 100\r\n")
    other.expect("Hz", 10)
    time.sleep(0.5)
    for _ in range(4):                                                   # klogd saniyede bir bakar
        log = t.command("cat /disk/fat0/var/log/sound.log")
        if "=== playing" in log:
            break
        time.sleep(0.5)
    rep.check(re.search(r"=== playing.*dma: running", log, re.S), "komut: ses calarken kartin dokumu sound.log'a yazildi", log[-300:])
    pid = re.search(r"PID: (\d+)\s+Name: play\.elf\s+State: (?!ZOMBIE)", t.command("cat /live/tasks"))
    if rep.check(pid is not None, "komut: calan program gorev listesinde"):
        t.command(f"kill {pid.group(1)}")
    other.close()
    time.sleep(1.5)
    t.command("play notify 100", 20)
    time.sleep(1)
    rep.check("volume 50" in t.command("sound 50"), "komut: genel ses duzeyi 50")
    t.command("play notify 100", 20)
    time.sleep(1)
    rep.check("muted" in t.command("sound mute"), "komut: sessiz")
    t.command("play notify 100", 20)
    time.sleep(3)                                       # masaüstü değişikliği bir saniye sonra saklar
    text = t.command("cat /disk/fat0/cfg/sound.cfg")
    rep.check("volume 50" in text and "mute 1" in text, "komut: ses duzeyi sonraki acilis icin saklandi", repr(text))
    rep.check(" 0 late writes" in t.command("sound"), "komut: hicbir ses kesilmedi")
    for _ in range(25):                                                  # açılıştan 20 sn sonra yazılır
        log = t.command("cat /disk/fat0/var/log/hardware.log")
        if "--- ifconfig" in log:
            break
        time.sleep(1)
    rep.check(all(x in log for x in ("--- version", "--- lspci", "8086:", "--- lsusb", "--- lsblk", "--- ifconfig")), "log: donanim listesi hardware.log'a yazildi", log[-300:])
    t.close()
    time.sleep(1)
    m.stop()

    s = wav(out)
    seg = [x for x in segments(s) if x[1] - x[0] > 2400]
    if not rep.check(len(seg) == 6, "komut: kayitta beklenen 6 ses var, sessizde calinan duyulmuyor", str([round((b - a) / RATE, 2) for a, b in seg])):
        return
    for k, name, gain, what in ((0, "startup", 32768, "ornek ornek ayni"), (4, "notify", 32768, "ornek ornek ayni"),
                                (5, "notify", 8192, "ses 50 iken dortte bir genlikte")):
        part, ref = s[seg[k][0]:seg[k][1]], [v * gain >> 15 for v in wav(os.path.join(work, name + ".wav"))]
        d = difference(part, ref)
        drop = d > 8 and dropped(part, ref, out + ".iz")
        rep.check(d <= 8 or drop, f"komut: '{name}' {what} " + ("(QEMU bir tampon atti, gerisi ayni)" if drop else f"(en buyuk fark {d})"))
    check_tone(rep, s, seg[1], "komut: MP3")
    # Aynı MP3, üstünde sistem sesi: fark, tek başına çalınan sistem sesinin aynısı olmalı
    alone, both = (s[seg[k][0]:seg[k][1]] for k in (1, 2))
    rest = array.array("h", [max(-32768, min(32767, b - a)) for a, b in zip(alone, both)])
    over = [x for x in segments(rest) if x[1] - x[0] > 2400]
    d = difference(rest[over[0][0]:over[0][1]], wav(os.path.join(work, "notify.wav"))) if len(over) == 1 else -1
    rep.check(0 <= d <= 8 and abs(len(both) - len(alone)) < 100, f"komut: MP3 ve sistem sesi birlikte duyuluyor (en buyuk fark {d})",
              f"{[(a, b) for a, b in over]}, {len(alone)} / {len(both)} kare")
    rep.check((seg[3][1] - seg[3][0]) / RATE < 1.95, "komut: oldurulen program sustu",
              f"{(seg[3][1] - seg[3][0]) / RATE:.2f} sn")


def test_music(rep, m, out, work):
    rep.check(m.wait_log("muzik started", 1, 30), "muzik: uygulama acilista basladi")
    time.sleep(6)
    for _ in range(12):                                 # imleç sol üst köşeye
        m.monitor("mouse_move -100 -100")
    for _ in range(10):                                 # üst çubuktaki kapat düğmesi: 1002, 18
        m.monitor("mouse_move 100 0")
    m.monitor("mouse_move 2 18")
    for _ in range(2):                                  # ilk tık onay ister
        time.sleep(0.4)
        m.monitor("mouse_button 1")
        time.sleep(0.2)
        m.mon.sendall(b"mouse_button 0\n")              # makine kapanabilir: yanıt beklenmez
    try:
        m.qemu.wait(15)
    except subprocess.TimeoutExpired:
        pass
    rep.check(m.qemu.poll() is not None, "muzik: kapat dugmesi bilgisayari kapatti")
    m.stop()
    s = wav(out)
    seg = [x for x in segments(s) if x[1] - x[0] > 2400]
    if rep.check(len(seg) == 2, "muzik: MP3 ve kapanis sesi, ikisi de kesintisiz", str([round((b - a) / RATE, 2) for a, b in seg])):
        check_tone(rep, s, seg[0], "muzik: MP3")
        ref = [v * 20971 >> 15 for v in wav(os.path.join(work, "shutdown.wav"))]            # ses düzeyi 80: x 0,64
        d = difference(s[seg[1][0]:seg[1][1]], ref)
        rep.check(d <= 8, f"muzik: kapanis sesi sonuna kadar caldi (en buyuk fark {d})")


def test_panel(rep, m, t):
    """Ağ panelinden açılan Ayarlar da sesi değiştirebilmeli: panelin yetkisiyle sınırlı kalmamalı"""
    time.sleep(3)
    for x, y in ((796, 18), (928, 343)):                # üst çubukta ağ simgesi, panelde "Ağ ayarları"
        for _ in range(12):
            m.monitor("mouse_move -100 -100")
        for _ in range(x // 100):
            m.monitor("mouse_move 100 0")
        for _ in range(y // 100):
            m.monitor("mouse_move 0 100")
        m.monitor(f"mouse_move {x % 100} {y % 100}")
        m.monitor("mouse_button 1")
        time.sleep(0.2)
        m.monitor("mouse_button 0")
        time.sleep(2)
    rep.check("settings.elf" in t.command("cat /live/tasks"), "panel: 'Ag ayarlari' Ayarlar'i acti")
    for key in ("down", "right"):                       # Ses bölümü, düzey +5 (sessizi de kaldırır)
        m.monitor("sendkey " + key)
        time.sleep(0.5)
    text = t.command("cat /live/sound")
    rep.check('"volume":55, "mute":0' in text and "refused" not in m.log(), "panel: oradan acilan Ayarlar sesi degistiriyor", repr(text))


def main():
    image, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rep = Report(os.path.join(build, "test-ses.log"))
    work = os.path.join(build, "ses")
    os.makedirs(work, exist_ok=True)
    os.environ["ZERUX_MUSIC"] = "tools/ses/ton.mp3"
    second = image + ".2"
    shutil.copyfile(image, second)
    make_image(image, fat_lba, build, f"{TELNETD};sound once /disk/fat0/bin/play.elf startup 100")
    make_image(second, fat_lba, build, f"{TELNETD};muzik once /disk/fat0/bin/music.elf {MP3}")

    ready = threading.Event()
    host = threading.Thread(target=host_tests, args=(rep, work, ready))
    host.start()
    outs = [os.path.join(work, f"cikis_{n}.wav") for n in ("komut", "muzik")]
    sound = [["-audiodev", f"wav,id=ses,path={o},out.frequency={RATE}", "-device", d, "-device", "hda-output,audiodev=ses",
              "-trace", "enable=hda_audio_overrun", "-D", o + ".iz"]
             for o, d in zip(outs, ("intel-hda", "ich9-intel-hda"))]
    host.join()                                         # ses gerçek zamanlıdır: işlemci QEMU'lara kalsın
    machines = [Machine("komut", image, build, mem, sound[0], None, "ses"),
                Machine("muzik", second, build, mem, sound[1], ["-machine", "q35", "-drive", f"format=raw,file={second}"], "ses")]
    tests = [lambda m: test_commands(rep, m, outs[0], work), lambda m: test_music(rep, m, outs[1], work)]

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
    for m in machines:
        m.stop()
        rep.check(not any(x in m.log() for x in ("KERNEL PANIC", "kernel oops", "process fault")), f"{m.name}: panic, oops veya cokme yok",
                  f"bkz. {m.serial}")
    os.unlink(second)

    again = Machine("yeniden", image, build, mem, ["-audiodev", "none,id=ses", "-device", "intel-hda", "-device", "hda-output,audiodev=ses"], None, "ses")
    try:                                                # aynı disk: 'komut' makinesinin bıraktığı düzey
        t = Telnet(again.port) if wait_boot(again.port, again.qemu) else None
        text = t.command("cat /live/sound") if t and t.login(PASSWORD) else ""
        rep.check('"volume":50, "mute":1' in text, "yeniden: ses duzeyi yeniden acilista korundu", repr(text))
        if text:
            test_panel(rep, again, t)
    finally:
        again.stop()
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} ses testi basarili ===")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
