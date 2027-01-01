#!/usr/bin/env python3
"""
ZeruX OS — "make test-lan": ZeruX ile bu bilgisayar aynı yerel ağda.

Kullanım: test_lan.py <disk imajı> <FAT başlangıç sektörü> <build dizini> <bellek>

test_net.py QEMU'nun NAT'ı ve yönlendirilmiş portlarla çalışır. Burada araya bir şey girmez:
bu bilgisayar (192.168.50.1) ve ZeruX aynı Ethernet üzerindedir (tap0). Adresi dnsmasq
DHCP ile verir; ARP, ping, HTTP, FTP ve telnet doğrudan ZeruX'un adresine, standart
istemcilerle (curl, ftplib, nmap) denenir.

sudo gerekmez: betik kendini "unshare" ile ayrı bir ağ alanında yeniden başlatır. tap0 yalnızca
orada vardır, bilgisayarın gerçek ağ ayarları değişmez. Gerekenler: dnsmasq, curl, nmap.
"""
import http.server
import os
import re
import secrets
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

import test_net
from test_net import PASSWORD, USER, Telnet

PC, PC2, MAC = "192.168.50.1", "192.168.50.2", "52:54:00:5a:58:01"
SERVICES = ("telnetd always /disk/fat0/bin/telnetd.elf 23;httpd always /disk/fat0/bin/httpd.elf 80;"
            "ftpd always /disk/fat0/bin/ftpd.elf")


def run(*cmd, timeout=30):
    r = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    return r.returncode, r.stdout


def curl(*args, timeout=20):
    """(durum kodu, gövde); bağlantı kurulamazsa durum 0"""
    r = subprocess.run(["curl", "-s", "--path-as-is", "-m", str(timeout), "-w", "%{stderr}%{http_code}", *args],
                       stdin=subprocess.DEVNULL, capture_output=True)
    return int(r.stderr[-3:] or 0), r.stdout


def wait_lease(path):
    end = time.monotonic() + test_net.BOOT_TIMEOUT
    while time.monotonic() < end:
        if os.path.exists(path):
            m = re.search(rf"{MAC} (\S+)", open(path).read())
            if m:
                return m.group(1)
        time.sleep(0.5)
    return None


def test_wire(rep, ip):
    code, out = run("ping", "-c", "5", "-i", "0.2", "-W", "2", ip)
    rep.check(code == 0 and b" 0% packet loss" in out, "ag: ping, 5 paketin hepsi dondu", repr(out[-200:]))
    code, out = run("ping", "-c", "3", "-i", "0.2", "-W", "2", "-s", "1472", "-M", "do", ip)
    rep.check(code == 0, "ag: en buyuk Ethernet paketiyle ping (1472 bayt)", repr(out[-200:]))
    out = run("ip", "neigh", "show", ip)[1].decode()
    rep.check(MAC in out, "ag: ARP dogru MAC adresini veriyor", out)
    # 2122: ftpd'nin sabit veri portu
    out = run("nmap", "--unprivileged", "-sT", "-Pn", "-n", "-p", "1-10000", ip, timeout=120)[1].decode()
    ports = re.findall(r"^(\d+)/tcp +open", out, re.M)
    rep.check(ports == ["23", "80", "2121", "2122"], "ag: 1-10000 arasinda yalnizca acilan servisler gorunuyor", str(ports))


def test_http(rep, ip):
    base = f"http://{ip}"
    page = open("web/index.html", "rb").read()
    code, body = curl(base + "/")
    rep.check(code == 200 and body == page, "http: ana sayfa birebir geldi", f"durum {code}, {len(body)} bayt")
    for path, want in (("/yok.html", 404), ("/cfg/login.cfg", 403), ("/../cfg/login.cfg", 403), ("/bin/init.elf", 403), ("/images/logo.png", 403),
                       ("/api/shell", 403)):
        code, body = curl(base + path)
        rep.check(code == want and PASSWORD.encode() not in body, f"http: {path} -> {want}", f"durum {code}")
    code, _ = curl("-X", "POST", "-d", "ps", base + "/")
    rep.check(code == 501, "http: POST -> 501", f"durum {code}")
    with ThreadPoolExecutor(8) as pool:
        got = list(pool.map(lambda _: curl(base + "/"), range(40)))
    good = sum(code == 200 and body == page for code, body in got)
    rep.check(good == 40, "http: 8 istemciden toplam 40 istek", f"{good}/40; durumlar {sorted({c for c, _ in got})}")


def test_curl_ftp(rep, ip, build):
    """curl hem EPSV/PASV (o bağlanır) hem PORT/EPRT (ZeruX bağlanır) kullanabilir."""
    src = os.path.join(build, "lan.bin")
    data = bytes((i * 91 + (i >> 7)) & 255 for i in range(120_000))
    with open(src, "wb") as f:
        f.write(data)
    url, auth = f"ftp://{ip}:2121/lan.bin", ["-u", f"{USER}:{PASSWORD}"]
    curl("-T", src, *auth, url)
    _, back = curl(*auth, url)
    rep.check(back == data, "ftp: curl ile 120000 bayt gidip geldi (EPSV)", f"{len(back)} bayt")
    _, back = curl("--disable-epsv", *auth, url)
    rep.check(back == data, "ftp: curl ile indirme (PASV, bildirilen adres dogru)", f"{len(back)} bayt")


def tap_mac():
    return run("ip", "-o", "link", "show", "tap0")[1].decode().split("link/ether ")[1].split()[0]


class Firewall:
    """Kuralları telnet üzerinden "firewall" komutuyla değiştirir, etkisini ağdan ölçer."""

    def __init__(self, rep, ip):
        self.rep, self.ip = rep, ip
        self.t = Telnet(23)

    def cmd(self, line):
        return self.t.command("firewall " + line)

    def add(self, rule):
        """Kural ekler, numarasını döndürür"""
        out = self.cmd("add " + rule)
        m = re.search(r"added rule (\d+)", out)
        if not m:
            raise EOFError(f"kural eklenemedi: {rule}: {out!r}")
        return int(m.group(1))

    def check(self, ok, what, detail=""):
        self.rep.check(ok, "guvenlik duvari: " + what, detail)

    def web(self, source=PC, timeout=3):
        return curl("--interface", source, f"http://{self.ip}/", timeout=timeout)[0] == 200

    def ping(self):
        return run("ping", "-c", "2", "-i", "0.3", "-W", "2", self.ip)[0] == 0


def echo_reply(ip, frag):
    """Ham bir ping paketi yollar; frag IP başlığındaki parça alanıdır. Yanıt geldi mi?"""
    def checksum(d):
        s = sum(struct.unpack(f">{len(d) // 2}H", d))
        s = (s >> 16) + (s & 0xFFFF)
        return ~(s + (s >> 16)) & 0xFFFF
    ident = 0x4000 | (secrets.randbits(12))
    icmp = struct.pack(">BBHHH", 8, 0, 0, ident, 1) + b"zerux-parca-test"
    icmp = icmp[:2] + struct.pack(">H", checksum(icmp)) + icmp[4:]
    head = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(icmp), 77, frag, 64, 1, 0, socket.inet_aton(PC), socket.inet_aton(ip))
    with socket.socket(socket.AF_INET, socket.SOCK_RAW, socket.IPPROTO_ICMP) as rx, \
         socket.socket(socket.AF_INET, socket.SOCK_RAW, socket.IPPROTO_RAW) as tx:
        tx.sendto(head + icmp, (ip, 0))
        end = time.monotonic() + 2
        while (left := end - time.monotonic()) > 0:
            rx.settimeout(left)
            try:
                p = rx.recv(2000)
            except socket.timeout:
                break
            if p[20] == 0 and struct.unpack(">H", p[24:26])[0] == ident:
                return True
    return False


def test_firewall(rep, ip):
    fw = Firewall(rep, ip)
    check, web, ping = fw.check, fw.web, fw.ping
    server = http.server.ThreadingHTTPServer((PC, 0), test_net.WebHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    fetch = f"wget http://{PC}:{server.server_address[1]}/dosya -"
    try:
        if not rep.check(fw.t.login(PASSWORD), "guvenlik duvari: telnet oturumu"):
            return
        start = time.monotonic()
        ok = web(PC2)
        took = time.monotonic() - start
        check(ok and took < 0.4, "ilk kez baglanan ikinci bilgisayar bekletilmiyor", f"{took:.2f} sn")
        check(web() and web(PC2) and ping(), "kural yokken her sey acik")

        n = fw.add(f"{PC} drop in tcp port=80 name=lan-web")
        check(not web(), "adres + port kurali web'i kapatiyor")
        check(ping() and web(PC2), "ayni kural ping'i ve ikinci bilgisayari etkilemiyor")
        out = fw.cmd("list")
        m = re.search(r"hits:(\d+) \[lan-web\]", out)
        check(m and int(m.group(1)) > 0, "kural sayaci artiyor", repr(out))
        fw.cmd(f"del {n}")
        check(web(), "kural silinince port yeniden acik")

        fw.add("any drop in icmp name=lan-ping")
        check(not ping() and web(), "icmp kurali yalnizca ping'i kapatiyor")
        fw.cmd("flush")
        check(ping(), "flush butun kurallari kaldiriyor")

        fw.add("192.168.50.0/30 drop in tcp port=79-81")
        check(not web() and not web(PC2), "alt ag (/30) ve port araligi")
        fw.cmd("flush")

        fw.add("any drop in tcp port=80 mac=02:00:00:00:00:07")
        ok = web()
        fw.cmd("flush")
        fw.add(f"any drop in tcp port=80 mac={tap_mac()}")
        check(ok and not web(), "MAC kurali yalnizca o aygiti engelliyor")
        fw.cmd("flush")

        fw.add(f"{PC} allow in tcp port=80")
        fw.add("any drop in tcp port=80")
        check(web() and not web(PC2), "ilk eslesen kural gecerli (izin, sonra engel)")
        fw.cmd("flush")

        fw.cmd("reset")
        fw.add("any log in tcp port=80")
        ok, out = web(), fw.cmd("status")
        m = re.search(r"logged (\d+)", out)
        check(ok and m and int(m.group(1)) > 0, "log kurali gecirir ve sayar", repr(out))
        fw.cmd("flush")

        fw.add(f"{PC} drop out tcp port={server.server_address[1]}")
        out = fw.t.command(fetch, 60)
        check("200000 bytes" not in out and web(), "giden baglanti engeli yalnizca o hedefi kapatiyor", repr(out[-200:]))
        fw.cmd("flush")
        fw.add(f"{PC} drop out icmp")
        check(not ping() and web(), "giden icmp engeli ping yanitini da durduruyor")
        fw.cmd("flush")

        bad = ["300.1.1.1", "1.2.3", "1.2.3.4/33", "any port=70000", "any port=9-5", "any mac=xx", "any sacma"]
        kept = [r for r in bad if "added" in fw.cmd("add " + r)]
        check(not kept and "No rules" in fw.cmd("list"), "hatali kurallar reddediliyor", str(kept))

        check(echo_reply(ip, 0) and not echo_reply(ip, 0x2000) and not echo_reply(ip, 0x0010),
              "birlestirilmeyen IP parcalari islenmeden atiliyor")

        # Varsayılan engelle: yeni gelen hiçbir şey geçmez, ZeruX'un kendi bağlantıları sürer
        fw.add("any allow in tcp port=23 name=lan-telnet")
        fw.cmd("policy drop")
        check(not web() and not ping(), "varsayilan engelle: web ve ping kapali")
        t = Telnet(23)
        check(t.login(PASSWORD), "varsayilan engelle: izin verilen telnet acik")
        t.close()
        out = run("nmap", "--unprivileged", "-sT", "-Pn", "-n", "-p", "21-23,80,2121,2122", ip, timeout=60)[1].decode()
        check(re.findall(r"^(\d+)/tcp +open", out, re.M) == ["23"] and "closed" not in out,
              "varsayilan engelle: disaridan yalnizca 23 gorunuyor", out[-300:])
        out = fw.t.command(fetch, 60)
        check("200000 bytes" in out, "varsayilan engelle: ZeruX'un kendi indirmesi calisiyor", repr(out[-150:]))
        out = fw.t.command("host zerux.lan", 20)
        check("192.168.50.7" in out, "varsayilan engelle: DNS yaniti geliyor", repr(out[-150:]))
        out = fw.t.command(f"ping {PC} 2", 20)
        check("2 received" in out, "varsayilan engelle: ZeruX'un kendi ping'i calisiyor", repr(out[-150:]))
        fw.cmd("flush")
        out = fw.t.command("echo acik-kaldi")
        check("\nacik-kaldi" in out, "varsayilan engelle: acik telnet oturumu kopmuyor", repr(out))
        fw.cmd("policy allow")
    finally:
        fw.t.close()
        server.shutdown()
        server.server_close()


def test_outage(rep):
    """Kablo ya da Wi-Fi birkaç saniye kesilince açık telnet oturumu sürer. ZeruX o sırada veri yollamaktadır"""
    t = Telnet(23)
    if not rep.check(t.login(PASSWORD), "kesinti: telnet oturumu"):
        return
    t.send("ping 127.0.0.1 8\r\n")                # saniyede bir satır
    t.expect("icmp_seq=1 ")
    subprocess.run(["ip", "link", "set", "tap0", "down"], check=True)
    time.sleep(4)
    subprocess.run(["ip", "link", "set", "tap0", "up"], check=True)
    out = t.expect("8 received", 20)
    rep.check(out and all(f"icmp_seq={i} " in out for i in range(2, 9)), "kesinti: 4 saniyelik kopmada oturum kapanmiyor, cikti eksiksiz", repr((out or t.text)[-300:]))
    t.expect("zerux:/# ")
    rep.check("\nyasiyor\r\n" in t.command("echo yasiyor"), "kesinti: oturum komut calistirmayi surduruyor")
    t.close()


def test_persistence(rep, ip, qemu, start_qemu):
    """Kurallar yeniden başlatınca sürüyor mu? Dönüş: çalışan son QEMU"""
    def reopen():
        q = start_qemu()
        if not test_net.wait_boot(23, q):
            raise EOFError("yeniden acilista telnet yanit vermedi")
        f = Firewall(rep, ip)
        f.t.login(PASSWORD)
        return q, f

    fw = Firewall(rep, ip)
    fw.t.login(PASSWORD)
    fw.cmd("flush")
    fw.add("any allow in tcp port=23 name=kalici-telnet")
    fw.add(f"{PC2} allow in tcp port=80 mac={tap_mac()} name=kalici-web")
    fw.add("10.0.0.0/8 log both udp port=1000-2000 name=kalici-log")
    fw.cmd("policy drop")
    strip = lambda s: re.findall(r"\] (.*?) hits:\d+(.*)", s)     # numara ve sayaç değişebilir
    want = strip(fw.cmd("list"))
    fw.t.send("reboot\r\n")                    # yazılmasını beklemeden: kapanış beklemeli
    qemu.wait(20)
    fw.t.close()
    qemu, fw = reopen()
    got, status = strip(fw.cmd("list")), fw.cmd("status")
    fw.check(len(want) == 3 and got == want, "kalicilik: 3 kural yeniden baslatinca ayni", f"{want} / {got}")
    fw.check("policy drop" in status, "kalicilik: varsayilan engelle korunuyor", repr(status))
    fw.check(not fw.web() and fw.web(PC2) and not fw.ping(), "kalicilik: acilistan sonra kurallar uygulaniyor")

    fw.cmd("flush")
    fw.cmd("policy allow")
    end = time.monotonic() + 10
    while "saved yes" not in (status := fw.cmd("status")) and time.monotonic() < end:
        time.sleep(0.2)
    fw.check("saved yes" in status, "kalicilik: degisiklik kendiliginden diske yaziliyor", repr(status))
    qemu.kill()                                 # elektrik kesilmesi gibi
    qemu.wait(10)
    fw.t.close()
    qemu, fw = reopen()
    out = fw.cmd("list")
    fw.check("No rules" in out and "policy allow" in fw.cmd("status") and fw.web() and fw.ping(),
             "kalicilik: silinen kurallar ani kapanmadan sonra geri gelmiyor", repr(out))
    fw.t.close()
    return qemu


def test_static(rep, ip, qemu, start_qemu):
    """Sabit adres: eski adres bırakılır, elektrik kesilse de yeni adresle açılır, otomatiğe dönülür"""
    fixed = "192.168.50.99"
    t = Telnet(23)
    t.login(PASSWORD)
    for key, value in (("ag.ip", fixed), ("ag.maske", "255.255.255.0"), ("ag.gecit", PC)):
        t.command(f"config {key} {value}")
    t.send("config net.mode static\r\n")          # adres değişince bu bağlantı kopar
    time.sleep(3)
    t.close()
    test_net.HOST = fixed
    rep.check(run("ping", "-c", "2", "-W", "2", fixed)[0] == 0 and run("ping", "-c", "1", "-W", "2", ip)[0] != 0,
              "sabit adres: yeni adres yanit veriyor, eskisi birakildi")
    qemu.kill()
    qemu.wait(10)
    qemu = start_qemu()
    if rep.check(test_net.wait_boot(23, qemu), "sabit adres: yeniden acilista korunuyor"):
        t = Telnet(23)
        t.login(PASSWORD)
        out = t.command("host zerux.lan", 20)   # DNS yazılmadı: ağ geçidine sorulur
        rep.check("192.168.50.7" in out, "sabit adres: DNS verilmezse ag gecidi kullaniliyor", repr(out[-200:]))
        t.send("config net.mode auto\r\n")
        time.sleep(5)
        t.close()
        test_net.HOST = ip
        rep.check(run("ping", "-c", "2", "-W", "2", ip)[0] == 0, "sabit adres: otomatige donunce DHCP adresi geri geldi")
    return qemu


def main():
    image, fat_lba, build, mem = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    if os.environ.get("ZERUX_LAN") != "1":
        missing = [t for t in ("unshare", "ip", "dnsmasq", "curl", "nmap") if not shutil.which(t, path=os.environ["PATH"] + ":/usr/sbin:/sbin")]
        if missing:
            sys.exit(f"test-lan: eksik program: {', '.join(missing)}")
        os.environ.update(ZERUX_LAN="1", PATH=os.environ["PATH"] + ":/usr/sbin:/sbin")
        # --kill-child: betik kesilirse QEMU ve dnsmasq geride kalmasın
        os.execvp("unshare", ["unshare", "-Urn", "--pid", "--fork", "--kill-child", sys.executable, *sys.argv])

    for cmd in ("ip link set lo up", "ip tuntap add dev tap0 mode tap", f"ip addr add {PC}/24 dev tap0", f"ip addr add {PC2}/24 dev tap0",
                "ip link set tap0 up"):
        subprocess.run(cmd.split(), check=True)
    rep = test_net.Report(os.path.join(build, "test-lan.log"))
    test_net.make_image(image, fat_lba, build, SERVICES)
    path = {n: os.path.abspath(os.path.join(build, f"test-lan-{n}.log")) for n in ("lease", "dns", "serial", "debug")}
    for p in path.values():
        if os.path.exists(p):
            os.remove(p)
    procs = []

    def start_qemu():
        n = len(procs)                          # her açılışın kendi logu olsun
        serial, debug = (path[k].replace(".log", f"{n}.log" if n > 1 else ".log") for k in ("serial", "debug"))
        serials.append(serial)
        q = subprocess.Popen([
            os.environ.get("ZERUX_QEMU", "qemu-system-i386"), "-drive", f"format=raw,file={image}", "-m", mem, "-smp", "4", "-no-reboot", "-display", "none",
            "-monitor", "none", "-device", "VGA,vgamem_mb=16,xres=1024,yres=768", "-serial", f"file:{serial}", "-debugcon", f"file:{debug}",
            "-netdev", "tap,id=n1,ifname=tap0,script=no,downscript=no", "-device", f"rtl8139,netdev=n1,mac={MAC}"],
            stdin=subprocess.DEVNULL)
        procs.append(q)
        return q

    serials = []
    try:
        procs.append(subprocess.Popen([
            "dnsmasq", "-d", "-C", "/dev/null", "-i", "tap0", "--bind-interfaces", "--no-resolv", "--no-hosts",
            "--dhcp-range=192.168.50.20,192.168.50.60,255.255.255.0,1h", "--address=/zerux.lan/192.168.50.7",
            f"--dhcp-leasefile={path['lease']}", "--log-dhcp"], stdin=subprocess.DEVNULL, stdout=open(path["dns"], "w"), stderr=subprocess.STDOUT))
        qemu = start_qemu()
        rep.line("[TEST] ZeruX aciliyor (tap0, 192.168.50.0/24)...")
        ip = wait_lease(path["lease"])
        if rep.check(ip, "dhcp: dnsmasq ZeruX'a adres verdi", f"bkz. {path['dns']}"):
            rep.line(f"       ZeruX: {ip}, bu bilgisayar: {PC}")
            test_net.HOST, test_net.HERE, test_net.LISTEN = ip, PC, PC
            if rep.check(test_net.wait_boot(23, qemu), "acilis: telnet servisi yanit veriyor", f"bkz. {path['serial']}"):
                tests = (("ag", lambda: test_wire(rep, ip)), ("http", lambda: test_http(rep, ip)),
                         ("telnet", lambda: test_net.test_telnet(rep, 23)),
                         ("ftp", lambda: test_net.test_ftp(rep, 2121, test_net.FTP_DATA_PORT)),
                         ("ftp", lambda: test_curl_ftp(rep, ip, build)),
                         ("istemci", lambda: test_net.test_client(rep, 23, 2121, test_net.FTP_DATA_PORT)),
                         ("dns", lambda: test_dns(rep)), ("kesinti", lambda: test_outage(rep)), ("guvenlik duvari", lambda: test_firewall(rep, ip)))
                for name, test in tests:
                    try:
                        test()
                    except (OSError, EOFError, test_net.ftplib.Error, subprocess.SubprocessError) as e:
                        rep.check(False, f"{name}: test yarida kaldi", f"{type(e).__name__}: {e}")
                try:
                    qemu = test_static(rep, ip, test_persistence(rep, ip, qemu, start_qemu), start_qemu)
                except (OSError, EOFError, subprocess.SubprocessError) as e:
                    rep.check(False, "kalicilik: test yarida kaldi", f"{type(e).__name__}: {e}")
                rep.check(procs[-1].poll() is None, "sistem: testlerden sonra hala calisiyor")
    finally:
        for p in procs:
            p.terminate()
        for p in procs:
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                p.kill()

    text = "".join(open(s, encoding="utf-8", errors="replace").read() for s in serials)
    rep.check(not any(x in text for x in ("KERNEL PANIC", "kernel oops", "process fault")), "sistem: panic, oops veya cokme yok",
              f"bkz. {path['serial']}")
    rep.line(f"=== SONUC: {rep.passed}/{rep.passed + rep.failed} yerel ag testi basarili ===")
    return 1 if rep.failed else 0


def test_dns(rep):
    """DNS adresi de DHCP'den gelir: ZeruX adı dnsmasq'a sorar"""
    t = Telnet(23)
    try:
        t.login(PASSWORD)
        out = t.command("host zerux.lan", 20)
        rep.check("has address 192.168.50.7" in out, "dns: DHCP'nin bildirdigi sunucudan ad cozuluyor", repr(out[-200:]))
    finally:
        t.close()


if __name__ == "__main__":
    sys.exit(main())
