#!/usr/bin/env python3
"""ZeruX OS — çalışan bir ZeruX'ta telnet üzerinden, parolasız (anahtarla) komut çalıştırır.

  zx.py yeni                            ~/.zerux/anahtar dosyasını üretir (varsa dokunmaz)
  zx.py <adres[:port]> komut [komut...] komutları sırayla çalıştırır, çıktılarını yazar
  zx.py <adres[:port]> --bekle [sn]     makine açılıp giriş kabul edene kadar bekler

Seçenekler (adresten önce): --sure SN   tek komutun en uzun süresi (varsayılan 60)
Anahtar başka dosyadaysa: ZERUX_KEY=dosya. Çıkış kodu: 0, 1 komut bitmedi, 2 bağlanamadı ya da giremedi.
"""
import hashlib
import hmac
import os
import secrets
import socket
import sys
import time

import test_net

KEY = os.path.expanduser(os.environ.get("ZERUX_KEY") or "~/.zerux/anahtar")
PROMPT = "system@zerux:/# "


def read_key():
    with open(KEY, encoding="ascii") as f:
        return bytes.fromhex(f.read().strip())


def new_key():
    os.makedirs(os.path.dirname(KEY), mode=0o700, exist_ok=True)
    try:
        fd = os.open(KEY, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError:
        print(f"{KEY} zaten var, degismedi")
        return
    with os.fdopen(fd, "w") as f:
        f.write(secrets.token_hex(32) + "\n")
    print(f"{KEY} uretildi; imaja koymak icin: make TELNET_KEY={KEY}")


def answer(key, user, nonce):
    return hmac.new(key, f"zerux-telnet:{user}:{nonce}".encode(), hashlib.sha256).hexdigest()


def login(host, port, key, timeout=10):
    """Açık oturum | None"""
    test_net.HOST = host
    t = test_net.Telnet(port, timeout=timeout)
    if t.expect("login: ", timeout) or t.expect("kullanıcı: ", 1):
        t.send("key:system\r\n")
        if t.expect("challenge: ", timeout):
            nonce = (t.expect("\n", timeout) or "").strip()
            if t.expect("response: ", timeout):
                t.send(answer(key, "system", nonce) + "\r\n")
                t.prompt = PROMPT
                if t.expect(PROMPT, timeout):
                    return t
    t.close()
    return None


def main():
    args, limit = sys.argv[1:], 60.0
    if args == ["yeni"]:
        return new_key()
    if args[:1] == ["--sure"] and len(args) > 1:
        limit, args = float(args[1]), args[2:]
    if len(args) < 2:
        sys.exit(__doc__)
    host, _, port = args[0].partition(":")
    port, key = int(port or 23), read_key()
    wait = float(args[2]) if args[1] == "--bekle" and len(args) > 2 else 120.0 if args[1] == "--bekle" else 0.0
    end, t = time.monotonic() + wait, None
    while True:
        try:
            t = login(host, port, key)
            why = "anahtar kabul edilmedi"
        except OSError as e:
            why = str(e)
        if t or time.monotonic() >= end:
            break
        time.sleep(2)
    if not t:
        print(f"zx: {args[0]}: {why}", file=sys.stderr)
        return 2
    if args[1] == "--bekle":
        print("hazir")
    else:
        for line in args[1:]:
            t.send(line + "\r\n")
            out = t.expect(PROMPT, limit)
            text = (out if out is not None else t.text).replace("\r", "")
            print(text.split("\n", 1)[-1].removesuffix(PROMPT), end="", flush=True)
            if out is None:
                print(f"\nzx: '{line}' {'baglanti koptu' if t.closed else f'{limit:.0f} saniyede bitmedi'}", file=sys.stderr)
                return 1
    t.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
