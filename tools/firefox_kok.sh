#!/bin/bash
# ZeruX OS — Firefox'lu Linux kök klasörü (ZeruX'ta /linux)
#
# Kullanım: tools/firefox_kok.sh KLASOR        sonra: make ARCH=x86_64 LINUX_ROOT=KLASOR
#
# Hiçbir şey indirilmez: programlar ve kitaplıkları bu bilgisayardan kopyalanır (x86_64 Debian/Kali).
# Gereken paketler: firefox-esr libasound2-plugins xvfb x11-apps x11-utils fonts-dejavu-core curl bash dash
# KLASOR yoksa ya da boşsa çalışır: var olanın üstüne yazmaz.
set -euo pipefail
R=${1:?kullanim: firefox_kok.sh KLASOR}
L=usr/lib/x86_64-linux-gnu
FF=/usr/lib/firefox-esr
[ ! -e "$R" ] || [ -z "$(ls -A "$R")" ] || { echo "$R bos degil"; exit 1; }
for p in Xvfb xkbcomp curl; do command -v $p >/dev/null || { echo "$p kurulu degil"; exit 1; }; done
[ -x $FF/firefox-esr ] || { echo "firefox-esr kurulu degil"; exit 1; }

mkdir -p "$R"/{tmp,run,dev,home/user/p,var/tmp,var/lib/xkb,var/cache/fontconfig}
mkdir -p "$R"/etc/{ssl/certs,X11} "$R"/usr/{bin,lib64,lib/ssl,lib/X11,lib/locale} "$R/$L"
mkdir -p "$R"/usr/share/{X11,fonts/truetype,icons,glib-2.0,locale,pixmaps}
R=$(cd "$R" && pwd)
ln -s usr/bin "$R/bin"; ln -s usr/lib "$R/lib"; ln -s usr/lib64 "$R/lib64"; chmod 1777 "$R/tmp"

# Programlar
for p in bash dash ls cat grep cp mv ln chmod stat df mkdir rm env sort sed tr cut diff tar gzip sha256sum find curl head tail seq date id sleep timeout \
         Xvfb xkbcomp xdpyinfo xwininfo xclock xeyes xmessage; do
    at=$(command -v $p) || { echo "  ($p yok, atlandi)"; continue; }
    cp -L "$at" "$R/usr/bin/"
done
ln -s dash "$R/usr/bin/sh"
cp -rL $FF "$R/usr/lib/"
rm -f "$R"/usr/lib/firefox-esr/{crashreporter,pingsender,libmozinference.so}
rm -rf "$R"/usr/lib/firefox-esr/distribution         # dağıtımın kendi yer imleri (Kali: OffSec, Exploit-DB...) ve ayarları

# Kitaplıklar: yukarıdakilerin ve çalışırken açılanların (dlopen) bütün bağımlılıkları
{
    ls "$R"/usr/bin/* $FF/*.so $FF/firefox-esr $FF/glxtest
    for l in libXcursor.so.1 libXtst.so.6 libXss.so.1 libasound.so.2 libXinerama.so.1 libnss_dns.so.2 libnss_files.so.2 libsoftokn3.so libfreebl3.so libfreeblpriv3.so \
             libnssckbi.so; do ls /$L/$l; done
    ls /$L/gdk-pixbuf-2.0/*/loaders/*.so /$L/alsa-lib/libasound_module_pcm_oss.so
} 2>/dev/null | while read -r p; do
    { ldd "$p" 2>/dev/null || true; } | { grep -o '/[^ ]*' || true; }
    case $p in /$L/*) echo "$p";; esac
done | { grep -v firefox-esr || true; } | sort -u | while read -r l; do
    [ -e "$R/$L/$(basename "$l")" ] || [ ! -e "$l" ] || cp -L "$l" "$R/$L/"
done
cp -L /$L/libgcc_s.so.1 "$R/$L/"
cp -L /lib64/ld-linux-x86-64.so.2 "$R/usr/lib64/"
[ ! -d /$L/gdk-pixbuf-2.0 ] || cp -rL /$L/gdk-pixbuf-2.0 "$R/$L/"

# Ses: ALSA'nın hazır "oss" eklentisi ZeruX'un /dev/dsp'sine yazar. Hızı ZeruX çevirir, örnek biçimini ALSA
mkdir -p "$R/$L/alsa-lib" "$R/usr/share/alsa"
cp -L /$L/alsa-lib/libasound_module_pcm_oss.so "$R/$L/alsa-lib/"
cat > "$R/usr/share/alsa/alsa.conf" <<'F'
pcm.zerux { type oss device /dev/dsp }
pcm.!default { type plug slave.pcm zerux }
F

# Veri: sertifikalar, klavye, yazı tipi, simge, dil
cp -L /etc/ssl/certs/ca-certificates.crt "$R/etc/ssl/certs/"
cp -L /usr/lib/ssl/openssl.cnf "$R/etc/ssl/" 2>/dev/null || true
ln -s /etc/ssl/certs/ca-certificates.crt "$R/usr/lib/ssl/cert.pem"; ln -s /etc/ssl/openssl.cnf "$R/usr/lib/ssl/openssl.cnf"
for d in xkb locale app-defaults; do [ ! -d /usr/share/X11/$d ] || cp -rL /usr/share/X11/$d "$R/usr/share/X11/"; done
[ ! -d /etc/X11/app-defaults ] || cp -rL /etc/X11/app-defaults "$R/etc/X11/"
cp -rL /etc/fonts "$R/etc/"; cp -rL /usr/share/fontconfig "$R/usr/share/"; cp -rL /usr/share/fonts/truetype/dejavu "$R/usr/share/fonts/truetype/"
cp -rL /usr/share/mime "$R/usr/share/"; cp -rL /usr/share/icons/Adwaita "$R/usr/share/icons/"; cp -rL /usr/share/glib-2.0/schemas "$R/usr/share/glib-2.0/"
cp -rL /usr/lib/locale/C.utf8 "$R/usr/lib/locale/"
cp -L /etc/localtime /etc/os-release "$R/etc/"
cp $FF/browser/chrome/icons/default/default64.png "$R/usr/share/pixmaps/firefox.png"       # ZeruX'un dock'undaki simge

# Hesap ve ağ adları. 10.0.2.3 QEMU'nun DNS sunucusudur: gerçek ağda DNS=... ile değiştirin
echo zerux > "$R/etc/hostname"
head -c 16 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$R/etc/machine-id"
echo "nameserver ${DNS:-10.0.2.3}" > "$R/etc/resolv.conf"
echo "127.0.0.1 localhost zerux" > "$R/etc/hosts"
echo "hosts: files dns" > "$R/etc/nsswitch.conf"
printf 'root:x:0:0::/root:/bin/sh\nuser:x:1000:1000::/home/user:/bin/bash\n' > "$R/etc/passwd"
printf 'root:x:0:\nuser:x:1000:\n' > "$R/etc/group"

# Firefox'un kendi korumalı alanı seccomp ve ad alanı ister; ZeruX'ta yok
cat > "$R/usr/bin/firefox" <<'F'
#!/usr/bin/dash
# ZeruX'ta: linuxekran /usr/bin/firefox [adres]
export HOME=/home/user XDG_RUNTIME_DIR=/run LANG=C.UTF-8 GDK_BACKEND=x11 NO_AT_BRIDGE=1 DBUS_SESSION_BUS_ADDRESS=disabled:
export MOZ_CRASHREPORTER_DISABLE=1 MOZ_DISABLE_CONTENT_SANDBOX=1 MOZ_DISABLE_GMP_SANDBOX=1 MOZ_DISABLE_RDD_SANDBOX=1
export MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1 MOZ_DISABLE_UTILITY_SANDBOX=1
exec /usr/lib/firefox-esr/firefox-esr --no-remote --profile /home/user/p "$@"
F
chmod 755 "$R/usr/bin/firefox"
cat > "$R/home/user/p/user.js" <<'F'
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("datareporting.policy.dataSubmissionEnabled", false);
user_pref("toolkit.telemetry.enabled", false);
user_pref("app.update.enabled", false);
user_pref("browser.aboutwelcome.enabled", false);
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("browser.newtabpage.enabled", false);
user_pref("extensions.update.enabled", false);
user_pref("app.normandy.enabled", false);
user_pref("services.settings.server", "");
user_pref("browser.safebrowsing.malware.enabled", false);
user_pref("browser.safebrowsing.phishing.enabled", false);
user_pref("browser.safebrowsing.downloads.enabled", false);
user_pref("network.captive-portal-service.enabled", false);
user_pref("network.connectivity-service.enabled", false);
user_pref("dom.push.enabled", false);
user_pref("browser.region.update.enabled", false);
user_pref("network.trr.mode", 5);
user_pref("gfx.webrender.software", true);
user_pref("layers.acceleration.disabled", true);
user_pref("layers.gpu-process.enabled", false);
user_pref("webgl.disabled", true);
user_pref("media.av1.enabled", false);
user_pref("fission.autostart", false);
user_pref("dom.ipc.processCount", 1);
user_pref("dom.ipc.processPrelaunch.enabled", false);
user_pref("network.process.enabled", false);
user_pref("extensions.webextensions.remote", false);
user_pref("security.sandbox.content.level", 0);
user_pref("dom.max_script_run_time", 0);
user_pref("dom.ipc.tabs.shutdownTimeoutSecs", 0);
user_pref("browser.startup.homepage", "https://tr.wikipedia.org/");
user_pref("browser.startup.page", 1);
user_pref("browser.toolbars.bookmarks.visibility", "never");
F
du -sh "$R"
