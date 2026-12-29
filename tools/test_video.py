#!/usr/bin/env python3
"""
ZeruX OS — "make test-video": Video programı.

Kullanım: test_video.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

10 saniyelik video: her saniyenin rengi ve sesinin perdesi ayrıdır. Renkler QEMU'nun ekranından, ses QEMU'nun
yazdığı dosyadan ölçülür: sıra, hız, sarma, duraklatma, tam ekran. Sonuçlar: build/test-video-sonuc.log
"""
import array
import math
import os
import sys
import time

from PIL import Image

import mkvideo
from test_ekran import Machine
from test_net import PASSWORD, Report, Telnet, wait_boot
from test_ses import RATE, segments, tone, wav

COLORS = [(210, 30, 30), (30, 190, 30), (30, 30, 210), (220, 220, 30), (30, 210, 210),
          (210, 30, 210), (240, 240, 240), (120, 120, 120), (240, 130, 20), (90, 20, 120)]
FPS, HZ = 10, 16000
VIDEO = "/disk/fat0/users/system/videos/renk.avi"


def make(path):
    frames = []
    for i in range(len(COLORS) * FPS):
        img = Image.new("RGB", (320, 240), COLORS[i // FPS])
        img.paste(Image.effect_noise((320, 40), 60).convert("RGB"), (0, 0))      # gerçek görüntü gibi açması zor bir şerit
        frames.append(img)
    pcm = array.array("h", [int(8000 * math.sin(2 * math.pi * (400 + 100 * (i // HZ)) * i / HZ)) for i in range(len(COLORS) * HZ)])
    with open(path, "wb") as f:
        f.write(mkvideo.avi(frames, FPS, pcm, HZ))


def color(m):
    """Ekranın ortasındaki rengin sırası; hiçbiri değilse -1"""
    w, h, p = m.screen()
    at = ((h // 2 + 40) * w + w // 2 + 60) * 3                            # tam ortada fare imleci durur
    far = [max(abs(a - b) for a, b in zip(p[at:at + 3], c)) for c in COLORS]
    return far.index(min(far)) if min(far) < 20 else -1


def watch(m, seconds):
    """[(renk, ilk görüldüğü an)]"""
    seen, end = [], time.monotonic() + seconds
    while time.monotonic() < end:
        c = color(m)
        if not seen or seen[-1][0] != c:
            seen.append((c, time.monotonic()))
        time.sleep(0.03)
    return seen


def run(rep, m, out):
    if not rep.check(wait_boot(m.port, m.qemu), "acilis", f"bkz. {m.serial}"):
        return
    t = Telnet(m.port)
    if not rep.check(t.login(PASSWORD), "telnet girisi"):
        return
    time.sleep(4)                                                        # açılış sesi bitsin
    text = t.command(f"video speed {VIDEO}", 60)
    rep.check("100 frames" in text and " 0 damaged" in text, "butun kareler acildi: " + text.strip().split("\n")[-2][:110], repr(text))

    t.send(f"video {VIDEO}\r\n")
    end = time.monotonic() + 5
    while color(m) < 0 and time.monotonic() < end:                       # pencere açılmadan basılan tuş ona gitmez
        time.sleep(0.05)
    m.ask("sendkey f")
    seen = watch(m, 13)
    seen = [x for x in seen if x[0] >= 0]                                # tam ekrana geçerken bir an masaüstü görünür
    seen = [x for k, x in enumerate(seen) if k == 0 or x[0] != seen[k - 1][0]]
    order = [c for c, _ in seen]
    if rep.check(order == list(range(10)), "her saniyenin rengi sirayla goruldu", str(order)):
        at = [when for c, when in seen if c > 0]
        steps = [b - a for a, b in zip(at, at[1:])]
        rep.check(all(0.7 < s < 1.3 for s in steps) and abs(at[-1] - at[0] - 8) < 0.4, f"gercek hizinda oynar: 8 sn'lik bolum {at[-1] - at[0]:.2f} sn", str(steps))
    w, h, p = m.screen()
    edge = [p[(y * w + x) * 3:][:3] for x, y in ((3, h // 2), (w - 4, h // 2), (w // 2, 160))]
    rep.check(all(max(abs(a - b) for a, b in zip(e, COLORS[9])) < 20 for e in edge), "tam ekran kenardan kenara; bitince son kare kalir", repr(edge))

    m.ask("sendkey spc")                                                 # bitmiş video baştan başlar
    time.sleep(1.5)
    m.ask("sendkey spc")
    time.sleep(1)
    here = color(m)
    time.sleep(2)
    rep.check(here in (0, 1, 2) and color(m) == here, "bitince bosluk bastan baslatir, ikinci bosluk duraklatir", str(here))
    m.ask("sendkey right")
    time.sleep(1)
    rep.check(color(m) == here + 5, "sag ok 5 saniye ileri sarar", f"{here} -> {color(m)}")
    m.ask("sendkey left")
    time.sleep(1)
    rep.check(color(m) == here, "sol ok 5 saniye geri sarar", str(color(m)))
    m.ask("sendkey esc")
    time.sleep(1)
    small = m.screen()[2]
    rep.check(color(m) == here and small[3 * 3 + (h // 2) * w * 3:][:3] != p[3 * 3 + (h // 2) * w * 3:][:3], "Esc tam ekrandan cikarir")
    m.ask("sendkey esc")
    rep.check(t.expect("zerux:/# ", 10) is not None, "ikinci Esc programi kapatir")
    rep.check(" 0 late writes" in t.command("sound"), "ses hic kesilmedi")
    t.close()
    m.qemu.terminate()
    m.qemu.wait(10)

    s = wav(out)
    long = [x for x in segments(s) if x[1] - x[0] > 9 * RATE]
    if rep.check(len(long) == 1 and abs((long[0][1] - long[0][0]) / RATE - 10) < 0.2, "videonun sesi bastan sona, kesintisiz",
                 str([round((b - a) / RATE, 2) for a, b in segments(s)])):
        start = long[0][0]
        found = [tone(s[start + int((k + 0.2) * RATE):start + int((k + 0.8) * RATE)])[0] for k in range(10)]
        rep.check(all(abs(f - 400 - 100 * k) < 2 for k, f in enumerate(found)), "her saniyenin sesi dogru perdede", str([round(f) for f in found]))


def main():
    base, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rep = Report(os.path.join(build, "test-video-sonuc.log"))
    video, out = os.path.join(build, "renk.avi"), os.path.join(build, "test-video.wav")
    make(video)
    m = Machine("video", base, fat_lba, build, mem, ["-audiodev", f"wav,id=ses,path={out},out.frequency={RATE}", "-device", "intel-hda", "-device", "hda-output,audiodev=ses"],
                ZERUX_VIDEO=video)
    try:
        run(rep, m, out)
        rep.check(not any(x in m.log() for x in ("KERNEL PANIC", "kernel oops", "process fault")), "panic, oops veya cokme yok", f"bkz. {m.serial}")
    except Exception as e:                                               # noqa: BLE001
        rep.check(False, "test yarida kaldi", repr(e))
    finally:
        m.stop()
        os.unlink(base)
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} video testi basarili ===")
    sys.exit(1 if rep.failed else 0)


if __name__ == "__main__":
    main()
