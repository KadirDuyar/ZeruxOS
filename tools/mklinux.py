#!/usr/bin/env python3
"""ZeruX OS — imaja Linux bölümü ekler: make LINUX_ROOT=klasor [LINUX_MB=boy]

Kullanım: mklinux.py <disk imajı> <klasör> [boy MB]

İkinci bölüm (tür 0x83) FAT32'nin hemen arkasına, ext2 olarak yazılır ve klasörün içindekilerle
dolar (mke2fs -d; root yetkisi gerekmez). ZeruX onu /linux olarak bağlar (kernel/drivers/disk.c).
Boy verilmezse içindekilere göre seçilir, yazmak için de yer kalır.
"""
import os
import shutil
import struct
import subprocess
import sys

MB = 1 << 20


def needed_mb(root):
    """Dosyalar 4 KB'a yuvarlanır; dörtte bir ve 64 MB boş yer"""
    total = files = 0
    for folder, dirs, names in os.walk(root):
        files += len(dirs) + len(names)
        for n in names:
            total += (os.lstat(os.path.join(folder, n)).st_size + 4095) // 4096 * 4096
    return (total + files * 1024) * 5 // 4 // MB + 64


def add_partition(image, size_mb):
    """Bölüm tablosunun ikinci kaydını yazar; başlangıcı (bayt) döner"""
    with open(image, "r+b") as f:
        f.seek(446)
        table = f.read(66)
        start, count = struct.unpack_from("<II", table, 8)
        if table[64:] != b"\x55\xAA" or not count or table[16 + 4] not in (0, 0x83):
            raise SystemExit(f"{image}: bolum tablosu beklenen gibi degil")
        first = (start + count + 2047) // 2048 * 2048
        f.seek(446 + 16)
        f.write(struct.pack("<B3sB3sII", 0, b"\xFE\xFF\xFF", 0x83, b"\xFE\xFF\xFF", first, size_mb * 2048))
        f.truncate(first * 512 + size_mb * MB)
    return first * 512


def make_ext2(image, offset, size_mb, root=None, *options):
    """offset'e ext2 kurar; root verilirse içine kopyalar"""
    tool = shutil.which("mke2fs", path=os.environ.get("PATH", "") + ":/sbin:/usr/sbin")
    if not tool:
        raise SystemExit("mke2fs yok: e2fsprogs paketini kurun")
    subprocess.run([tool, "-q", "-F", "-t", "ext2", "-L", "linux", "-E", f"offset={offset},root_owner=0:0", *options,
                    *(["-d", root] if root else []), image, f"{size_mb}M"], check=True)


def main():
    image, root = sys.argv[1], sys.argv[2]
    if not os.path.isdir(root):
        raise SystemExit(f"LINUX_ROOT={root}: klasor yok")
    size = int(sys.argv[3]) if len(sys.argv) > 3 else needed_mb(root)
    make_ext2(image, add_partition(image, size), size, root)
    print(f"[OK]  {image}: Linux bolumu {size} MB ({root})")


if __name__ == "__main__":
    main()
