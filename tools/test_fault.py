#!/usr/bin/env python3
"""make test-fault — kernel'e bilerek hata yaptirir ve ayakta kalip kalmadigini olcer."""
import os, re, subprocess, sys
image, lba, build, mem = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
only = [int(a) for a in sys.argv[5:]] or list(range(1, 13))
bad = 0
for n in only:
    img, log = f"{build}/fault-{n}.img", f"{build}/fault-{n}.log"
    subprocess.run(["cp", image, img], check=True)
    subprocess.run([sys.executable, "tools/mkfat32.py", f"{build}/fat32_fault-{n}.img"], check=True,
                   stdout=subprocess.DEVNULL, env=dict(os.environ, ZERUX_BOOT_CFG=f"inject={n}"))
    subprocess.run(["dd", f"if={build}/fat32_fault-{n}.img", f"of={img}", "bs=512", f"seek={lba}", "conv=notrunc", "status=none"], check=True)
    os.remove(f"{build}/fat32_fault-{n}.img")
    if os.path.exists(log): os.remove(log)
    cmd = [os.environ.get("ZERUX_QEMU", "qemu-system-i386"), "-drive", f"format=raw,file={img}", "-m", mem, "-smp", "4", "-no-reboot", "-display", "none",
           "-monitor", "none", "-device", "VGA,vgamem_mb=16,xres=1024,yres=768", "-serial", f"file:{log}", "-netdev", "user,id=n1",
           "-device", "rtl8139,netdev=n1", "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04"]
    hung = False
    try: subprocess.run(cmd, timeout=90 if n == 9 else 300 if n == 10 else 30, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except subprocess.TimeoutExpired: hung = True
    os.remove(img)
    out = open(log, errors="replace").read() if os.path.exists(log) else ""
    if n in (9, 10):
        print("\n".join(re.findall(r"(?:VERIM|FUZZ) .*", out)))
        if n == 10: print(f"     kernel oops: {out.count('*** kernel oops')}, panic: {out.count('*** KERNEL PANIC')}, kilitlendi: {'evet' if hung else 'hayir'}")
        grow = re.search(r"heap artisi=(-?\d+)", out)
        bad += "BITTI" not in out or "*** kernel oops" in out or (grow is not None and int(grow.group(1)) > 0)
        continue
    name = re.search(rf"INJECT {n} BASLA: (.*)", out)
    res = re.search(rf"INJECT {n} SONUC: (.*)", out)
    line = res.group(1) if res else ("KERNEL PANIC" if "KERNEL PANIC" in out else "DONDU" if hung else "YENIDEN BASLADI (raporsuz)")
    bad += not line.startswith("SAGLAM")
    print(f"[{n}] {name.group(1).strip() if name else '?':34s} {line}")
sys.exit(1 if bad else 0)
