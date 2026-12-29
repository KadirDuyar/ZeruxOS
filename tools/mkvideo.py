#!/usr/bin/env python3
"""ZeruX OS — AVI üretici (MJPEG + PCM): imajdaki tanıtım videosu ve test-video'nun dosyaları.

Tek başına: python3 tools/mkvideo.py cikti.avi
"""
import array
import io
import math
import struct
import sys

W, H, FPS, SECONDS, HZ = 480, 270, 20, 8, 22050
NOTES = (523, 659, 784, 1047, 784, 659, 587, 784, 988, 1175, 988, 784, 523, 659, 784, 1047)        # yarım saniyede bir


def chunk(name, data):
    return name + struct.pack("<I", len(data)) + data + b"\0" * (len(data) & 1)


def avi(images, fps, pcm, hz, quality=80):
    """images: PIL resimleri. pcm: tek kanal S16 (array 'h'); boşsa sessiz video"""
    jpegs = []
    for img in images:
        out = io.BytesIO()
        img.save(out, "JPEG", quality=quality)
        jpegs.append(out.getvalue())
        w, h = img.size
    sound, movi, index = pcm.tobytes(), b"movi", b""
    for i, jpeg in enumerate(jpegs):
        parts = [(b"00dc", jpeg)]
        if sound:
            parts.append((b"01wb", sound[i * hz // fps * 2:(i + 1) * hz // fps * 2]))
        for name, data in parts:
            index += name + struct.pack("<III", 16, len(movi), len(data))
            movi += chunk(name, data)
    vids = chunk(b"strh", struct.pack("<4s4sIIIIIIIIIII", b"vids", b"MJPG", 0, 0, 0, 1, fps, 0, len(jpegs), 0, 0, 0, 0)[:56].ljust(56, b"\0"))
    vids += chunk(b"strf", struct.pack("<IiiHH4sIiiII", 40, w, h, 1, 24, b"MJPG", w * h * 3, 0, 0, 0, 0))
    hdrl = b"hdrl" + chunk(b"avih", struct.pack("<14I", 1000000 // fps, 0, 0, 0x10, len(jpegs), 0, 2 if sound else 1, 0, w, h, 0, 0, 0, 0))
    hdrl += chunk(b"LIST", b"strl" + vids)
    if sound:
        auds = chunk(b"strh", struct.pack("<4s4sIIIIIIIIIII", b"auds", b"", 0, 0, 0, 2, hz * 2, 0, len(sound) // 2, 0, 0, 2, 0)[:56].ljust(56, b"\0"))
        auds += chunk(b"strf", struct.pack("<HHIIHH", 1, 1, hz, hz * 2, 2, 16))
        hdrl += chunk(b"LIST", b"strl" + auds)
    return chunk(b"RIFF", b"AVI " + chunk(b"LIST", hdrl) + chunk(b"LIST", movi) + chunk(b"idx1", index))


def melody():
    out = array.array("h")
    for i in range(SECONDS * HZ):
        at = i % (HZ // 2) / HZ
        f = NOTES[i // (HZ // 2)] * 2 * math.pi * at
        loud = min(1, at * 200) * math.exp(-at * 5) * min(1, (0.5 - at) * 100)
        out.append(int(9000 * loud * (math.sin(f) + 0.3 * math.sin(2 * f))))
    return out


def demo(logo_path="assets/zerux_logo.png"):
    """Her notada bir çubuk parlar: ses ile görüntünün birlikte gittiği gözle görülür"""
    from PIL import Image, ImageDraw
    back = Image.new("RGB", (W, H))
    for y in range(H):
        back.paste((6 + y // 24, 14 + y // 12, 34 + y // 6), (0, y, W, y + 1))
    logo = Image.open(logo_path).convert("RGBA")
    logo.thumbnail((120, 120))
    frames, tones = [], sorted(set(NOTES))
    for n in range(SECONDS * FPS):
        t = n / FPS
        img = back.copy()
        d = ImageDraw.Draw(img)
        for k in range(24):                              # yavaşça kayan yıldızlar
            x, y = (k * 97 + n * (1 + k % 3)) % W, k * 53 % 170
            d.rectangle((x, y, x + 1, y + 1), fill=(90 + k * 5, 130 + k * 4, 200))
        img.paste(logo, ((W - logo.width) // 2, 34 + int(8 * math.sin(t * math.pi))), logo)
        now, since = tones.index(NOTES[int(t * 2)]), t * 2 % 1
        for k in range(len(tones)):
            tall = 12 + int(70 * math.exp(-since * 2.5)) if k == now else 12
            x = W // 2 - len(tones) * 20 + k * 40
            d.rounded_rectangle((x + 4, 250 - tall, x + 36, 250), 4, fill=(90, 200, 255) if k == now else (30, 80, 150))
        d.rectangle((0, H - 6, int(W * t / SECONDS), H), fill=(60, 130, 246))
        frames.append(img)
    return avi(frames, FPS, melody(), HZ)


if __name__ == "__main__":
    with open(sys.argv[1], "wb") as f:
        f.write(demo())
