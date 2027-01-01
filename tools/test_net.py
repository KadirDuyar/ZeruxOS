#!/usr/bin/env python3
"""
ZeruX OS — "make test-net": ZeruX'a dışarıdan bağlanan ağ testi.

Kullanım: test_net.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

systest ağı ZeruX'un içinden (127.0.0.1) dener. Bu betik ise gerçek yolu kullanır:
bu bilgisayar -> QEMU ağ kartı -> sürücü -> TCP/IP -> servis. Telnet için küçük bir
istemci, FTP için Python'un standart ftplib istemcisi kullanılır.

Her sonuç ekrana ve build/test-net.log dosyasına [PASS]/[FAIL] olarak yazılır.
Çıkış kodu: 0 = hepsi geçti.
"""
import ftplib
import http.server
import io
import os
import re
import secrets
import socket
import subprocess
import sys
import threading
import time

import run_logged

USER = "system"
PASSWORD = secrets.token_hex(8)       # her çalıştırmada farklı, yalnızca bu imajda
HOST = "127.0.0.1"                    # ZeruX'a bağlanılan adres (test_lan.py değiştirir)
HERE = "10.0.2.2"                     # ZeruX'un bu bilgisayarı gördüğü adres
LISTEN = "127.0.0.1"                  # bu bilgisayardaki sunucuların dinlediği adres
FTP_DATA_PORT = 2122                  # ftp_common.h; EPSV aynı numarayı bildirir
BOOT_TIMEOUT = 120

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240


class Report:
    def __init__(self, path):
        self.file = open(path, "w", encoding="utf-8")
        self.passed = self.failed = 0

    def line(self, text):
        print(text, flush=True)
        self.file.write(text + "\n")
        self.file.flush()

    def check(self, ok, what, detail=""):
        if ok:
            self.passed += 1
        else:
            self.failed += 1
        self.line(f"[{'PASS' if ok else 'FAIL'}] {what}")
        if not ok and detail:
            self.line(f"       {detail}")
        return ok


class Telnet:
    """Linux telnet istemcisi gibi davranır: açılışta seçenek önerir, IAC'leri ayıklar."""

    def __init__(self, port, timeout=10):
        self.sock = socket.create_connection((HOST, port), timeout=timeout)
        self.raw, self.text, self.options, self.closed = b"", "", [], False
        # WILL TTYPE, WILL NAWS, WILL LINEMODE, DO STATUS + bir alt pazarlık (pencere boyutu)
        self.sock.sendall(bytes([IAC, WILL, 24, IAC, WILL, 31, IAC, WILL, 34, IAC, DO, 5,
                                 IAC, SB, 31, 0, 80, 0, 24, IAC, SE]))

    def _parse(self):
        out, i, raw = bytearray(), 0, self.raw
        while i < len(raw):
            if raw[i] != IAC:
                out.append(raw[i])
                i += 1
            elif i + 1 < len(raw) and raw[i + 1] == IAC:
                out.append(IAC)
                i += 2
            elif i + 2 < len(raw):
                self.options.append((raw[i + 1], raw[i + 2]))
                i += 3
            else:
                break
        self.raw = raw[i:]
        self.text += out.decode("utf-8", "replace")

    def expect(self, needle, timeout=10):
        """needle'a kadar olan metni (dahil) döndürür; gelmezse None."""
        end = time.monotonic() + timeout
        while needle not in self.text:
            left = end - time.monotonic()
            if left <= 0 or self.closed:
                return None
            self.sock.settimeout(left)
            try:
                data = self.sock.recv(4096)
            except socket.timeout:
                return None
            except OSError:
                data = b""
            if not data:
                self.closed = True
            self.raw += data
            self._parse()
        cut = self.text.index(needle) + len(needle)
        got, self.text = self.text[:cut], self.text[cut:]
        return got

    def send(self, text):
        self.sock.sendall(text.encode())

    def login(self, password, user=USER):
        if self.expect("login: ") is None:
            return False
        self.send(user + "\r\n")
        if self.expect("password: ") is None:
            return False
        self.send(password + "\r\n")
        self.prompt = f"{user}@zerux:/" + ("# " if user == "system" else "$ ")
        return self.expect(self.prompt) is not None

    def command(self, line, timeout=15):
        self.send(line + "\r\n")
        return self.expect(self.prompt, timeout) or ""

    def sudo(self, line, password, timeout=20):
        """Yalnızca parola sorusundan sonrası; soru gelmezse bütün çıktı"""
        self.send(f"sudo {line}\r\n")
        if self.expect("password for ") is None:
            return ""
        self.send(password + "\r\n")
        return self.expect(self.prompt, timeout) or ""

    def close(self):
        self.sock.close()


def free_port():
    """Sistemin giden bağlantılara dağıttığı aralığın (32768+) dışından: QEMU açılana dek başkası almasın"""
    while True:
        port = 20000 + secrets.randbelow(12000)
        with socket.socket() as s:
            try:
                s.bind(("127.0.0.1", port))
                return port
            except OSError:
                pass


def make_image(image, fat_lba, build, services, key=""):
    """İmajın FAT bölümünü bu testin ayar dosyalarıyla yeniden yazar."""
    part = os.path.join(build, os.path.basename(image) + ".fat")      # testler birlikte koşabilir
    env = dict(os.environ, ZERUX_LOGIN=f"{USER}:{PASSWORD}", ZERUX_SERVICES=services, ZERUX_KEY=key)
    with open(part + ".log", "w", encoding="utf-8") as log:
        subprocess.run([sys.executable, "tools/mkfat32.py", part], env=env, stdout=log, check=True)
    with open(part, "rb") as src, open(image, "r+b") as dst:
        dst.seek(fat_lba * 512)
        dst.write(src.read())
    os.unlink(part)


def wait_boot(port, qemu):
    end = time.monotonic() + BOOT_TIMEOUT
    while time.monotonic() < end and qemu.poll() is None:
        try:                                    # QEMU portu hemen açar; asıl işaret karşılama metni
            t = Telnet(port, timeout=3)
            ok = t.expect("login: ", 3)
            t.close()
            if ok:
                return True
        except OSError:
            pass
        time.sleep(1)
    return False


def test_telnet(rep, port):
    t = Telnet(port)
    rep.check(not t.login("yanlis-parola"), "telnet: yanlis parola reddedilir")
    t.close()

    t = Telnet(port)
    if not rep.check(t.login(PASSWORD), "telnet: dogru parola ile giris"):
        return
    rep.check((WILL, 1) in t.options and (DONT, 24) in t.options and (WONT, 5) in t.options,
              "telnet: secenek pazarligi", str(t.options))
    out = t.command("echo merhaba-dis-dunya")
    rep.check("\nmerhaba-dis-dunya\r\n" in out, "telnet: program calistirma", repr(out))
    out = t.command("ps")
    rep.check("telnetd.elf" in out, "telnet: kernel komutu (ps)", repr(out[-200:]))
    # dmesg yerel konsolun istemini de içerir; bitişi ayrı bir işaretle anlaşılır
    t.send("dmesg\r\necho son-isaret\r\n")
    out = t.expect("\nson-isaret\r\n", 30) or ""
    t.expect("zerux:/# ")
    rep.check(len(out) > 1000 and "ZeruX" in out, "telnet: uzun cikti (dmesg)", f"{len(out)} karakter")
    out = t.command(f"ping {HERE} 2", 20)
    rep.check(f"from {HERE}: icmp_seq=1 " in out and "icmp_seq=2 " in out and "2 received" in out,
              "telnet: ping (ag gecidi), yanit satirlariyla", repr(out[-300:]))

    t.send("whoa\t\r\n")
    out = t.expect("zerux:/# ") or ""
    rep.check("whoami" in out and "\nsystem" in out, "telnet: Tab programi tamamlar", repr(out))
    t.send("cat /disk/fat0/cfg/se\t")
    rep.check(t.expect("services.cfg ") is not None, "telnet: Tab dosyayi tamamlar")
    t.send("\r\n")
    t.expect("zerux:/# ")
    t.send("ls /disk/fat0/\t")
    out = t.expect("zerux:/# ls /disk/fat0/") or ""
    rep.check("bin" in out and "cfg" in out and "users" in out, "telnet: birden cok aday listelenir, satir yerinde kalir", repr(out))
    t.send("\r\n")
    t.expect("zerux:/# ")
    rep.check("services.cfg" in t.command("ls -la /disk/fat0/cfg") and "Usage" in t.command("ls -x /"), "ls: -la taninir, bilinmeyen secenek aciklanir")
    rep.check("Restarting" in t.command("service network restart", 30), "service: 'network restart' kernel'e iletilir")
    rep.check("telnetd" in t.command("servis") and "net.mode" in t.command("ayar"), "eski Turkce program adlari yeni programi acar")

    others = [Telnet(port) for _ in range(2)]
    rep.check(all([o.login(PASSWORD) for o in others]), "telnet: 3 es zamanli oturum")
    rep.check("tamam-0" in others[0].command("echo tamam-0"), "telnet: ikinci oturumda komut")
    for o in others:
        o.close()                               # 'exit' yollamadan kop
    out = t.command("echo hala-acik")
    rep.check("\nhala-acik\r\n" in out, "telnet: digerleri kopunca ilk oturum surer", repr(out))
    t.send("exit\r\n")
    t.expect("olmayacak-metin", 5)
    rep.check(t.closed, "telnet: exit baglantiyi kapatir")
    t.close()

    ok = 0
    for _ in range(10):
        t = Telnet(port)
        ok += t.expect("login: ", 10) is not None
        t.close()
        time.sleep(0.2)
    rep.check(ok == 10, "telnet: 10 kez baglan-kop", f"{ok}/10")


def add_account(t, name, kind, password):
    """Terminaldeki gibi: hesap açar, parolasını sorulunca yazar. Parola ekranda görünmemeli"""
    ok = "done" in t.command(f"config user add {name} {kind}")
    if not password:
        return ok
    t.send(f"config user password {name}\r\n")
    for _ in range(2):
        ok = t.expect("Again: " if _ else "(empty: none): ") is not None and ok
        t.send(password + "\r\n")
    out = t.expect("zerux:/# ", 15) or ""
    return ok and "password changed" in out and password not in out


def test_accounts(rep, port, ftp_port, data_port):
    """Hesaplar uzaktan: parolasız giremez, standart hesap yalnızca kendi işini yapar"""
    ali, ayse = secrets.token_hex(6), secrets.token_hex(6)
    admin = Telnet(port)
    admin.login(PASSWORD)
    rep.check("done" in admin.command("config user add bos"), "hesap: parolasiz hesap acildi")
    rep.check(add_account(admin, "ali", "", ali) and add_account(admin, "ayse", "admin", ayse), "hesap: hesaplar ve parolalari, parola ekranda gorunmuyor")
    out = admin.command("config user")
    rep.check(re.search(r"ali +user +yes", out) and re.search(r"ayse +admin +yes", out) and re.search(r"bos +user +no", out),
              "hesap: liste", repr(out))
    out = admin.command("cat /disk/fat0/cfg/parola/ali")
    rep.check(re.search(r"1 8192 [0-9a-f]{32} [0-9a-f]{64}", out) and ali not in out, "hesap: dosyada yalnizca tuzlu ozet var", repr(out))
    admin.command("echo gizli > /disk/fat0/users/ayse/not.txt")

    bad = []
    for user, password in (("ali", ayse), ("ali", ""), ("bos", ""), ("bos", "x"), ("system", ""), ("yok", "")):
        t = Telnet(port)
        if t.login(password, user):
            bad.append(user)
        t.close()
    rep.check(not bad, "hesap: yanlis parola, parolasiz ve olmayan hesap uzaktan giremez", str(bad))

    t = Telnet(port)
    if rep.check(t.login(ali, "ali"), "hesap: standart hesap parolasiyla giriyor"):
        t.command("echo merhaba > /disk/fat0/users/ali/not.txt")
        rep.check("merhaba" in t.command("cat /disk/fat0/users/ali/not.txt"), "hesap: kendi klasorune yazar")
        for line in ("cat /disk/fat0/users/ayse/not.txt", "cat /disk/fat0/cfg/login.cfg", "cat /disk/fat0/cfg/parola/ayse",
                     "echo x > /disk/fat0/index.html", "echo ali yonetici > /disk/fat0/cfg/users.cfg", "config user type bos admin",
                     "config user add veli", "config net.dns 1.2.3.4", "reboot", "firewall policy deny", "kill 2"):
            out = t.command(line).split("\n", 1)[-1]
            rep.check(re.search(r"(?i)no permission|permission denied", out) and "gizli" not in out, f"hesap: standart hesaba kapali: {line}", repr(out))
        t.close()
    t = Telnet(port)
    if rep.check(t.login(ayse, "ayse"), "hesap: yonetici hesabi giriyor"):
        out = t.command("cat /disk/fat0/users/ali/not.txt") + t.command("config user del bos") + t.command("echo x > /disk/fat0/index.html")
        rep.check("merhaba" not in out and "done" not in out and "no permission" in out, "sudo: yonetici oturumu sudo'suz yetkisiz", repr(out))
        rep.check("ayse" in t.command("whoami").split("\n", 1)[-1].split("@")[0] and "\nzerux\r\n" in t.command("hostname"), "hesap: whoami ve hostname")
        t.send("sudo whoami\r\n")
        t.expect("password for ")
        t.send("yanlis\r\n")
        wrong = t.expect("password for ") or ""
        t.send(ayse + "\r\n")
        out = t.expect(t.prompt) or ""
        rep.check("Wrong password" in wrong and "\nsystem\r\n" in out and ayse not in out, "sudo: yanlis parola reddedilir, dogrusu system yapar", repr(wrong + out))
        rep.check("merhaba" in t.sudo("cat /disk/fat0/users/ali/not.txt", ayse) and "done" in t.sudo("config user del bos", ayse), "sudo: baskasinin dosyasi ve hesap silme")
        rep.check("policy" in t.sudo("firewall status", ayse) and "\nayse\r\n" in t.command("whoami"), "sudo: kernel komutu calisir, oturum yetkisiz surer")
        out = t.command("ls -l /disk/fat0/bin")
        rep.check(re.search(r"-rwsr-xr-x +system +\d+ +sudo\.elf", out) and re.search(r"-rwxr--r-- +system +\d+ +init\.elf", out), "hesap: ls -l izinleri ve SUID'i gosterir", repr(out[:300]))
        rep.check("remote connection" in t.command("su") and "remote connection" in t.command("sudo -s"), "sudo: uzaktan yerel ekranda system terminali acilamaz")
        t.close()
    t = Telnet(port)
    rep.check(not t.login(PASSWORD), "sudo: yonetici varken system'e dogrudan girilemez")
    t.close()
    t = Telnet(port)
    if t.login(ali, "ali"):
        rep.check("not an administrator" in t.command("sudo whoami") and "permission denied" in t.command("sudo reboot"), "sudo: standart hesaba parola bile sormaz")
    t.close()
    results = []
    for user, password in (("ali", ali), ("ali", "yanlis"), ("ayse", ayse)):
        ftp = ftplib.FTP()
        ftp.connect(HOST, ftp_port, timeout=30)
        try:
            ftp.login(user, password)
            results.append("girdi")
        except ftplib.error_perm as e:
            results.append("standart" if "not an administrator" in str(e) else "red")
        ftp.close()
    rep.check(results == ["standart", "red", "girdi"], "hesap: ftp'ye yalnizca yonetici girer, neden soylenir", str(results))

    import test_uzak                             # gerçek makinede kullanılan araç; burada iki dilde denenir
    ForwardedFTP.data_port = data_port
    for lang in ("tr", "en"):
        admin.command(f"config language {lang}")
        rep.line(f"[TEST] test_uzak.py, dil {lang}")
        test_uzak.check_telnet(rep, port, "ali", ali)
        rep.check(not test_uzak.check_ftp(rep, ftp_port, "ali", ali, ForwardedFTP), "uzak araci: standart hesabin ftp reddi")
        if rep.check(test_uzak.check_ftp(rep, ftp_port, "ayse", ayse, ForwardedFTP), "uzak araci: yonetici ftp ile dosya tasir"):
            test_uzak.clean(rep, port, "ayse", ayse)
    test_uzak.hardware(rep, port, "ayse", ayse)
    admin.command("config user del ayse")
    t = Telnet(port)
    rep.check("ayse" not in admin.command("config user") and not t.login(ayse, "ayse"), "hesap: silinen hesap giremez")
    t.close()
    t = Telnet(port)
    rep.check(t.login(PASSWORD), "sudo: yonetici kalmayinca system yine girebilir")
    t.close()
    admin.close()


def test_settings(rep, port):
    """Ayarlar dosyadır: 'ayar' ile de, dosyaya yazarak da değişir"""
    t = Telnet(port)
    t.login(PASSWORD)
    out = t.command("config")
    rep.check(all(k in out for k in ("sound.volume", "net.mode", "net.ip", "cfg/net.cfg")), "config: liste", repr(out))
    out = t.command("config net.mode static")
    rep.check("IP address is missing" in out, "config: adressiz sabit kabul edilmez", repr(out))
    for key, value in (("ag.ip", "10.0.2.15"), ("ag.maske", "255.255.255.0"), ("ag.gecit", HERE), ("ag.dns", "10.0.2.9"), ("ag.adres", "sabit")):
        t.command(f"config {key} {value}")
    out = t.command("cat /live/netstats") + t.command("cat /disk/fat0/cfg/net.cfg")
    rep.check('"dhcp":0' in out and "10.0.2.9" in out and "DHCP=0" in out, "config: sabit adres ve DNS uygulandi, dosyaya yazildi", repr(out))
    out = t.command(f"ping {HERE} 1", 20) + t.command("dhcp")
    rep.check("1 received" in out and "static" in out, "config: sabit adresle ag calisiyor", repr(out))
    t.command("echo DHCP=1 > /disk/fat0/cfg/net.cfg")
    t.command("service network restart")
    time.sleep(2)
    out = t.command("config net.mode") + t.command("cat /live/netstats")
    rep.check("net.mode = auto" in out and '"dhcp":1' in out and "10.0.2.15" in out, "config: dosyayi elle yazmak da ayni ayari degistirir", repr(out))
    t.close()


def test_remote(rep, port, ftp_port):
    """Uzak bağlantı 'ayar' ile kapanır; en son çalışır, çünkü kendi oturumunu da kapatır"""
    t = Telnet(port)
    t.login(PASSWORD)
    out = t.command("service")
    rep.check(re.search(r"telnetd +always +running", out) and re.search(r"httpd +never +stopped", out), "service: liste", repr(out))
    rep.check("waiting" not in out and "not managed" in t.command("service stop desktop"), "service: masaustu durdurulamaz")
    out = t.command("service restart ftpd")
    time.sleep(3)
    rep.check("starting" in out and re.search(r"ftpd +always +running", t.command("service")), "service: yeniden baslatma", repr(out))
    t.command("config remote.ftp no")
    time.sleep(3)
    out = t.command("service") + t.command("cat /disk/fat0/cfg/uzak.cfg")
    rep.check(re.search(r"ftpd +never +stopped", out) and "TELNET=1" in out and "FTP=0" in out, "uzak: ftp kapandi, telnet acik kaldi", repr(out))
    t.send("ayar uzak.telnet hayir\r\n")
    while t.expect("\n", 5) is not None:
        pass
    rep.check(t.closed, "uzak: telnet kapaninca acik oturum da kapanir")
    t.close()
    again = Telnet(port)
    rep.check(again.expect("login: ", 5) is None, "uzak: kapali telnet yeni baglanti kabul etmez")
    again.close()


class ForwardedFTP(ftplib.FTP):
    """ftplib'in EPSV yolu; veri portu bu bilgisayarda başka bir numaraya yönlendirilmiştir."""
    data_port = 0

    def makepasv(self):
        self.af = socket.AF_INET6               # ftplib bu değerde PASV yerine EPSV yollar
        _, port = super().makepasv()
        if port != FTP_DATA_PORT:
            raise ftplib.error_proto(f"beklenmeyen veri portu {port}")
        return HOST, self.data_port


def test_ftp(rep, port, data_port):
    ftp = ForwardedFTP()
    ftp.data_port = data_port
    ftp.connect(HOST, port, timeout=30)
    try:
        ftp.login(USER, "yanlis")
        rep.check(False, "ftp: yanlis parola reddedilir")
    except ftplib.error_perm:
        rep.check(True, "ftp: yanlis parola reddedilir")
    ftp.login(USER, PASSWORD)
    rep.check(True, "ftp: dogru parola ile giris")

    big = bytes((i * 37 + (i >> 9)) & 255 for i in range(150_000))
    for name, data in (("netbig.bin", big), ("netbig.bin", b"kisa icerik"), ("netzero.bin", b"")):
        ftp.storbinary(f"STOR {name}", io.BytesIO(data))
        back = io.BytesIO()
        ftp.retrbinary(f"RETR {name}", back.write)
        rep.check(back.getvalue() == data, f"ftp: {name} {len(data)} bayt gidip geldi",
                  f"{len(back.getvalue())} bayt geldi")
    ftp.voidcmd("TYPE I")
    rep.check(ftp.size("netbig.bin") == 11, "ftp: SIZE")
    names = ftp.nlst()
    rep.check("netbig.bin" in names, "ftp: NLST", str(names))
    lines = []
    ftp.dir(lines.append)
    rep.check(any(re.search(r" 11 .* netbig\.bin$", x) for x in lines), "ftp: LIST", str(lines[:5]))
    for name in ("yok.bin", "cfg/login.cfg", "../cfg/login.cfg"):
        try:
            ftp.retrbinary(f"RETR {name}", lambda _: None)
            rep.check(False, f"ftp: {name} reddedilir")
        except ftplib.error_perm:
            rep.check(True, f"ftp: {name} reddedilir")
    rep.check(ftp.sendcmd("PASV").startswith("227 "), "ftp: PASV yaniti")
    ftp.quit()


WEB_DATA = bytes((i * 53 + (i >> 8)) & 255 for i in range(200_000))


class WebHandler(http.server.BaseHTTPRequestHandler):
    """ZeruX'un wget'inin bağlandığı sunucu (bu bilgisayarda)."""
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        self.close_connection = True
        if self.path == "/yon":
            self.send_response(302)
            self.send_header("Location", "/parca")
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif self.path == "/dosya":
            self.send_response(200)
            self.send_header("Content-Length", str(len(WEB_DATA)))
            self.end_headers()
            self.wfile.write(WEB_DATA)
        elif self.path == "/parca":
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for i in range(0, len(WEB_DATA), 7001):
                part = WEB_DATA[i:i + 7001]
                self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
            self.wfile.write(b"0\r\n\r\n")
        else:
            self.send_error(404)

    def log_message(self, *args):
        pass


def serve_dns(sock):
    """Her A sorusuna 1.2.3.4 yanıtını veren DNS sunucusu."""
    while True:
        try:
            q, addr = sock.recvfrom(512)
            sock.sendto(q[:2] + b"\x81\x80\x00\x01\x00\x01\x00\x00\x00\x00" + q[12:] +
                        b"\xc0\x0c\x00\x01\x00\x01\x00\x00\x00\x3c\x00\x04\x01\x02\x03\x04", addr)
        except OSError:
            return


def test_client(rep, telnet_port, ftp_port, data_port):
    """ZeruX istemci: kendi UDP/DNS/HTTP koduyla bu bilgisayardaki sunuculara bağlanır."""
    web = http.server.ThreadingHTTPServer((LISTEN, 0), WebHandler)
    dns = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dns.bind((LISTEN, 0))
    threading.Thread(target=web.serve_forever, daemon=True).start()
    threading.Thread(target=serve_dns, args=(dns,), daemon=True).start()
    base = f"http://{HERE}:{web.server_address[1]}"
    t = Telnet(telnet_port)
    try:
        if not rep.check(t.login(PASSWORD), "istemci: telnet oturumu"):
            return
        out = t.command(f"host zerux.test {HERE}:{dns.getsockname()[1]}", 20)
        rep.check("zerux.test has address 1.2.3.4" in out, "istemci: UDP ile DNS sorgusu", repr(out[-200:]))
        for path, name in (("/dosya", "web1.bin"), ("/yon", "web2.bin")):
            out = t.command(f"wget {base}{path} /disk/fat0/{name}", 60)
            ftp = ForwardedFTP()
            ftp.data_port = data_port
            ftp.connect(HOST, ftp_port, timeout=30)
            ftp.login(USER, PASSWORD)
            if name == "web1.bin":
                out = t.command("who")
                rep.check(re.search(rf"{USER} +telnet +\S+:\d+", out) and re.search(rf"{USER} +ftp +\S+:\d+", out), "who: telnet ve FTP ile baglananlar", repr(out))
                out = t.command("ss")
                rep.check(re.search(r"LISTEN +0 \*:23 .*telnetd\.elf/\d+", out) and re.search(r"ESTABLISHED .*ftpd\.elf/\d+ +" + USER, out),
                          "ss: portun programi ve kullanicisi", repr(out))
            back = io.BytesIO()
            try:
                ftp.retrbinary(f"RETR {name}", back.write)
            except ftplib.error_perm:
                pass                            # dosya yok: aşağıda FAIL olur
            ftp.quit()
            rep.check(back.getvalue() == WEB_DATA, f"istemci: wget {path} 200000 bayt birebir geldi",
                      f"{len(back.getvalue())} bayt; {out[-200:]!r}")
        rep.check(re.search(rf"{USER} +ftp", t.command("who")) is None, "who: kapanan FTP oturumu gorunmez")
        t.command(f"wget {base}/yok /disk/fat0/web3.bin", 20)
        out = t.command("ls /disk/fat0")
        rep.check("web1.bin" in out and "web3.bin" not in out, "istemci: wget 404 dosya birakmaz", repr(out[-300:]))
    finally:
        t.close()
        web.shutdown()
        web.server_close()
        dns.close()


def is_silent(port, request):
    """hostfwd bağlantıyı hep kabul eder; içeride dinleyen yoksa hiç veri gelmez."""
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
            s.sendall(request)
            return s.recv(100) == b""
    except socket.timeout:
        return True
    except OSError:
        return True


def test_key(rep, port, path):
    """Anahtarla giriş: istemcisi tools/zx.py"""
    import zx
    with open(path, encoding="ascii") as f:
        key = bytes.fromhex(f.read())
    t = zx.login(HOST, port, key)
    if rep.check(t, "anahtar: system parolasiz giriyor"):
        rep.check("\nsystem\r\n" in t.command("whoami") and key.hex() in t.command("cat /disk/fat0/cfg/anahtar/system"), "anahtar: oturum system'in yetkisiyle")
        t.close()
    rep.check(not zx.login(HOST, port, secrets.token_bytes(32)), "anahtar: yanlis anahtar reddedilir")
    nonces, last = [], ""
    for reply in ("", None, "0" * 64):                      # boş, önceki sayının doğru yanıtı, uydurma
        t = Telnet(port)
        t.expect("login: ")
        t.send("key:system\r\n")
        t.expect("challenge: ")
        nonces.append((t.expect("\n") or "").strip())
        t.send((last if reply is None else reply) + "\r\n")
        rep.check(t.expect("Login failed", 10), f"anahtar: {('bos', 'eski', 'uydurma')[len(nonces) - 1]} yanit reddedilir")
        last = zx.answer(key, "system", nonces[-1])
        t.close()
    rep.check(len(set(nonces)) == 3 and all(len(n) == 64 for n in nonces), "anahtar: her denemede yeni sayi")
    t = Telnet(port)
    t.expect("login: ")
    t.send("key:../anahtar/system\r\n")
    rep.check(t.expect("challenge: "), "anahtar: gecersiz hesap adi da ayni soruyu gorur")
    t.send("\r\n")
    rep.check(t.expect("Login failed", 10), "anahtar: gecersiz hesap adi giremez")
    t.close()
    r = subprocess.run([sys.executable, "tools/zx.py", f"{HOST}:{port}", "echo bir", "echo iki"], env=dict(os.environ, ZERUX_KEY=path),
                       capture_output=True, text=True, timeout=60)
    rep.check(r.returncode == 0 and r.stdout == "bir\niki\n", "anahtar: zx.py komutlari calistirir", repr(r.stdout + r.stderr))


def test_log(rep, serial_text, debug_text):
    """Log toplama: kernel -> dosya yolu ve hata özeti (tools/run_logged.py)."""
    is_debug = re.compile(r"\[ *\d+\.\d{3}\] D ")
    rep.check("ready in" in debug_text, "log: kernel ciktisi ana bilgisayardaki dosyaya yaziliyor")
    rep.check(is_debug.search(debug_text) and not is_debug.search(serial_text),
              "log: debug satirlari dosyada var, konsolda yok")

    sample = ("[    1.000] I net    tamam\r\n[    2.000] W mem    az yer\r\n[    3.000] W mem    az yer\r\n"
              "\r\n[t=4000 ms] *** kernel oops: Page Fault ***\r\n  task   : pid=7 'desktop' (kernel)\r\n"
              "  ip     : 0x00101234  cs=0x8\r\n[    5.000] E ata    okuma\r\n")
    out, n = run_logged.analyze(sample, "Triple fault\n", lambda elf, addr: f"{elf}:{addr}")
    text = "\n".join(out)
    rep.check((n["oops"], n["uyari"], n["hata"], n["triple"], n["panic"]) == (1, 2, 1, 1, 0),
              "log: ozet hata, uyari ve cokmeleri dogru sayiyor", str(n))
    rep.check("= build/kernel.elf:0x00101234" in text and "(x2)" in text and "tamam" not in text,
              "log: ozet adresi cozuyor, tekrari birlestiriyor")


def main():
    image, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    rep = Report(os.path.join(build, "test-net.log"))
    key = os.path.abspath(os.path.join(build, "test-net.key"))
    with open(key, "w", encoding="ascii") as f:
        f.write(secrets.token_hex(32))
    make_image(image, fat_lba, build,
               "telnetd always /disk/fat0/bin/telnetd.elf 23;"
               "httpd never /disk/fat0/bin/httpd.elf 80;"
               "ftpd always /disk/fat0/bin/ftpd.elf", key)

    telnet_port, ftp_port, data_port, http_port = (free_port() for _ in range(4))
    fwd = "".join(f",hostfwd=tcp:127.0.0.1:{h}-:{g}" for h, g in
                  ((telnet_port, 23), (ftp_port, 2121), (data_port, FTP_DATA_PORT), (http_port, 80)))
    serial = os.path.join(build, "test-net-serial.log")
    debug = os.path.join(build, "test-net-debug.log")
    qemu = subprocess.Popen([
        os.environ.get("ZERUX_QEMU", "qemu-system-i386"), "-drive", f"format=raw,file={image}", "-m", mem, "-smp", "2", "-no-reboot",
        "-display", "none", "-monitor", "none", "-device", "VGA,vgamem_mb=16,xres=1024,yres=768",
        "-serial", f"file:{serial}", "-debugcon", f"file:{debug}", "-netdev", f"user,id=n1{fwd}", "-device", "rtl8139,netdev=n1"],
        stdin=subprocess.DEVNULL)
    try:
        rep.line("[TEST] ZeruX aciliyor...")
        if rep.check(wait_boot(telnet_port, qemu), "acilis: telnet servisi disaridan yanit veriyor", f"bkz. {serial}"):
            for name, test, ports in (("telnet", test_telnet, (telnet_port,)), ("anahtar", test_key, (telnet_port, key)), ("ftp", test_ftp, (ftp_port, data_port)),
                                      ("istemci", test_client, (telnet_port, ftp_port, data_port)),
                                      ("hesap", test_accounts, (telnet_port, ftp_port, data_port)), ("ayar", test_settings, (telnet_port,))):
                try:
                    test(rep, *ports)
                except (OSError, EOFError, ftplib.Error) as e:
                    rep.check(False, f"{name}: test yarida kaldi", f"{type(e).__name__}: {e}")
            rep.check(is_silent(http_port, b"GET /api/shell HTTP/1.1\r\n\r\n"), "http: web yonetimi kapali (port 80)")
            test_remote(rep, telnet_port, ftp_port)
            rep.check(qemu.poll() is None, "sistem: testlerden sonra hala calisiyor")
    finally:
        qemu.terminate()
        try:
            qemu.wait(10)
        except subprocess.TimeoutExpired:
            qemu.kill()

    with open(serial, encoding="utf-8", errors="replace") as f:
        text = f.read()
    rep.check(not any(x in text for x in ("KERNEL PANIC", "kernel oops", "process fault")),
              "sistem: panic, oops veya cokme yok", f"bkz. {serial}")
    test_log(rep, text, run_logged.read(debug))
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} ag testi basarili ===")
    return 1 if rep.failed else 0


if __name__ == "__main__":
    sys.exit(main())
