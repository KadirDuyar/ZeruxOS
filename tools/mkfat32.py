#!/usr/bin/env python3
"""ZeruX OS — FAT32 bölüm imajı üretici

Disk üzerindeki yeri: LBA 2048 (Makefile FAT_LBA). Bölüm içi düzen:
  0        önyükleme sektörü (BPB), yedeği 6'da
  1        FSInfo, yedeği 7'de
  32       FAT1        544      FAT2
  1056     veri alanı (cluster 2 = kök dizin), 1 sektör/cluster

Adlar diske verildiği gibi yazılır: 8.3'e sığanlar tek girdide (küçük harf bilgisi
NTRes bitlerinde), ötekiler uzun ad (LFN) girdileriyle. kernel/fs/fat32.c ile aynı kural.
"""

import hashlib
import glob
import io
import os
import re
import struct
import sys

import check_lang
import mkvideo

SECTORS   = 65536                 # 32 MB
RESERVED  = 32
FAT_SIZE  = 512
DATA      = RESERVED + 2 * FAT_SIZE
VOLUME_AT = 2048
EOF       = 0x0FFFFFFF
SHORT_OK  = set("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!#$%&'()-@^_`{}~")


def short_name(name):
    """(11 bayt, NTRes) ya da 8.3'e sığmıyorsa None"""
    base, dot, ext = name.partition(".")
    if not 1 <= len(base) <= 8 or len(ext) > 3 or (dot and not ext) or not set(base + ext) <= SHORT_OK:
        return None
    if any(p != p.upper() and p != p.lower() for p in (base, ext)):
        return None
    nt = (0x08 if base != base.upper() else 0) | (0x10 if ext != ext.upper() else 0)
    return (base.upper().ljust(8) + ext.upper().ljust(3)).encode("ascii"), nt


def entry(raw11, attr, cluster, size, nt=0):
    date = (1 << 5) | 1
    return struct.pack("<11sBBBHHHHHHHI", raw11, attr, nt, 0, 0, date, 0, cluster >> 16, 0, date, cluster & 0xFFFF, size)


def entries(name, used, attr, cluster, size):
    """Bir dosyanın dizin girdileri; used: dizindeki kısa adlar"""
    short = short_name(name)
    if short:
        used.add(short[0])
        return entry(short[0], attr, cluster, size, short[1])
    stem, _, ext = name.rpartition(".") if "." in name[1:] else (name, "", "")
    clean = lambda s: "".join(c.upper() if c in SHORT_OK else "_" for c in s if c not in ". ")
    for i in range(1, 10):
        alias = (f"{clean(stem)[:6]}~{i}".ljust(8) + clean(ext)[:3].ljust(3)).encode("ascii")
        if alias not in used:
            break
    else:
        raise RuntimeError(f"mkfat32.py: '{name}' icin takma ad kalmadi")
    used.add(alias)
    total = 0
    for b in alias:
        total = ((total >> 1) + ((total & 1) << 7) + b) & 0xFF
    raw = name.encode("utf-16-le")
    if len(name.encode()) > 127:
        raise RuntimeError(f"mkfat32.py: ad cok uzun: {name}")
    count = (len(raw) + 25) // 26
    if len(raw) % 26:
        raw = (raw + b"\0\0").ljust(count * 26, b"\xff")
    out = b""
    for n in range(count, 0, -1):
        part = raw[(n - 1) * 26:n * 26]
        out += bytes([n | (0x40 if n == count else 0)]) + part[:10] + bytes([0x0F, 0, total]) + part[10:22] + b"\0\0" + part[22:]
    return out + entry(alias, attr, cluster, size)


class Volume:
    def __init__(self):
        self.data = bytearray(SECTORS * 512)
        self.fat = [0x0FFFFFF8, EOF]
        self.root = self.alloc(4 * 512)              # kök hep cluster 2'dedir

    def alloc(self, size):
        """Ardışık cluster zinciri; ilk cluster'ı döndürür"""
        first, count = len(self.fat), max(1, (size + 511) // 512)
        if first - 2 + count > SECTORS - DATA:
            raise RuntimeError(f"mkfat32.py: disk imaji dolu ({size} bayt sigmiyor); SECTORS degerini artirin")
        self.fat += [first + i + 1 for i in range(count - 1)] + [EOF]
        return first

    def write(self, cluster, data):
        at = (DATA + cluster - 2) * 512
        self.data[at:at + len(data)] = data

    def store(self, tree, parent=0, first=None):
        """tree: {ad: bayt | alt dizin}. Dizinin cluster'ını döndürür."""
        body, used = b"", set()
        room = (2 + sum(1 + (len(n) + 12) // 13 for n in tree)) * 32
        first = first or self.alloc(room)
        for name, item in tree.items():
            if isinstance(item, dict):
                body += entries(name, used, 0x10, self.store(item, 0 if first == self.root else first), 0)
            else:
                cluster = self.alloc(len(item))
                self.write(cluster, item)
                body += entries(name, used, 0x20, cluster, len(item))
        if first != self.root:
            body = entry(b".".ljust(11), 0x10, first, 0) + entry(b"..".ljust(11), 0x10, parent, 0) + body
        elif len(body) > 4 * 512:
            raise RuntimeError("mkfat32.py: kok dizin dolu; Volume icindeki kok boyutunu artirin")
        self.write(first, body)
        return first

    def finish(self):
        bpb = bytearray(512)
        bpb[0:11] = b"\xEB\x58\x90ZERUXOS "
        struct.pack_into("<HBHBHHBHHHII", bpb, 11, 512, 1, RESERVED, 2, 0, 0, 0xF8, 0, 63, 255, VOLUME_AT, SECTORS)
        struct.pack_into("<IHHIHH", bpb, 36, FAT_SIZE, 0, 0, 2, 1, 6)
        struct.pack_into("<BBBI", bpb, 64, 0x80, 0, 0x29, 0x12345678)
        bpb[71:90] = b"ZERUX DISK FAT32   "
        bpb[510:512] = b"\x55\xAA"
        info = bytearray(512)                        # boş alan sayısı "bilinmiyor": açan sistem kendisi sayar
        struct.pack_into("<I", info, 0, 0x41615252)
        struct.pack_into("<III", info, 484, 0x61417272, 0xFFFFFFFF, 0xFFFFFFFF)
        struct.pack_into("<I", info, 508, 0xAA550000)
        for at in (0, 6):
            self.data[at * 512:(at + 2) * 512] = bpb + info
        fat = struct.pack(f"<{len(self.fat)}I", *self.fat)
        for at in (RESERVED, RESERVED + FAT_SIZE):
            self.data[at * 512:at * 512 + len(fat)] = fat
        return self.data


def config_files():
    """/cfg: yalnızca verilen ortam değişkenlerinin dosyaları yazılır (satırlar ';' ile
    ayrılır, ör. ZERUX_BOOT_CFG="test=1;loglevel=debug"). Eksikleri init (services.cfg)
    ilk açılışta kendisi kurar."""
    login = os.environ.get("ZERUX_LOGIN", "")        # "system:parola" ya da yalnız "parola"
    user, sep, password = login.partition(":")
    if not sep:
        user, password = "system", login
    if login and (user != "system" or not password or len(password) > 63 or not login.isascii() or any(c.isspace() for c in login)):
        raise RuntimeError("TELNET_LOGIN 'system:parola' olmali (en fazla 63 ASCII karakter, boslusuz); baska hesaplar ZeruX icinde acilir")
    key = os.environ.get("ZERUX_KEY", "")            # telnet anahtarının dosyası (tools/zx.py yeni)
    key = open(os.path.expanduser(key), encoding="ascii").read().strip() if key else ""
    if key and not re.fullmatch("[0-9a-f]{64}", key):
        raise RuntimeError("TELNET_KEY: dosyada 64 onaltilik hane olmali (python3 tools/zx.py yeni)")
    texts = {
        "boot.cfg": os.environ.get("ZERUX_BOOT_CFG", ""),
        "services.cfg": os.environ.get("ZERUX_SERVICES", ""),
        "uzak.cfg": "TELNET=1;FTP=0" if (login or key) and not os.environ.get("ZERUX_SERVICES") else "",
        "giris.cfg": "OTOMATIK=system" if login else "",      # masaüstü yine parola sormadan açılsın
        "lang.cfg": f"LANG={os.environ['ZERUX_LANG']}" if os.environ.get("ZERUX_LANG") else "",
        "theme.cfg": open("config/theme.cfg", encoding="ascii").read(),
    }
    files = {name: ("\n".join(text.split(";")) + "\n").encode("ascii") for name, text in texts.items() if text}
    files["lang"] = {os.path.basename(p): open(p, "rb").read().replace(b"\r\n", b"\n") for p in glob.glob("user_apps/lang/*.txt")}
    if key:
        files["anahtar"] = {"system": (key + "\n").encode()}
    if login:                                        # biçim: user_apps/libc/hesap.c
        salt = os.urandom(16)
        files["parola"] = {"system": f"1 8192 {salt.hex()} {hashlib.pbkdf2_hmac('sha256', password.encode(), salt, 8192).hex()}\n".encode()}
    return files


def picture(src, max_w, max_h):
    """Kernel resimleri açıp heap'te tutar (en x boy x 4 bayt) ve yeniden ölçeklemez:
    imaja ekranda kullanılacakları boyutta, 8 bit RGB(A) olarak yazılırlar."""
    try:
        from PIL import Image
    except ImportError:
        print(f"  (Pillow yok: {src} kucultulmeden kopyalandi; pip install pillow)")
        return open(src, "rb").read()
    img = Image.open(src).convert("RGBA")
    if img.getchannel("A").getextrema()[0] == 255:
        img = img.convert("RGB")                     # saydamlık yok: açarken daha az bellek
    scale = min(max_w / img.width, max_h / img.height, 1.0)
    if scale < 1.0:
        img = img.resize((max(1, int(img.width * scale)), max(1, int(img.height * scale))), Image.LANCZOS)
    if img.mode == "RGBA":                           # kare tuvale ortala: simge basık görünmesin
        box = Image.new("RGBA", (max_w, max_h), (0, 0, 0, 0))
        box.paste(img, ((max_w - img.width) // 2, (max_h - img.height) // 2))
        img = box
    buf = io.BytesIO()
    img.save(buf, format="PNG", optimize=False)
    return buf.getvalue()


PICTURES = [                                         # görev çubuğu 20x20, masaüstü 64x64
    ("wallpaper.png", "zerux_duvar_kagidi.png", 1024, 768),
    ("boot.png",      "zerux_acilis.png",       1024, 768),
    ("logo.png",      "zerux_logo.png",         28, 28),
    ("terminal.png",  "zerux_terminal.png",     64, 64),
    ("taskmgr.png",   "zerux_gorevler.png",     64, 64),
    ("aurora.png",    "Aurora.png",             64, 64),
    ("explorer.png",  "dosyaYönetici.png",      64, 64),
    ("firewall.png",  "firewall.png",           64, 64),
    ("viewer.png",    "ResimGörüntüleyici.png", 64, 64),
    ("settings.png",  "zerux_ayarlar.png",      64, 64),
    ("music.png",     "zerux_muzik.png",        64, 64),
    ("video.png",     "zerux_video.png",        64, 64),
    ("editor.png",    "zerux_duzenleyici.png",  64, 64),
    ("network.png",   "zerux_ag.png",           64, 64),
    ("shutdown.png",  "Kapat.png",              20, 20),
    ("restart.png",   "YenidenBaşlat.png",      20, 20),
]


def samples():
    """assets/ içindeki büyük resimler: Resim Görüntüleyici'nin açılıştaki klasörü (users/system/pictures)"""
    out = {}
    for p in sorted(glob.glob("assets/*.png")):
        if os.path.getsize(p) < 200000:              # küçükler simge
            continue
        name = os.path.basename(p).lower().translate(str.maketrans("çğıöşü ", "cgiosu-"))
        out[name] = picture(p, 1024, 768)
    return out


def given(name):
    """make MUSIC="a.mp3;b.wav", VIDEO="film.avi": bu bilgisayardaki dosyalar, küçük harfli adlarıyla"""
    files = {}
    for p in filter(None, os.environ.get("ZERUX_" + name, "").split(";")):
        if not os.path.isfile(p):
            sys.exit(f"HATA: {name} dosyasi yok: {p}\n      Dosyayi {os.getcwd()} klasorune koyun ya da tam yolunu yazin")
        files[os.path.basename(p).lower()] = open(p, "rb").read()
    return files


def build():
    # user_apps/bin/*.elf kendiliğinden /bin'e girer: yeni program için burada değişiklik gerekmez
    problems = check_lang.check()                    # çevirisi eksik metinle imaj oluşmaz
    if problems:
        sys.exit("HATA: arayuz metinleri (user_apps/include/lang.h):\n  " + "\n  ".join(problems))
    # Kaynağı silinmiş ya da adı değişmiş programın eski derlemesi imaja girmesin
    source = lambda n: os.path.isfile(f"user_apps/bin/{n}.c") or os.path.isfile(f"user_apps/linux/{n}.c") or glob.glob(f"user_apps/apps/{n}/*.c")
    elfs = [p for p in sorted(glob.glob("user_apps/bin/*.elf")) if source(os.path.basename(p)[:-4])]
    if not elfs:
        print("WARNING: user_apps/bin/ icinde .elf yok; once 'make -C user_apps' calismali")
    root = {
        "bin": {os.path.basename(p): open(p, "rb").read() for p in elfs},
        "cfg": config_files(),
        "welcome.txt": b"Welcome to ZeruX OS.\n",
        "notes.txt": b"This disk is FAT32; Windows and Linux can open it too.\n",
        "index.html": open("web/index.html", "rb").read(),
    }
    demo = os.environ.get("ZERUX_SAMPLES")
    home = {"music": given("MUSIC"), "videos": given("VIDEO"), "pictures": samples() if demo else {}}
    if demo:
        try:
            home["videos"].setdefault("zerux.avi", mkvideo.demo())
        except ImportError:
            print("  (Pillow yok: tanitim videosu konmadi)")
    home["documents"] = {os.path.basename(p): open(p, "rb").read() for p in sorted(glob.glob("user_apps/apps/cc/examples/*.c"))}
    home = {name: files for name, files in home.items() if files}
    if home:
        root["users"] = {"system": home}
    images = root["images"] = {}                     # açılış ekranı, duvar kağıdı ve simgeler
    for name, src, w, h in PICTURES:
        try:
            images[name] = picture(os.path.join("assets", src), w, h)
        except OSError as e:
            print(f"WARNING: {src} okunamadi, atlandi: {e}")
    volume = Volume()
    volume.store(root, first=volume.root)
    for name, item in root.items():
        print(f"  /{name}/  {' '.join(item)}" if isinstance(item, dict) else f"  /{name}  {len(item)} bayt")
    return volume.finish()


if __name__ == "__main__":
    image = build()
    out_path = sys.argv[1] if len(sys.argv) > 1 else "build/fat32_partition.img"
    with open(out_path, "wb") as f:
        f.write(image)
    print(f"Generated FAT32 Partition Image ({len(image)} bytes, {len(image) // 512} sectors).")
