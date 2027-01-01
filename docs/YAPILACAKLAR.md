# ZeruX — Yapılacaklar Listesi ve Yol Haritası

> Bu dosya, yapılan konuşmalarda alınan kararları ve kalan işleri tek yerde tutar.
> Her iş bitince `[ ]` → `[x]` yapın; yeni karar alınınca ilgili bölüme ekleyin.
> Son güncelleme: 2026-12-28

---

## 0. İlkeler (bunlar değişmez)

- **Kernel kalp, programlar organ.** Kernel küçük ve sağlam kalır: CPU, bellek, işlemler,
  zamanlayıcı, dosya sistemi, sürücüler, TCP/IP çekirdeği. Geri kalan her şey
  (HTTP, PNG/HTML motorları, uygulamalar, masaüstü uygulamaları) kullanıcı alanında ELF olur.
- **Linux değil ZeruX.** Linux ve Windows'taki iyi çözümler alınır, birebir kopyalanmaz.
  Örnekler: oops modeli (Linux), explorer.exe gibi masaüstünün çökünce sistemi düşürmemesi
  (Windows), "her şey dosya + ctl dosyası" (Plan 9), servis yöneticisi (Windows SCM + init).
- **ABI'yi bozma.** Syscall numaraları ve struct düzenleri yalnızca `include/zerux/abi.h`
  dosyasında tanımlanır; var olan bir numaranın anlamı değişmez, yenileri sona eklenir.
  Ayrıntı: [ABI.md](ABI.md).
- **Önce sağlamlık.** Yeni özellikten önce panic vermeyen kernel. Kritik olmayan görev
  çökerse yalnızca o görev ölür.
- **Lisans.** Linux kodu (GPL-2.0) okunabilir ama birebir/yakın çeviri alınmaz.
  Davranış spesifikasyondan veya BSD/MIT lisanslı projelerden (FreeBSD, Haiku, SerenityOS,
  TinyUSB, EDK2) öğrenilip kod kendimiz yazılır.
- **Hedef donanımla en iyi uyum (2026-12-27).** ZeruX, Foxconn H55MXV-LE + Core i3-540 üzerinde
  olabildiğince iyi çalışacak (bölüm 13). Yeni sürücü ve kernel kararlarında önce bu makine
  düşünülür; QEMU geliştirme ve test ortamıdır, hedef değildir.

---

## 1. Tamamlananlar

- [x] **Güvenlik/hata düzeltmeleri (18 madde):** ELF argv taşması, ELF segment sınır
      kontrolü, `vmm_free_dir` sızıntısı, DNS taşma/OOB/spoofing, pipe EOF ve sızıntı,
      FAT32 vnode havuzu, firewall giden trafik + MAC filtresi + kural sırası, zombi görev,
      TCP connect bloklama, WebSocket yarışı, kullanıcı stack koruması, 64 KB ELF sınırı.
- [x] **Masaüstü simgeleri:** tek tık seçer, çift tık açar, açık uygulama öne gelir, kademeli pencere.
- [x] **Aşama 1 — ABI temizliği:** tek fd modeli, `stat/fstat/lseek/dup/dup2/chdir/getcwd/
      mkdir/unlink/rmdir/getppid/spawnve/execve`, fd/cwd/ortam mirası, errno, `environ`,
      `abitest` (53/53 geçti).
- [x] **Aşama A — kernel sağlamlaştırma + UART:**
  - [x] Seviyeli log (`kerr/kwarn/kinfo/kdbg`), `loglevel`, açılış özeti, `dmesg`
  - [x] Açılış testleri kaldırıldı → `selftest` komutu
  - [x] Oops modeli: kritik olmayan thread çökerse sistem ayakta kalır
  - [x] Ağ `netd`, masaüstü `desktop`, log yazıcı `klogd` thread'lerine taşındı
  - [x] GUI terminali: worker thread + pipe ile stdin/stdout, Ctrl+C
  - [x] FAT32 sürücü kilidi
  - [x] Panik ekranı framebuffer'da, çağrı yığını raporu
  - [x] Ölü kod silindi (`gui.c`, usermode demo, istisna testleri, `drivers/shell.c`)
  - [x] `mkfat32.py` resimleri küçültüyor (Pillow)
  - [x] `timer_sleep_ms` sonsuz bekleme hatası, `gfx_put_pixel` çizmeme hatası
- [x] **Aşama B (1. kısım) — ilk organ nakli:**
  - [x] HTTP + WebSocket sunucusu kullanıcı alanına taşındı (`HTTPD.ELF`)
  - [x] Kullanıcı alanı servis yöneticisi `INIT.ELF` + `/disk/fat0/CFG/SERVICES.CFG`
  - [x] Kernel dosya arayüzleri: `/live/{dmesg,netstats,pcap,ctl}`, `/wire/console`
  - [x] `poll` (46) ve `wait` (47, WNOHANG) syscall'ları
  - [x] libc: `malloc/free`, `snprintf`, `poll`, `wait`, yeni string fonksiyonları
  - [x] **Doğrulanmadı:** derlenip QEMU'da denenmeli (httpd, init, web terminali)
        → 2026-12-26'da `make test` ile doğrulandı; web terminali sonra kaldırıldı (bölüm 2.2)

---

## 2. Test altyapısı

Amaç: değişikliklerin bir şeyi bozup bozmadığını ekrana bakmadan, tek komutla görmek.

```
make test                    # ekransız QEMU; sonuç make'in çıkış kodunda
make test TEST_TIMEOUT=600   # yavaş makinede süreyi uzat (varsayılan 300 sn)
```

Tam çıktı `build/test.log` dosyasındadır. `make test` ayrı bir imaj (`zerux-test.img`) kullanır;
normal imaja dokunmaz. Çalışan sistemde kernel testleri `selftest`, program testleri
`abitest` ve `systest` komutlarıyla elle de çalıştırılabilir.

- [x] `make test` + `isa-debug-exit` (16 = başarılı, 17+n = n hata, 126 = panic) + `tools/test_report.py`
- [x] Test modu: `/disk/fat0/CFG/BOOT.CFG` içinde `test=1` (aynı dosya: `loglevel=`, `init=`)
- [x] Ortak çıktı biçimi: `[PASS] grup: açıklama` / `[FAIL] …`, sonda `=== SONUC: X/Y ===`
- [x] **Kernel testi** (`kernel/tests/selftest.c`): bellek, görevler, oops kurtarma, VFS, pipe,
      FAT32, ELF, loopback TCP, firewall, DNS, pencere, PNG, HTML; her grupta sızıntı ölçümü
- [x] **Sistem testi** (`user_apps/bin/systest.c`): malloc, hatalı işaretçiler, işlemler, pipe,
      httpd, WebSocket, ftpd; spawn sızıntı ölçümü
- [x] İlk `make test` çalıştırması (Kali): 193 geçti, 5 kaldı. Kalanların nedenleri düzeltildi:
      systest'in 64 KB'lık yığın çerçevesi ve httpd'nin yanlış Base64 dolgusu.
- [x] **Doğrulanmadı (2026-12-26 düzeltmeleri):** aşağıdaki 2.1 yalnızca libclang ile
      denetlendi; gcc/nasm ile derlenip 64, 96, 128 ve 256 MB ile çalıştırılmalı
      (`make test TEST_MEM=128M`).
      → **Doğrulandı (Kali, 2026-12-26):** dört bellek boyutunda da 261 geçti, 0 kaldı.

Yeni bir hata düzeltildiğinde onu yakalayan test de eklenir.

### 2.1 Dış inceleme düzeltmeleri (2026-12-26)

Yalnızca kaynakta doğrulanan bulgular düzeltildi. (T) = regresyon testi var.

- [x] Syscall'lar kullanıcı aralığının tamamını denetler; `SYS_INFO/TIME/GUI` kernel'e yazamaz/okuyamaz (T)
- [x] `VirtualAlloc/Free`, `sbrk`: yalnızca işlemin kendi heap'i, ya hep ya hiç, sayfalar geri verilir (T)
- [x] Semafor/mutex/olay: tür denetimi, zaman aşımı, üst sınır; ölen görev kuyrukta kalmaz (T)
- [x] ZXAPI'nin yazılmamış işlevleri başarı uydurmaz, `NOT_SUPPORTED` döner (T)
- [x] userfs ofset taşması ve düğüm tükenmesi; `O_TRUNC` yerinde boşaltır; açma kipi denetlenir (T)
- [x] FAT32: vnode önbelleği dolunca geri kazanılır; silinmiş dosyaya yazma yeni dosyayı bozmaz (T)
- [x] `vmm_free_dir` ortak kernel tablolarını serbest bırakamaz (T)
- [x] 128 MB ve üstü RAM'de çökme: PMM 128 MB'ta sınırlandı (fazlası kullanılmaz, uyarı basılır)
- [x] Kesme/syscall girişlerinde `cld` (T: DF=1 ile syscall)
- [x] httpd yönetim arayüzü varsayılan olarak yalnızca 127.0.0.1'e açık (T); Base64 dolgusu (T)
- [x] TCP: sarma güvenli sıra karşılaştırması, sağlama denetimi, RST/ACK doğrulaması, rastgele ISN
- [x] DHCP: durum makinesi, seçenek sınırları, rastgele xid; UDP tek baytlı sağlama
- [x] Konsol: `%02x` biçimi, `cd/mkdir/rm/edit` VFS üzerinden; `ping` gerçek kayıp oranı
- [x] Boot: E820 tamponu sınırlı ve VBE tamponuyla çakışmıyor, disk okuma yeniden denenir, A20 denetlenir
- [x] 24 bpp ekranlarda `fb_present` satırları doğru çevirir; derlemede SSE/MMX kapalı

### 2.2 Uzaktan yönetim, telnet ve FTP (2026-12-27)

**Karar:** dışarıya açık tek yönetim yolu telnettir. Dışarıya masaüstü verilmez.

- [x] Web yönetimi kaldırıldı: `/api`, WebSocket terminali, `--remote-admin`, `/wire/console` (T)
- [x] Web masaüstü (`desktop.js`, `style.css`) disk imajına konmuyor; kaynakları `web/` altında duruyor
- [x] httpd yalnızca web dosyası sunar, varsayılan olarak kapalı (T)
- [x] **`TELNETD.ELF`:** port 23, standart istemciler, seçenek pazarlığı, satır düzenleme, geçmiş,
      Ctrl+C, program girdisi/çıktısı, her oturum ayrı işlem, en çok 4 oturum (T)
- [x] Parola kaynak kodda değil: `/disk/fat0/CFG/LOGIN.CFG`, yoksa ilk açılışta rastgele üretilir (T)
- [x] ftpd: kısa dosya uzunun üzerine yazılınca eski içeriğin kalması, dizin denetimi, disk ve
      bağlantı hatalarının bildirilmesi, susan istemcide takılma (T)
- [x] ftpd: `EPSV/PASV/NLST/SIZE`; curl ve Python ftplib gibi standart istemciler bağlanabilir (T)
- [x] ftp istemcisi: girdi bitince sonsuz döngü, sunucuda olmayan dosya için boş yerel dosya (T)
- [x] `kill <pid>` konsol komutu (T); `ping <adres> [sayı]` tampona yazarken kendiliğinden biter (T)
- [x] `/live/ctl` komutları çağıranın dizininde çalışır; komut sırasında öldürülen işlem kilidi tutmaz
- [x] Dinleyen sokette `poll()` bekleyen bağlantıyı bildirir (T)
- [x] **`make test-net`:** bu bilgisayardan QEMU'nun ağ kartı üzerinden telnet + ftplib testi
- [x] Gerçek donanım için: seri port gönderimi FIFO'yu bekler (sınırlı süre), aynı IRQ hattını
      4 sürücü paylaşabilir, DHCP yanıt gelmezse yeniden dener, kapatılamayan makinede konsol donmaz
- [x] **Doğrulanmadı (2026-12-27):** bu bölüm libclang ile denetlendi; `make test` ve
      `make test-net` ile çalıştırılmalı. (T) işareti olmayanların testi henüz yok.
      → **Çalıştırıldı (Kali, 2026-12-27, 64 MB):** test-net 28/28, systest 112/112, abitest 53/53,
      kernel 121/122. Kalan tek hata (`elf: bellek sizintisi`, 232 bayt) test zamanlamasıydı:
      telnetd parolasını ELF testi sürerken üretiyordu. Testler artık port 23 açılınca başlıyor (2.3).

### 2.3 Tema ve grafik düzeltmeleri (2026-12-27)

- [x] Yeni duvar kağıdı, açılış ekranı, logo, Terminal ve Görevler simgeleri (`assets/zerux_*.png`) (T)
- [x] Bütün arayüz renkleri tek dosyada: `kernel/include/theme.h`
- [x] Simgeler imaja çizildikleri boyutta konuyor: kernel ölçeklemez, kenarlar pürüzsüz
- [x] Simge etiketi ve pencere başlığı saydam zeminli yazılıyor (T)
- [x] Birden çok hasar dikdörtgeni: uzak iki değişiklik tüm ekranı yeniden çizdirmez (T)
- [x] VRAM'e yalnızca kırpma alanındaki kısım kopyalanıyor
- [x] Framebuffer write-combining (PAT); PAT yoksa eskisi gibi (T: yalnızca sayfa bayrağı, hız ölçülmedi)
- [x] Masaüstü döngüsü sabit 20 ms aralıklı (eskiden 20 ms + çizim süresi)
- [x] BMP resimleri opak yükleniyor; ölçeklenince görünmez olmuyor (T)
- [x] Desteklenmeyen çözünürlük/renk derinliği gölge tamponu taşırmak yerine reddediliyor
- [x] FAT32: FAT sektörü ve dosya konumu önbelleği; sıralı okuma zinciri baştan yürümez (T)
- [x] Simge seçimi ve pencere odağı değişince ekran hemen yenileniyor
- [x] Görev çubuğunda yıl "20" yerine doğru yazılıyor; 1 baytlık dizi taşması giderildi
- [x] **Doğrulanmadı:** bu bölüm libclang ile denetlendi, disk imajı üretildi; QEMU'da
      `make test` ve `make run` ile denenmeli.
      → **Doğrulandı (Kali, 2026-12-27, 64 MB):** 302 geçti, 0 kaldı; açılış 3,8 sn'den 1,9 sn'ye indi.

### 2.5 Ağ organları: UDP, DNS, HTTP (2026-12-27)

- [x] UDP soketleri: `socket(SOCK_DGRAM)`, `bind`, `connect`, `poll`, `sendto` (48), `recvfrom` (49) (T)
- [x] `libznet` (statik kütüphane): `net.h` + `libc/resolv.c` (DNS), `http.h` + `libc/http.c` (T)
- [x] `WGET.ELF` ve `HOST.ELF`; kernel'deki `wget`, `host`, `http_client.c`, `http_parser.c` kaldırıldı (T)
- [x] `httpd` aynı HTTP okuyucusunu kullanır (T)
- [x] `connect` artık nedenini söyler: `ECONNREFUSED` / `ETIMEDOUT` (T)
- [x] Ethernet sınırı 1500 yerine 1514 bayt (başlık dahil): tam boy paketler sessizce düşüyordu (T)
- [x] **Doğrulanmadı:** libclang ile denetlendi; `make test` ve `make test-net` ile çalıştırılmalı.

### 2.4 Konsol denemesinde bulunanlar (2026-12-27)

- [x] `ping`: yanıt vermeyen adreste konsol sonsuza dek bekliyordu; artık 4 paket (veya verilen sayı)
      gönderip biter, yanıt gelmezse "Request timeout" yazar (T)
- [x] `ping 127.0.0.1` ve kendi adresi: loopback üzerinden yanıtlanır (T)
- [x] `help` komut adlarını yazmıyordu ("12s"): `cmd_printf` `%-12s` biçimini destekler (T)
- [x] `ls /` çıktısında `user` iki kez listeleniyordu (T)
- [x] `/proc/...` yazan başlıklar `/live/...` oldu; `help` durum dosyalarını gösterir
- [x] **Doğrulanmadı:** libclang ile denetlendi; `make test` ile çalıştırılmalı.
- [ ] Seri konsolda Ctrl+C çalışan kernel komutunu durdurmalı (bugün yalnızca klavyeden çalışır).

### 2.6 128 MB sınırı kaldırıldı (2026-12-27)

- [x] Kernel artık RAM'in ilk **1 GB**'ını kullanır (eskiden 128 MB). Kullanıcı alanı `0x50000000–0x80000000`'e
      taşındı; düzen `kernel/include/vmm.h`'de tek yerde (T)
- [x] Tek programın kullanabileceği bellek ~47 MB'tan ~766 MB'a çıktı (RAM yettiği sürece) (T)
- [x] E820: yarım sayfalar ve üst üste binen ayrılmış bölgeler artık serbest sayılmıyor (gerçek BIOS'lar için).
- [x] `make test-mem`: aynı testler 128 MB, 256 MB, 1 GB ve 6 GB RAM ile
- [x] **Doğrulanmadı:** libclang ile denetlendi; `make clean`, `make test`, `make test-mem` ile çalıştırılmalı.
      (`make clean` şart: eski adrese bağlanmış ELF'ler reddedilir.)
- **Neden higher-half değil:** o taşıma boot kodunu ve bütün DMA sürücülerini değiştirir; 1 GB'a kadar aynı
  sonucu bu küçük değişiklik veriyor. 1 GB'ın üstü için kmap ya da x86-64 gerekir (13.2).

### 2.7 Hata toplama (2026-12-27)

- [x] `make run` her çalıştırmanın loglarını `logs/<tarih_saat>/` klasörüne yazar: `zerux.log` (debug dahil
      bütün kernel çıktısı), `qemu.log` (triple fault, hatalı aygıt erişimi), `hatalar.log` (özet) (T)
- [x] Yol: kernel → QEMU hata ayıklama portu (0xE9) → dosya. Dosya sistemi kullanılmaz, panic'te de çalışır (T)
- [x] `BOOT.LOG`: son 4 KB yerine 16 KB halkanın tamamı; yazılırken başka görevlerin logu artık kaybolmuyor
- [x] **Doğrulanmadı:** özet programı Windows'ta denendi; kernel tarafı `make run` ve `make test-net` ile denenmeli.
- [ ] Gerçek makinede 0xE9 yoktur: seri kablo ya da `BOOT.LOG`. Panic raporunu yeniden başlatmadan sonra
      okuyabilmek için ayrılmış disk sektörlerine yazmak (AHCI sürücüsünden sonra).
- [ ] Program çıktısı (GUI terminali ve telnet içindeki stdout/stderr) loga girmez; yalnızca çökmeleri girer.

---

## 3. Aşama B'nin kalanı — ağ organları

- [x] **Kullanıcı alanına UDP soketleri** (şu an soket syscall'ları yalnızca TCP için denendi). → 2.5
- [ ] **DNS çözümleyici libc'ye** (`getaddrinfo` benzeri); kernel'deki `dns.c` kaldırılır.
      → Kütüphane yazıldı (`net_resolve`, 2.5). Kernel'deki `dns.c`'yi `ping` ve Aurora hâlâ kullanıyor;
      Aurora kullanıcı alanına taşınınca (bölüm 5) kaldırılacak.
- [x] **`libhttp` (statik kütüphane):** istemci + ayrıştırıcı + httpd'nin sunucu tarafı.
      Şu an aynı iş iki yerde: `kernel/apps/http_client.c` ve `apps/aurora/http_client.c`,
      ayrıca `kernel/net/http_parser.c`.
      → `libznet` içinde (2.5). Aurora'nın kendi istemcisi, tarayıcı taşınınca buna geçecek (bölüm 5).
- [x] **`WGET.ELF`:** libhttp kullanan küçük program; kernel'deki `wget` komutu ve
      `http_client.c` kaldırılır.
- [ ] (İleride) DHCP istemcisini de kullanıcı alanı servisine taşımayı değerlendir.
- [ ] (İleride) Paylaşılan kütüphane (`.so`/`.dll` benzeri) için dinamik yükleyici.

---

## 4. Aşama C — Kayıt defteri (`/cfg`)

- [ ] `rootfs`'teki boş `/cfg` dizinini diske bağla (`/disk/fat0/CFG`).
- [ ] İki katman: kernel yalnızca `/cfg/boot.cfg` okur (init yolu, log seviyesi, güvenli mod,
      test modu); geri kalanını kullanıcı alanı kütüphanesi okur (Windows'ta shell32 gibi).
- [ ] **Roller (Varsayılan uygulamalar):** `filemanager`, `browser`, `terminal`,
      `imageviewer`, `texteditor`… → ELF yolu. "explorer.exe yerine x.exe" mantığı.
- [ ] **Dosya açma sırası:** kullanıcı seçimi → uzantı→rol → dosya başı "magic" bayt
      (`7F ELF`, `89 PNG`) → "Birlikte aç".
- [ ] **Fiiller:** `open`, `edit`, `run` (Windows'tan).
- [ ] **Güvenlik ağı:** kayıtlı uygulama açılamazsa yerleşik olana dön; başarılı açılıştan sonra
      `/cfg` yedeklensin, açılış çökerse yedekten başlansın ("Son Bilinen İyi Yapılandırma").
- [ ] Ortam değişkenleri dosyası (`/cfg/environ`) — kernel'deki `kenv` buradan beslensin.
- [ ] `open <dosya>` komutu + kütüphane fonksiyonu (ShellExecute benzeri).
- [x] Ağ yapılandırması `/disk/fat0/etc/network/net.cfg` (küçük harfli, Linux tarzı) →
      `/cfg` düzenine taşınsın.

---

## 5. Aşama D — GUI'yi kullanıcı alanına açmak

> **Karar (2026-12-27):** kernel içinde kullanıcı uygulaması kalmayacak. Bu bölümü ayrı bir oturum yapıyor;
> adımlar, dosya sahipliği ve bitiş ölçütü: [GOREV_MASAUSTU.md](GOREV_MASAUSTU.md).
> Pencere yöneticisi ve compositor uygulamalar taşınana kadar kernel'de kalır.

- [x] **Karar:** pencere yöneticisi + compositor bir süre kernel'de kalsın mı
      (Windows `win32k.sys` modeli, önerilen ara durak) yoksa doğrudan kullanıcı alanı
      display server mı?
- [x] **Pencere syscall'ları (Adım 1 — libclang ile denetlendi, Kali'de `make test` bekliyor):**
      50..56 numaralı `ZX_SYS_WIN_{CREATE,DESTROY,MAP,DAMAGE,EVENT,SET,GET}` eklendi;
      4 KB sayfa hizalı paylaşılan yüzey (`0x200` / `VMM_FLAG_SHARED` bitiyle `vmm_free_dir` ve
      `user_pages_unmap` korumalı), katman desteği (`DESKTOP`/`NORMAL`/`TASKBAR`), pencere başına
      olay kuyruğu, klavye `0xE0`/F1–F12/değiştirici ve USB tekerlek olayları. Testler:
      `kernel/tests/selftest_gui.c`, `user_apps/bin/guitest.c`.
      Mevcut `SYS_GUI` (29) uyumluluk için korundu.
- [x] Görev sonlanınca pencereleri otomatik kapat (`ZX_OBJ_WINDOW` handle + `owner_pdir = NULL` güvenli temizlik).
- [x] **PNG + inflate + BMP → kullanıcı alanı kütüphanesi.** (`libzui`; kernel kopyası masaüstü taşınınca silinir)
- [x] **HTML motoru (dom, html_parser, url) → kütüphane.**
- [x] Uygulamaları taşı (her biri ayrı ELF): dosya gezgini, terminal, görev yöneticisi,
      firewall arayüzü, Aurora tarayıcı, masaüstü kabuğu.
- [x] **Dosya gezgini iyileştirmesi (bekleyen istek):** araç çubuğu (geri/ileri/üst/yenile),
      adres çubuğu, kenar çubuğu (konumlar), simgeli liste, sütunlar (ad/tür/boyut),
      kaydırma + klavye, çift tıkla aç, önizleme paneli, durum çubuğu, yeni klasör/sil
      (onaylı). Kayıt defterindeki rollerle dosya açma.
- [ ] (Uzun vade) Kernel yalnızca `/wire/fb0` + girdi aygıtı sunar, compositor kullanıcı alanında.

### 5.1 Durum (2026-12-27, ikinci oturum bıraktıktan sonra devralındı)

> Buradaki `[x]` = yazıldı ve libclang ile tür/sembol denetiminden geçti. Kali'de henüz derlenmedi, çalıştırılmadı.

- [x] Arayüz kütüphanesi `libzui.a` (Adım 2): tema, düğme, metin kutusu, menü, PNG/BMP, Türkçe yazı tipi
- [x] Terminal, Güvenlik Duvarı ve Görev Yöneticisi ayrı program (Adım 4): `user_apps/apps/<ad>/`,
      veri ve pencere kodu ayrı dosyada; masaüstü simgeleri artık bunları başlatıyor
- [x] Pencere API'si sağlamlaştırıldı: boyut değişirken çizen program sayfa hatası almaz; ölen ya da execve
      yapan programın penceresi hemen kapanır; piksel belleği kernel heap'inden değil çerçevelerden gelir;
      donmuş programı X'e ikinci tık sonlandırır
- [x] `firewall` konsol komutu tam: `status`, `policy`, `flush`, `reset`, `add` (alt ağ, yön, protokol, port, MAC, ad)
- [x] ★★★ Kali'de `make test` geçince `kernel/gui/{terminal,firewall,taskmgr}_app.c` silinsin. Bugün yalnızca
      ELF başlatılamazsa devreye giren yedektir.
- [x] ★★★ Dosya yöneticisi: `user_apps/apps/explorer/` (Adım 5), ardından masaüstü kabuğu (6), Ayarlar (7), Aurora (8)

---

### 5.2 Kali sonucu (2026-12-27, 5.1'deki kod)

- [x] `make clean` + derleme temiz; `kernel.bin` 294 380 / 409 600 bayt, 22 program
- [x] `make test` 443/443 (önceki 302) · `make test-net` 37/37 · `make run` 2,0 sn'de açıldı, panic/oops/hata 0
- [x] `make test-mem`: 128 MB, 256 MB ve 1 GB'ta 443/443. 6 GB bu kez denenemedi: test bilgisayarında boş bellek
      yoktu (2026-12-26'da 261 testle geçmişti). Artık bu durumda hata vermez, `ATLANDI` yazar
- [x] ★★★ **Ara sıra kalan test, nedeni bulundu ve düzeltildi:** ikinci 1 GB koşusunda `zui: gecerli 24bpp BMP`
      testi kaldı (439 geçti, 3 kaldı; diğer ikisi bunun sonucu). RAM miktarıyla ilgisi yoktu:
      `elf32_spawn()` yeni işlemi önce zamanlayıcıya ekliyor, heap adresini sonra yazıyordu. Araya zamanlayıcı
      girerse program `heap_end = 0` ile çalışıyor, `malloc` başarısız oluyordu. İşlem bu arada bitip toplanırsa
      serbest bırakılmış belleğe de yazılabilirdi
  - [x] Görev artık listeye en son, tamamen hazırken eklenir. Aynı yarış `kthread_create_arg` (argüman) ve
        pid sayacında da vardı, onlar da kapatıldı
  - [x] Test: `systest child-exit` her çalışmada `malloc` dener (30'dan fazla başlatma); `zuidemo` bellek
        ayrılamayınca testi sessizce atlamaz
  - [x] PMM çift ya da geçersiz sayfa bırakmayı loga yazar; NULL bırakmak 0. sayfayı boşa çıkaramaz (testli)
  - [x] **Doğrulanmadı:** Kali'de art arda koşulmalı: `make test-mem TEST_MEMS="1G 1G 1G 1G 1G"`

### 5.3 Kernel'i boşaltma, birinci kat (2026-12-27)

> **Karar (sıra değişti):** çok çekirdek öne alındı. Kernel'de ne kadar az kod kalırsa o kadar az kilit gerekir;
> bu yüzden önce boşaltma, hemen ardından SMP (10.1). Güvenlik temeli, masaüstü kabuğu, Ayarlar ve Aurora
> bundan sonra aynı sırayla sürer.
>
> `[x]` = yazıldı, tür/sembol denetiminden geçti. **Kali'de derlenmedi ve çalıştırılmadı.**

- [x] Dosya Gezgini ayrı program (`EXPLORER.ELF`, `user_apps/apps/explorer/`): geri/ileri/üst/yenile, adres
      çubuğu, konumlar, sağ tık menüsü, yeni klasör, kopyala/kes/yapıştır (klasörler dahil), yeniden adlandır,
      onaylı silme, özellikler, klavye kısayolları, metin ve resim önizleme. Testi: `explorer test`
- [x] `rename` syscall'ı (57), FAT32'de yeniden adlandırma ve taşıma. Hedef varsa üzerine yazmaz (`-EEXIST`);
      taşımada yeni girdi önce yazılır, elektrik kesilirse dosya kaybolmaz
- [x] Kernel içindeki terminal, gezgin, güvenlik duvarı ve görev yöneticisi silindi (1495 satır)
- [x] Çağrılmayan 40'tan fazla kernel fonksiyonu ve çizim yapmayan `vbe_terminal` silindi
- [ ] Gezgin: simge görünümü ve sütuna göre sıralama
- Kali sonucu (2026-12-27): `make test` 470/470, `TEST_SMP=1` 468/468, `make test-mem` 1 GB x 5 hepsi 470/470,
  `make test-net` 37/37. Yukarıdaki maddeler ve 10.1 temeli doğrulandı (`TEST_SMP=2` ve gerçek donanım hariç)
- [x] Resim Görüntüleyici (`RESIM.ELF`, `user_apps/apps/resim/`): sığdır, %5-%800 yakınlaştırma, sürükleyerek
      kaydırma, klasördeki önceki/sonraki resim. Gezgin PNG/BMP dosyalarını buna açtırır. Testi: `resim test`
- [x] Görev çubuğu: açık pencere düğmeleri (öne getir / küçült / geri getir), logo = masaüstünü göster, ağ durumu,
      iki satırlı saat ve tarih. Kapat ve yeniden başlat ikinci tıkla onaylanır
- [x] İkinci `INIT.ELF` çalışınca hemen kapanır (gezginden açılınca telnetd'yi durmadan yeniden başlatıyordu);
      dolu porta `bind` artık `EADDRINUSE` döndürür. Testi: `init test`
- [x] Türkçe Q klavye (varsayılan; `BOOT.CFG` `keyboard=us` ya da `keymap us` ile ABD): ğüşıöç, İ/I, AltGr, sayı
      takımı ve Num Lock. Pencere olayındaki karakter artık Unicode
- [x] Metin kutuları ve terminal: sol/sağ ok, Home, End, Delete ile satır içi düzenleme, Türkçe harf. Aurora'nın
      adres satırına ok tuşu artık "[A" yazmıyor
- [ ] Kernel konsolu ve Aurora adres satırı ASCII dışı harfi atlar; FAT32 adları (8.3) Türkçe harf kabul etmez
- Kali sonucu (2026-12-27): `make test` 491/491; Resim Görüntüleyici ve görev çubuğu ekranda görüldü
- [x] Görev çubuğunda ağ simgesi (IP yazısının yerine): bağlantı yokken sönük ve üstü çizili. Sol tık Ağ Durumu
      panelini açar (`AGPANEL.ELF`: IP, maske, ağ geçidi, DNS, MAC, arayüz, DHCP yenileme). Testi: `agpanel test`
- [x] Kablo durumu iki ağ kartından okunur; kablo takılınca DHCP beklemeden yeniden sorar
- [x] ★★★ Ayarlar uygulaması (`SETTINGS.ELF`, `user_apps/apps/settings/`), ilk bölüm **Ağ**: DHCP / sabit adres, maske,
      ağ geçidi, DNS. Ağ simgesine sağ tık `SETTINGS.ELF ag` ile açar (yönlendirme hazır; pencere başlığı "Ayarlar" olmalı)
- [x] Kernel'de kalan tek uygulama: Aurora (`kernel/gui/browser_app.c` + `apps/aurora/`, yaklaşık 2350 satır)
- [x] **Doğrulanmadı:** son beş madde libclang ile denetlendi; Kali'de `make clean && make test` ve `make run` ile denenmeli
- [x] Sonraki kat: Aurora + HTML motoru (yaklaşık 2000 satır), ardından masaüstü kabuğu
- [x] **Aurora ayrı program:** `AURORA.ELF` (`user_apps/apps/aurora/`). Kernel'de uygulama kalmadı; tarayıcı, HTML ayrıştırıcı,
      HTTP istemcisi ve yalnızca onların kullandığı pencere geri çağrıları silindi. İndirme alt işlemde (`libznet`), pencere donmaz.
      Yeni: ileri düğmesi, adres satırında ok tuşları ve Türkçe harf, tablo, ağdan resim, diskten sayfa, `chunked`.
      Gezgin `.HTM` dosyasını Aurora ile açar. Testi: `aurora test` (kernel'deki `html` test grubu oraya taşındı)
- [x] Açılış özeti INIT ve konsol başlamadan yazılır; satırlar birbirine karışmaz
- [ ] Kernel'deki `dns.c`'yi artık yalnızca `ping` kullanıyor: `ping` kullanıcı programı olunca silinecek (ham ICMP soketi ister)
- [ ] Aurora'da CSS (en azından `style="color/background"`) ve form gönderme yok; HTTPS için önce TLS kütüphanesi gerekir
- [x] **Doğrulanmadı:** Aurora ve ağ simgesi Kali'de `make clean && make test` ve `make run` ile denenmeli

## 6. Aşama E — Kullanıcılar ve yetkiler

> Ayrıntılı tasarım ve uygulama sırası: bölüm 18.

- [ ] Kullanıcı/grup modeli, dosya izinleri, çalıştırma izni.
- [x] `/live/ctl` şu an her işleme açık → yetki denetimi.
- [ ] Servislerin hangi kullanıcıyla çalışacağı (`SERVICES.CFG`'ye alan).

---

## 7. Sonraya bırakılanlar (GNU tarafı ve POSIX eksikleri)

- [ ] Kullanıcı alanı shell (`sh`): PATH, `$VAR`, `|`, `>`, iş kontrolü.
- [ ] coreutils: `cp`, `mv`, `rm`, `mkdir`, `ps` (`/live` üzerinden)… Kernel shell komutları
      acil durum konsolu olarak küçültülür; kullanıcı alanındaki `ls`/`cat` ile tekrar eden kopyalar kalkar.
- [ ] `fork`, sinyaller, `O_CLOEXEC`, gerçek tty katmanı. _(2026-12-29: `O_CLOEXEC` yapıldı)_
- [x] FAT32 uzun dosya adı (LFN) desteği; şu an yalnızca 8.3.

---

## 8. USB yol haritası (ayrı plan)

Mevcut durum: `usb.c`, `uhci.c`, `usb_hid_mouse.c` var (yalnızca UHCI, tek cihaz, yalnızca
HID boot mouse, hub/hotplug yok, bulk transfer yok). Önerilen sıra: **0 → 1 → 3 → 4 → 5**,
hub (2) sonra. xHCI en büyük iş (tek başına 1–5 toplamı kadar sürebilir).

- [x] **0.** QEMU'ya `piix3-usb-uhci` + `usb-mouse` ekle, mevcut mouse'u doğrula; gerçek
      donanımda `pci_dump_devices` ile denetleyicileri listele.
- [x] **1.** USB core refaktörü: cihaz başına durum, birden çok interrupt endpoint,
      enumeration'ı ayrı kernel thread'ine/iş kuyruğuna taşı (IRQ0 bağlamında olmamalı),
      root hub port-change ile hotplug, `bInterval`, config descriptor sınırını kaldır.
- [x] **2.** Hub sınıfı (0x09): port power, reset, status change, derinlik 1–2.
- [x] **3.** UHCI bulk transfer: endpoint başına data toggle, stall/halt temizleme, timeout.
- [x] **4.** Mass Storage (0x08/0x06/0x50, BOT + SCSI): Get Max LUN, CBW/CSW, INQUIRY,
      TEST UNIT READY, REQUEST SENSE, READ CAPACITY(10), READ(10), WRITE(10), reset recovery.
- [x] **5.** Block device katmanı: ATA ve USB aynı arayüz, sektör önbelleği, MBR/GPT tarama,
      FAT32'yi volume başına örnek yap (şu an `ata_read_sector` + sabit LBA 2048 + tek `g_bpb`),
      VFS'e unmount + cihaz çıkarılma. Hedef: `/disk/usb0` altında `ls`, `cat`.
- [ ] **6.** EHCI, sonra xHCI; BIOS legacy USB devri (UHCI `LEGSUP`, EHCI/xHCI handoff).
- [x] **7.** HID klavye; isteğe bağlı report descriptor ayrıştırma.
- [ ] QEMU testleri: `usb-storage` (FAT32 imajla), sonra `usb-ehci`, `qemu-xhci`.
- [x] `assets/usb/` içindeki eski kopyalar derlemeye girmiyor → silinsin.
- [ ] Gerçek donanım notları: Intel 5-serisi (H55) gibi chipset'lerde BIOS legacy ayarı
      denetleyiciyi önceden yapılandırmış olabilir; USB 2.0 bellekler UHCI companion portunda
      full-speed (12 Mbit) çalışır.
- Kaynaklar: USB 2.0 bölüm 9, Intel UHCI Design Guide, EHCI 1.0, xHCI 1.2, USB Mass Storage
  Bulk-Only 1.0, HID 1.11, SCSI SBC-3; OSDev wiki; FreeBSD `sys/dev/usb`, Haiku, SerenityOS,
  TinyUSB, EDK2 (UsbBusDxe, EhciDxe, XhciDxe, UsbMassStorageDxe).

---

## 9. Rust kullanımı (karar)

Rust, **dışarıdan gelen veriyi ayrıştıran** kodda kullanılacak (bellek güvenliği hatalarının
çoğu buradan çıktı). Çalışan C kodu sırf Rust olsun diye yeniden yazılmaz.

- [x] **Ön koşul — FPU/SSE durumu kaydı (Rust olsun olmasın gerekli):** görev değişiminde
      yalnızca genel yazmaçlar kaydediliyor. Görev başına `FXSAVE`/`FXRSTOR`
      (tercihen CR0.TS ile tembel kayıt). Aksi halde kayan nokta kullanan iki program
      birbirinin değerlerini bozar; Rust'ın i686 hedefi SSE2 kullanır. _(2026-12-28: görev başına `fxsave`/`fxrstor`)_
- [x] **Ön koşul — test altyapısı** (bölüm 2): Rust parçasının C sürümüyle aynı davrandığını doğrulamak için.
- [ ] **Derleme:** `make` tek giriş noktası kalır. `rust/` altında Cargo workspace;
      Makefile `cargo build --release` çağırır, çıkan `.a` linklemeye eklenir
      (C → gcc → `.o`, Rust → cargo → `.a`, hepsi → `ld`). Ayrı bash betikleri yok.
- [ ] **İlk deneme — kullanıcı alanı:** DNS çözümleyici (Aşama B'de zaten libc'ye taşınacak,
      güvenilmez ağ verisi işliyor, geçmişte 3 güvenlik hatası çıkardı). `#![no_std]`
      statik kütüphane, `extern "C"` arayüzle `wget.c` gibi C programlarından çağrılır.
- [ ] Başarılı olursa yeni ayrıştırıcı ağırlıklı kodlar baştan Rust: USB descriptor/Mass Storage,
      FAT32 uzun dosya adı (LFN), HTTP ayrıştırıcı, PNG/inflate, HTML ayrıştırıcı.
- [ ] **Kernel içinde Rust (sonra):** özel hedef tanımı (target JSON), muhtemelen nightly +
      `-Z build-std=core,alloc`, `kmalloc` üzerine `GlobalAlloc`, panic handler → kernel oops/panic.
      Ancak FPU/SSE kaydı düzeldikten ve nightly kabul edildikten sonra.
- Bedeli: katkı verenler `rustup` kurmalı ve iki dili bilmeli; ikili dosya biraz büyür;
  C↔Rust sınırındaki işaretçiler `unsafe` olarak doğrulanmalı.

---

## 10. Çok çekirdek (SMP)

Sıfırdan yazmak gerekmez ama kernel'in tek CPU varsayımı her yerde: kritik bölümler `cli`/`sti`
ile korunuyor (10 dosyada ~30 yer), tek `g_current_task`, tek TSS, eski 8259 PIC.
Yol: önce "büyük kernel kilidi" (Linux BKL / FreeBSD Giant), sonra inceltme.
Ön koşullar: test altyapısı (`make test` QEMU `-smp 2/4` ile tekrar tekrar), FPU/SSE kaydı.
Organlar kernel'den çıktıkça kilitlenecek kod azalır.

- [ ] **1. Hazırlık (tek çekirdekte yapılabilir, risksiz):** tüm `cli`'li bölümleri
      `spin_lock_irqsave/unlock` API'sine çevir (UP'de yine cli olarak derlenir);
      CPU başına veri yapısı (GS tabanı); `kmalloc`'a kilit.
- [ ] **2. Diğer çekirdekleri uyandır:** ACPI MADT ayrıştırma, LAPIC + IOAPIC (8259 PIC yerine),
      INIT-SIPI-SIPI + düşük bellekte gerçek mod başlatma kodu, CPU başına TSS/GDT girdisi,
      CPU başına LAPIC timer.
- [x] **3. Büyük kernel kilidi:** syscall/kesme girişinde tek global kilit; kullanıcı
      programları paralel, kernel kodu tek çekirdekte. _(2026-12-29: kilit yerine kernel ilk çekirdekte, programlar bütün çekirdeklerde)_
- [x] **4. Zamanlayıcı:** CPU başına çalışan görev; CPU başına kuyruk veya kilitli ortak kuyruk;
      yük dengeleme. _(2026-12-29: ortak kuyruk, programlar bütün çekirdeklerde)_
- [x] **5. TLB shootdown:** sayfa tablosu değişince diğer çekirdeklere IPI. _(2026-12-29)_
- [ ] **6. İnceltme:** zamanlayıcı, ağ, VFS/FAT32, pipe kendi kilitlerine; büyük kilit küçülür.

### 10.1 Temel (2026-12-27, öne alındı)

> `[x]` = yazıldı, tür/sembol denetiminden geçti. **Kali'de derlenmedi ve çalıştırılmadı.** Çekirdek uyandırma
> kodunun 16 bitlik kısmı burada hiç sınanamadı; ilk bakılacak yer `kernel/arch/smp_asm.asm`.

- [x] Çekirdekleri bulma: ACPI RSDP → RSDT → MADT (`kernel/arch/acpi.c`), uzunluk ve sağlama denetimli
- [x] Uyandırma: INIT-SIPI-SIPI, 0x6000'deki başlangıç kodu, çekirdek başına yığın (`kernel/arch/smp.c`).
      Yanıt vermeyen çekirdek yeniden uyutulur, sistem kalanlarla açılır
- [x] Uyanan çekirdekler `hlt`'de bekler, kesmeyle (IPI) iş alır: `smp_call()` / `smp_wait()`
- [x] `spinlock.h`; elle yazılmış bütün `pushf/cli` blokları `irq_save()`'e çevrildi (tek yerden kilide döner)
- [x] Diğer çekirdekte işlemci hatası olursa yalnızca o çekirdek durur
- [x] Testler (`smp` grubu): 200 tur iş dağıtma, 4 çekirdeğin aynı sayacı kilitle artırması. `make test` artık
      4 çekirdekle koşar (`TEST_SMP=1` ile tek), `make test-net` tek çekirdekle
- [x] Kapatma anahtarı: `CFG/BOOT.CFG` içinde `smp=0`. Durum: `cat /live/cpus`

**Bugünkü sınır:** görevler hâlâ yalnızca ilk çekirdekte çalışır. Programların paralel çalışması için sıra:

- [x] ★★★ **a.** Yukarıdaki temel Kali'de geçsin: `make test`, `make test TEST_SMP=1`, `make test TEST_SMP=2`
- [x] ★★★ **b.** Çekirdek başına veri: çalışan görev, TSS, GDT'de TSS girdisi, boşta görevi, `schedule()` sayaçları
- [x] ★★★ **c.** Büyük kernel kilidi: syscall, kesme ve hata girişinde alınır, kullanıcıya dönerken bırakılır.
      Derinliği görev başına tutulur; `task_block`/`task_sleep_ms` kilidi bırakıp uyanınca geri alır
      (`irq_save` bölgeleri uyuyabildiği için düz spinlock'a çevrilemez)
- [x] ★★★ **d.** Çekirdek başına LAPIC zamanlayıcısı ve ortak hazır kuyruğundan görev seçme
- [x] ★★★ **e.** Görev başına FPU/SSE kaydı (bugün hiç yok) ve sayfa tablosu değişince TLB kesmesi
- [ ] ★★ **f.** IOAPIC: aygıt kesmeleri 8259 yerine APIC'ten. **g.** Kilidi inceltme (bölüm 10, madde 6)

### 10.2 Önerilen ilk adım: öteki çekirdekler yalnızca program kodu çalıştırır (2026-12-29)

Kernel'de 172 `irq_save` bölgesi, açıkça kesme açan 10 kadar yer ve tek işlemciye güvenen ortak veri var. Hepsini bir anda kilide çevirmek panik
riskini büyütür. Daha küçük ve güvenli yol: **kernel kodu yine yalnızca ilk çekirdekte çalışır**, öteki çekirdekler hazır bir programı alıp
kullanıcı kodunu yürütür. Program sistem çağrısı yaptığında, hata verdiğinde ya da süresi dolduğunda ilk çekirdeğe geri verilir.

- Kazanç: hesap yapan programlar ve thread'ler gerçekten yan yana çalışır. Kernel'e büyük kilit gerekmez.
- Bedel: sık sistem çağrısı yapan program her seferinde el değiştirir. Bu yüzden yalnızca zaman dilimini sonuna kadar kullananlar verilir.

- [x] ★★★ **a.** Devir: kullanıcı kodundayken süresi dolan görev, yazmaçları kaydedilmiş hâlde öteki çekirdeğe verilir; dönüşte ilk çekirdek kaldığı yerden sürdürür
- [x] ★★★ **b.** Öteki çekirdeğin çağrı, hata ve kesme girişi hiçbir kernel verisine dokunmadan görevi bırakır (çekirdek başına TSS yığını)
- [x] ★★★ **c.** FPU/SSE: verirken ve alırken tam kayıt; ilk çekirdekteki tembel kayıt sürer
- [x] ★★★ **d.** TLB: işlemin bir thread'i başka çekirdekteyken `munmap`/`mprotect` önce onu geri çağırır, sonra tabloyu değiştirir
- [x] ★★ **e.** Thread'e özel veri (FS/GS) ve sayfa tablosu öteki çekirdekte de yüklenir; `kill` çalışan görevi önce geri çağırır
- [ ] ★★ **f.** Bekçi öteki çekirdekleri de izler; `smp=0` hepsini kapatır; `make test` 1, 2 ve 4 çekirdekle
- [x] ★ **g.** Ölçüm: 4 hesap thread'i tek çekirdeğe göre kaç kat hızlı. Kernel darboğaz olursa 10.1'deki büyük kilide geçilir

_(2026-12-29: a-e ve g yapıldı. Kali'nin 2 çekirdeğinde 4 sanal çekirdekle hesap 1,9-2,3 kat hızlandı; H55'te `threadtest test` ölçecek.)_ Tasarımdan farkı: zaman dilimini bitirmeyi beklemeden, kullanıcı kodundayken kesilen her program verilebilir. Bir program
çağrı yaparken belleğine başka çekirdekten yazabilecek herkes geri alınır (thread'leri ve `memfd` paylaşanlar): sınanan yapı okunurken değişemez.
Bunun dışında kalanlar: `read`, `write`, `futex`, thread, saat ve uyku çağrıları. Çok sık başka çağrı yapan thread'li programda bu geri alma yavaşlatır.

---

## 11. Normal bir işletim sisteminde olup ZeruX'ta olmayan temel özellikler

SMP gibi "temel işlev" düzeyindeki eksikler. Öncelik: ★★★ yüksek, ★★ orta, ★ uzun vade.

### Bellek
- [x] ★★★ **Sayfa koruma bayrakları:** ELF segmentlerinin hepsi yazılabilir map'leniyor;
      kod salt okunur + NX (PAE gerekir) olmalı. Kernel `-fno-stack-protector` ile derleniyor. _(2026-12-28: kod salt okunur; NX 64 bitte. Yığın koruması aşağıda ayrı madde)_
- [x] ★★★ **Talep üzerine sayfalama (demand paging):** page fault şu an işlemi öldürüyor;
      sayfalar erişildikçe ayrılmalı (heap/stack büyümesi, büyük ELF'ler). _(2026-12-28)_
- [ ] ★★ **Copy-on-write + `fork`**, **`mmap`** (dosya eşleme), **paylaşımlı bellek**.
- [ ] ★★ **Sayfa/blok önbelleği:** disk her seferinde yeniden okunuyor.
- [ ] ★ Swap, ASLR, işlem başına bellek sınırları.

### İşlemler ve zamanlama
- [ ] ★★★ **Sinyaller:** Ctrl+C → SIGINT, çöken programa SIGSEGV, `kill()` syscall'ı
      (şu an kullanıcı alanından işlem sonlandırılamıyor).
- [ ] ★★★ **Gerçek uyku/uyandırma:** pipe, wait, poll, konsol vb. `task_sleep_ms` döngüsüyle
      yokluyor; bekleme kuyruklarıyla olaya bağlı uyandırma olmalı (CPU ve gecikme kazancı).
- [ ] ★★ **Öncelikli zamanlama:** `priority` alanı var ama kullanılmıyor (saf round-robin);
      CPU kullanım istatistiği (görev yöneticisi için).
- [x] ★★ **Kullanıcı alanı thread'leri** (`SYS_THREAD` taslak), mutex/koşul değişkeni. _(2026-12-29: `pthread.h`)_
- [ ] ★ İşlem grupları/oturumlar, kaynak sınırları.

### Zaman
- [x] `SYS_TIME` gerçek RTC tarihini döndürür.
- [ ] ★★ Saat dilimi, yüksek çözünürlüklü zamanlayıcı (HPET/TSC).

### Dosya sistemi ve depolama
- [ ] ★★★ **Eksik dosya işlemleri:** `rename`, `truncate/ftruncate`, `fsync`; dosya zaman
      damgaları; `mount/umount` syscall'ı.
- [x] ★★★ **Block device katmanı + bölüm tablosu** (şu an sabit LBA 2048) — USB planı aşama 5 ile ortak.
- [ ] ★★ **DMA + kesmeye dayalı disk G/Ç:** ATA şu an PIO + meşgul bekleme.
- [ ] ★★ Çökme tutarlılığı (journaling veya en azından fsck), uzun dosya adı (LFN).
- [ ] ★ Sembolik/sert bağlantılar, dosya kilitleme, FAT dışında yerli bir dosya sistemi.

### Aygıtlar ve sürücüler
- [ ] ★★★ **Yüklenebilir kernel modülleri:** sürücüler kernel'i yeniden derlemeden
      yüklenebilmeli ("dışarıdan derlenmiş kod" fikrinin sürücü tarafı).
- [ ] ★★ **Sürücü modeli:** ortak aygıt kaydı, probe, hotplug, `/wire` altında otomatik düğümler.
- [ ] ★★ **TTY/pty katmanı:** satır disiplini, terminal boyutu, iş kontrolü.
- [x] ★★ **Klavye düzeni (Türkçe Q) ve UTF-8 yazı tipi** (ç, ğ, ı, ö, ş, ü).
- [x] ★★ **ACPI güç yönetimi:** kapatma şu an sihirli port yazımı; düzgün kapanış/yeniden başlatma.
- [ ] ★ Ses, uyku/hazırda bekletme.

### Ağ
- [x] ★★★ Kullanıcı alanına UDP soketleri (bölüm 3 ile ortak). → 2.5
- [ ] ★★ Gerçek loopback arayüzü, yönlendirme tablosu, soket seçenekleri.
- [ ] ★ IPv6.

### Güvenlik
- [x] ★★★ Kullanıcı/yetki modeli (bölüm 6).
- [ ] ★★ Yığın koruması (stack canary), syscall argüman doğrulamasının tamamlanması
      (ör. eski `SYS_GUI` kullanıcı işaretçilerini doğrulamıyor).

### Açılış ve platform
- [ ] ★★ **Standart açılış:** Multiboot (GRUB) ve/veya UEFI; kendi bootloader'ı yalnızca
      eski BIOS'ta çalışıyor.
- [ ] ★★ **Dinamik linkleme / paylaşılan kütüphaneler.**
- [x] ★ **64-bit (x86_64):** 32-bit mimari 4 GB adres alanı ile sınırlı; modern sistemlerin
      hepsi 64-bit. Büyük iş — önce temel eksikler kapanmalı. _(2026-12-28)_
- [ ] ★ Çökme dökümü (crash dump) diske, güncelleme mekanizması.

### Kullanıcı alanı
- [ ] ★★ libc tamamlama: `FILE*` + tamponlu stdio, `math`, `time`, `pthread`.
- [ ] ★ Paket yöneticisi.

---

## 12. Bilinen sorunlar ve küçük işler

- [x] GUI terminali kapanınca içinde çalışan program **sonlandırılmıyor** (yalnızca stdin EOF).
      Linux SIGHUP / Windows konsol davranışı gibi kapanışta öldürülmeli (`ta_kill_children` hazır).
- [x] GUI terminali ile UART konsolu aynı `g_cwd`'yi paylaşıyor; `cd` birbirini etkiler.
- [x] `ping`, `wget`, `selftest` çıktısı doğrudan UART'a gidiyor; GUI terminalinde görünmüyor.
      → `wget` artık program olduğu için düzeldi (2.5); `ping` ve `selftest` kaldı.
- [x] Kernel'in başlattığı `INIT.ELF`'in ebeveyni artık PID 1 (reaper); init biterse zombisi toplanır.
- [x] ★★★ **128 MB'tan fazla RAM kullanımı:** kullanıcı adresleri 128 MB'tan başladığı için kernel
      RAM'in yalnızca ilk 128 MB'ını kullanır. Kalıcı çözüm: kernel'i üst yarıya taşımak (higher-half).
      → Sınır 1 GB oldu, higher-half gerekmeden (2.6).
- [x] ★★★ **Kimlik doğrulama:** `httpd --remote-admin` şifresizdir. Aşama E'deki kullanıcı/yetki
      modeliyle birlikte parola + oturum eklenmeli; ftpd'nin sabit parolası da kaldırılmalı.
      → `--remote-admin` kaldırıldı, ftpd ve telnetd `LOGIN.CFG` kullanıyor (2.2). Kullanıcı modeli Aşama E'de.
- [x] `net_random()` kriptografik değildir; parola/anahtar işlerinden önce gerçek bir CSPRNG gerekir. _(2026-12-29: `kernel/security/random.c`; `net_random` kalktı, ağ numaraları da oradan)_
- [ ] Mutex sahibi ölürse mutex kilitli kalır (Windows'taki `WAIT_ABANDONED` karşılığı yok).
- [ ] Pencere yöneticisinde kilit yok; pencereyi masaüstü thread'i dışından açan kod dikkatli olmalı.
- [x] `.gitignore` UTF-16 kodlu; git bu dosyayı okuyamaz, UTF-8 olarak kaydedilmeli.
- [ ] Kernel heap 32 MB açılışta baştan ayrılıyor (açılıştan sonra ~25 MB boş RAM).
- [x] WebSocket terminali tek istemci için tasarlandı; iki tarayıcı açılırsa konsol çıktısı bölünür.
      → WebSocket terminali kaldırıldı (2.2).
- [ ] `/live/ctl` aynı anda tek komut çalıştırır (basit kilit); yetki yok.
- [x] Kernel stack'lerinde koruma sayfası yok.
- [x] FAT32: her FAT girdisi için sektör okunuyor (önbellek yok) — USB'de yavaş olur.
- [x] `kernel/implementation_plan.md` boş/bozuk kodlamalı — silinebilir; plan bu dosyada.
- [ ] `/live/ctl` komutu sürerken yerel konsolun `g_cwd`'si geçici olarak değişir (paylaşılan değişken).
- [ ] `/live/ctl` çıktısı 16 KB ile sınırlı; telnet'te `dmesg` uzun loglarda kesilir.
- [ ] Program başlatırken fd'ler ayrım yapmadan miras kalıyor; telnetd bunu bir ara işlemle (`--exec`)
      aşıyor. Kalıcı çözüm `O_CLOEXEC` (bölüm 7).
- [x] `LOGIN.CFG` parolayı düz metin tutar; özet (hash) için önce CSPRNG + SHA-256 gerekir.

---

## 13. Gerçek donanım hedefi: Foxconn H55MXV-LE

Core i3-540 (2 çekirdek / 4 thread, x86-64, PAE/NX), 6 GB RAM, SATA (IDE bağlantısı yok),
RTL8111DL ağ, PS/2, H55 EHCI USB (UHCI yok), ALC662 HDA ses, anakartta COM pinleri.

### 13.1 İlk açılış denetim listesi

Bugünkü kernel ile açılabilmesi için beklenen koşullar; hiçbiri donanımda denenmedi.

- [x] BIOS: SATA kipi **IDE** (AHCI sürücüsü yok), "Legacy USB" açık, UEFI/Secure Boot yok.
- [x] **Boş, içindekiler silinebilir** bir disk kullanın: imaj diskin başına yazılır, bölüm tablosunu ezer.
- [x] PS/2 klavye ve fare (USB klavye/fare BIOS'tan sonra çalışmaz: EHCI + hub sürücüsü yok).
- [ ] COM pinlerinden 38400 8N1 seri kablo: ekran gelmese bile açılış logu görünür.
- [x] Önce benzer bir QEMU ile: `qemu-system-x86_64 -cpu Westmere -smp 4 -m 6G ...`
      (6 GB'ın yalnızca ilk 128 MB'ı kullanılır; bu beklenen davranış).
      → Artık ilk 1 GB kullanılır (2.6); `make test-mem` 6 GB'ı da dener.
- [x] Bakılacaklar: E820 haritası, disk modeli, `ls-pci` çıktısı (8086:3b.. SATA, 10ec:8168 ağ),
      `dhcp` ile adres, ardından başka bir bilgisayardan `telnet <adres>`.

### 13.2 Bu makine için büyük işler (önerilen sırayla)

- [ ] ★★★ **Higher-half kernel**, ardından fiziksel bellek için geçici eşleme (`kmap`):
      128 MB sınırı kalkar, 32 bitte ~3 GB kullanılabilir.
      → 128 MB sınırı bundan bağımsız kalktı (1 GB, 2.6). Geriye 1 GB'ın üstü kaldı; acil değil,
      sıradaki iş blok katmanı ve AHCI.
- [x] ★★★ **Blok aygıt katmanı + MBR/GPT bölüm tablosu** (USB planı 5. adım ile ortak). Sabit LBA 2048 kalkar.
- [x] ★★★ **AHCI sürücüsü:** PCI sınıf 01/06, HBA portları, komut listesi, DMA okuma/yazma.
- [x] ★★ **ACPI (küçük):** RSDP → RSDT/XSDT → FADT, DSDT içinden `_S5` ile gerçek kapatma, FADT reset
      yazmacı, MADT (SMP için). Tablolar RAM'in sonundadır; önce higher-half/kmap gerekir.
- [x] ★★ **EHCI + hub:** H55'te portlar dahili "rate matching hub" arkasındadır; HID klavye/fare için
      EHCI split transaction ve hub sınıfı şart. Ardından Mass Storage.
- [x] ★★ **Görev başına FXSAVE/FXRSTOR** (bölüm 9'daki ön koşul). _(2026-12-28)_
- [x] ★★ **PAE + NX**, sonra **x86-64**: 6 GB'ın tamamı için asıl çözüm 64 bittir. PAE'yi atlayıp
      doğrudan 64 bite geçmek daha az toplam iş olabilir; karar higher-half bittikten sonra. _(2026-12-28: PAE atlandı, 64 bit yapıldı; H55'te 2026-12-29 5879 MB göründü)_
- [ ] ★★ **SMP:** bölüm 10; ACPI MADT ve LAPIC/IOAPIC'e bağlı.
- [ ] ★ PAT/MTRR ile write-combining framebuffer, 1024x768 üstü çözünürlükler.
- [ ] ★ DHCP kira yenileme (T1/T2): süre dolunca adres geçersiz kalabilir.
- [x] ★ HDA ses (ALC662), TSC/HPET yüksek çözünürlüklü zaman. _(ses H55'te 2026-12-29 duyuldu; TSC saati `uptime_ns`)_
- [ ] ★ boot2: kernel'i INT 13h AH=42h (LBA) ile okuma, CHS yedek. Kernel ilk silindirde olduğundan
      bugün zorunlu değil; kernel 400 KB'ı aşınca birlikte ele alınmalı.

---

## 14. Hedef klasör düzeni (kademeli geçiş)

Hedef: modüler hibrit kernel. Klasörler topluca değil, ilgili iş yapılırken taşınır; her taşıma
yalnızca taşıma olsun (davranış değişmesin) ve ardından `make test` geçsin. Boş klasör açılmaz.

| Hedef | Bugün | Ne zaman |
|---|---|---|
| `boot/` | `bootloader/` | LBA/bölüm tablosu işiyle birlikte |
| `arch/x86/` (gdt, idt, irq, paging, switch, syscall girişi) | `kernel/arch/` + `kernel/mm/vmm.c`'nin sayfa tablosu kısmı | higher-half işinde |
| `kernel/` (çekirdek, görev, zamanlayıcı, bellek, eşitleme) | `kernel/`, `kernel/task`, `kernel/mm` | arch ayrıldıktan sonra |
| `drivers/{block,net,input,video,usb,serial}/` | `kernel/drivers/` (düz) | blok katmanı ve AHCI ile |
| `net/` | `kernel/net/` | DNS ve HTTP kernel'den çıkınca |
| `fs/` | `kernel/fs/` | blok katmanından sonra |
| `user/{bin,lib,services}/` | `user_apps/`, `apps/aurora/` | `libhttp` ve libc büyüyünce |
| `include/zerux/uapi/` | `include/zerux/abi.h` | ABI ikinci dosyaya bölünmek zorunda kalınca |
| `config/` | Makefile değişkenleri, `CFG/*.CFG` | ikinci mimari/derleme profili gelince |
| `tests/` | `kernel/tests/`, `user_apps/bin/{abi,sys}test.c`, `tools/test_*.py` | `user/` taşınırken |
| `linker/` | `kernel/linker.ld`, `user_apps/linker.ld` | higher-half işinde |
| `rust/` | yok | bölüm 9'daki ön koşullar bitince |

- [ ] `docs/ARCHITECTURE.md`, `docs/MEMORY.md`, `docs/SECURITY.md`: ilgili kod yerine oturunca
      yazılır; higher-half bellek düzenini baştan değiştireceği için MEMORY.md ondan sonraya.
### 14.1 Dış değerlendirme (2026-12-27) ve kararlar

- [x] Çok dosyalı uygulamalar `user_apps/apps/<ad>/` altında; tek dosyalık programlar `user_apps/bin/` içinde kalır
- [x] Görev paylaşımı: `kernel/gui` = pencere ve çizim altyapısı; `apps/desktop` = duvar kağıdı, simge, görev çubuğu,
      başlat menüsü, sağ tık; `apps/explorer` = yalnızca dosya işlemleri; `apps/settings` = tercihler;
      `apps/aurora` = tarayıcının tamamı (motor + pencere)
- [x] Ayarlar dosyada durur, kayıt defteri taklit edilmez. Kaynağı `config/`, sistemde `/disk/fat0/CFG/`
- [x] `web/` bir masaüstü değildir: `index.html` Aurora test sayfası, `desktop.js` ve `style.css` eski prototip, imaja girmez
- [x] ★ `assets/` içindeki eski kaynak kopyaları (`ftp.c`, `ftpd.c`, `ftp_common.h`, `syscall.h`, `syscalls.c`, `usb/`)
      silinsin: derlemeye girmiyor, güncel sürümleri `user_apps/` ve `kernel/` içinde
- [ ] ★ `assets/` alt klasörleri (`icons/`, `wallpapers/`, `screenshots/`); README ve `mkfat32.py` yolları birlikte değişir

- [ ] Sürücüler arası sınır: sürücü yalnızca kayıt arayüzünü (`irq_install_handler`, blok, ağ, girdi)
      kullanır; doğrudan başka bir sürücünün değişkenine erişmez.

---

## 15. Test ilkesi

**Yazılan her kodu sınayan başka bir kod vardır ve sonucunu loglar.**

| Ne | Kim sınar | Log |
|---|---|---|
| Kernel içi | `selftest` | `build/test.log` |
| Syscall ABI'si | `abitest` | `build/test.log` |
| Servisler ve programlar (içeriden) | `systest` | `build/test.log` |
| Servisler (dışarıdan, gerçek ağ yolu) | `tools/test_net.py` | `build/test-net.log`, `build/test-net-serial.log` |

- [ ] Testi olmayanlar: DHCP yeniden deneme, IRQ paylaşımı, seri FIFO beklemesi, 24 bpp ekran, gerçek donanım.
- [ ] Yavaş/kayıplı ağ testi (paket düşürme, sıra bozma) ve uzun süreli çalışma (soak) testi.

---

## 16. Uzaktan yönetim — sonrası

- [ ] **SSH:** telnet'in yerini alacak asıl çözüm. Önce CSPRNG, SHA-256, Curve25519, Ed25519,
      ChaCha20-Poly1305 gerekir; bölüm 9'daki Rust adayıdır.
- [ ] Telnet'i yalnızca belirli ağlara açma (firewall kuralı hazır şablonu), başarısız girişte adres engelleme.
- [ ] Gerçek tty/pty: tam ekran programlar (`edit`) uzaktan çalışamıyor, pencere boyutu bilinmiyor.
- [ ] FTP: alt dizin desteği, aynı anda birden çok istemci.

---

## 17. Grafik, animasyon ve video yol haritası

İki dış incelemeden (2026-12-27) derlendi, kodla karşılaştırıldı.

**Bugünkü durum:** 2D çizim, 16 pencere, compositor, PNG (8 bit, Adam7 yok) ve BMP var. Basit animasyon
`on_update` ile yapılabilir. Video, ses, GIF, JPEG, WebP, SVG ve donanım hızlandırma yok.

**İncelemelerdeki düzeltmeler:**
- PNG alfası atılmıyor: `png.c` saklıyor, `gfx_stretch_blit` piksel başına harmanlıyor. `gfx_blit` ve
  `gfx_blit_alpha` pencere yüzeyleri içindir ve alfaya bilerek bakmaz (`surface.h`'deki not).
- `fb_present`'teki 24 bit hatası önceki düzeltmelerde giderilmişti.
- "128 MB üstü RAM'de INIT.ELF çöküyor" artık geçerli değil: 128 ve 256 MB ile bütün testler geçti;
  fazla RAM kullanılmıyor. Kalıcı çözüm higher-half (13.2).
- VESA ile güvenilir VSync yolu yok; Intel HD sürücüsüne kadar beklemede.

### 17.1 Altyapı (sırayla)

- [x] ★★★ **Zaman kaynağı:** TSC (PIT ile kalibre) veya HPET. Bugün tick 10 ms, üst sınır ~50 kare/sn. _(2026-12-29: TSC saati `uptime_ns`; bekleme ve uyku hâlâ 10 ms adımlı)_
- [ ] ★★★ **Animasyon yardımcısı:** geçen süreye göre ilerleyen değer (başlangıç, bitiş, süre, yumuşatma);
      kare atlansa da animasyon aynı sürede biter. İlk kullanım: pencere açılış/kapanış geçişi, bekleme simgesi.
- [ ] ★★ **Kare ölçümü:** çizim süresi, geciken kare sayısı, saniyedeki kare; Görev Yöneticisi'nde ve
      `/live` altında. Write-combining kazancı gerçek kartta bununla ölçülür.
- [ ] ★★ **Çözünürlük yönetimi:** gölge tamponu sabit 1024x768 yerine moda göre ayır; 24 bit yolu test et.
- [ ] ★★ **Disk hızı:** ATA çok sektörlü okuma, bitişik cluster'ları tek istekte okuma, daha büyük cluster;
      ardından AHCI + DMA (13.2). Bugünkü PIO okuma videoyu besleyemez.
- [ ] ★★ **Bellek:** tam ekran bir kare 3 MB, kernel heap'i 32 MB. Animasyon kareleri baştan toplu
      yüklenmez; 2-3 karelik halka tampon kullanılır.
- [x] ★★ Görev başına FXSAVE/FXRSTOR (13.2): SSE kullanan çözücüler için şart. _(2026-12-28)_
- [ ] ★ Compositor'da pencere gölgesi ve yarı saydam pencere (alfa kanallı pencere yüzeyi).

### 17.2 Görüntüler

- [x] ★★ **Resim görüntüleyici:** ölçekleme, kaydırma, sığdırma. Simgesi hazır (`assets/ResimGörüntüleyici.png`).
- [ ] ★★ Yumuşak ölçekleme (küçültürken alan ortalaması); bugün en yakın piksel.
- [x] ★★ JPEG (baseline) çözücü: MJPEG'in de ön koşulu.
- [ ] ★ PNG: 1/2/4/16 bit derinlik, Adam7, tRNS. ★ GIF: LZW + kare süreleri.

### 17.3 Kullanıcı alanına taşıma (Aşama D ile ortak)

- [x] ★★★ `SYS_GUI` pencere açıyor ama çizim ve mesaj çağrıları boş: paylaşılan yüzey, "şu bölge değişti"
      bildirimi ve olay kuyruğu (tuş, tık, boyut, kapat). (50..56 syscall'ları eklendi — Kali doğrulaması bekliyor.)
- [x] ★★★ PNG/JPEG çözücüleri kullanıcı alanına: bozuk bir resim en fazla o programı düşürsün.
- [ ] ★★ Compositor kullanıcı alanına; kernel'de framebuffer erişimi ve girdi olayları kalır.

### 17.4 Animasyon ve video aşamaları

1. [ ] Sprite animasyonu: PNG/BMP kareleri belirli aralıkla
2. [x] Sessiz MJPEG (AVI kapsayıcı), küçük çözünürlük; kare süresi ölçülerek _(2026-12-29: Video programı, `video speed`)_
3. [x] HDA ses sürücüsü (ALC662): PCM çıkış, DMA halka tamponu; ardından WAV çalar
4. [x] Ses/görüntü eşitleme: ses saati esas, görüntü kare atlar ya da bekler _(2026-12-29: sesi ayrı thread besler; yetişemezse yarı boyda açar)_
5. [ ] MPEG-1/MPEG-4 veya VP8. i3-540'ta hız ancak ölçülerek söylenebilir.
6. [ ] Intel HD (Ironlake) sürücüsü: mod ayarı, VSync, donanımsal kopyalama (uzun vade)

### 17.5 Tema

- [x] Açılış ekranında kare kare dolan çubuk (`kernel/gui/splash.c`): 24 kare, 1,5 sn; açılışa ek süre katmaz
- [x] Tema dosyası uygulamalarda okunuyor (`config/THEME.CFG` → `/disk/fat0/CFG/THEME.CFG`)
- [ ] Tema dosyası: `/disk/fat0/CFG/THEME.CFG` (kayıt defteri `/cfg` gelince); duvar kağıdı seçimi
- [ ] Tarayıcı, Dosyalar ve Güvenlik simgelerini yeni temayla aynı çizgide yeniden çizmek
- [x] Türkçe karakterler: 8x16 yazı tipinde ç ğ ı ö ş ü yok ("Guvenlik", "Gorevler")

---

## 18. Güvenlik mimarisi — kimlik ve izinler (Aşama E'nin ayrıntısı, 2026-12-27)

**İlke:** izin penceresi güvenlik değildir. Güvenlik, uygulama pencereyi atlayıp syscall'ı ya da aygıtı doğrudan
kullandığında da kernel'in reddetmesidir. Pencere yalnızca kararı sorar.

```
İnsan kullanıcı      hesap · oturum · tercihler
      ↓
Güvenlik Yöneticisi  kullanıcı alanı servisi: manifest, kararlar, izin penceresi, ayarlar
      ↓  (kararı kernel'e yalnızca bu servis bildirebilir)
Kernel               işlemin kimliği + yetki maskesi; her erişimde denetim; olay kaydı
      ↑
Uygulamalar ve sistem hizmetleri (dosya, ağ, ses, kamera)
```

### 18.1 Üç kimlik

| Kimlik | Örnek | Kim belirler |
|---|---|---|
| Sistem | kernel, `INIT`, Güvenlik Yöneticisi | açılış; sıradan uygulamaya devredilmez, her hizmet yalnızca işine yeten yetkiyi alır |
| Uygulama | `org.zerux.aurora` | kernel, çalıştırılan dosyadan; programın kendi söylediği ad, pencere başlığı veya simge sayılmaz |
| İnsan | `uid 1000`, `uid 1001` | giriş ekranı; yönetici olmak ayrı bir yetkidir |

Etkin yetki = uygulamaya verilen izin **ve** kullanıcının yetkisi. Bir kullanıcının verdiği izin diğerine geçmez.

### 18.2 Bugünkü durum (koddan, 2026-12-27)

Hiçbir işlemin kimliği yok; bütün programlar aynı güce sahip. Kapanması gereken açıklar, önem sırasıyla:

- [x] ★★★ `/live/ctl`: her program kernel komutu çalıştırabiliyor (`kill`, `firewall flush`, `service`…).
      Diğer bütün izinleri boşa çıkarır; ilk kapanacak yer burasıdır.
- [x] ★★★ Dosyalar: `CFG/LOGIN.CFG` (düz parola) her programa okunur, `/BIN` içindeki programlar yazılabilir.
      `/BIN` yazılabilir kaldıkça uygulama kimliği de sahtelenebilir.
- [x] ★★★ `/wire/kbd` ve `/live/pcap`: tuş ve ağ dinleme yolu. Yalnızca sistem hizmetine açık olmalı.
- [x] ★★ Pencere katmanı: her program `TASKBAR`/`DESKTOP` katmanında pencere açıp sahte görev çubuğu veya
      sahte izin penceresi çizebilir. (Başkasının penceresini değiştirmek zaten reddediliyor.)
- [ ] ★★ Ağ: her program port dinleyebilir ve her adrese bağlanabilir.

### 18.3 Kararlar (değerlendirmeden alınan ve ZeruX'e uyarlanan)

- **Kernel küçük kalır.** Kernel'e yalnızca kimlik, yetki maskesi, denetim ve olay kaydı girer:
  `kernel/security/{cred,audit}.c`. Manifest okuma, izin veritabanı, süreler ve pencere kullanıcı alanındadır
  (`user_apps/apps/permission-manager/`, `apps/settings/`). Önerideki `permission.c` ve `policy.c` bu yüzden kernel'e girmez.
- **`capability.c` yazılmaz, var olan handle tablosu genişler** (`kernel/task/object.c`): handle'a hak maskesi eklenir.
  Açılmış dosya, soket ya da kamera oturumu zaten bir handle'dır.
- **Yetki yalnızca azalır.** Uygulama kendi yetkisini bırakabilir, artıramaz. Çocuk işlem kendi kimliğini alır; ebeveynin
  yetkisini kazanmaz. Terminalden açılan program terminalin yetkisini taşımaz.
- **Denetim tek noktada:** `sec_check(task, izin, nesne)`. Kural listesi dağılırsa biri mutlaka unutulur.
  Varsayılan yanıt ret; yeni syscall eklerken hangi izni istediği tabloya yazılmadan derlenmez.
- **FAT32'de sahip/izin alanı yok.** İlk aşamada kural yol üzerindendir: `/BIN` ve `/CFG` yalnızca sisteme yazılır, her
  kullanıcıya `/HOME/<AD>`, her uygulamaya kendi veri klasörü. Gerçek dosya izinleri yeni dosya sistemiyle gelir.
- **Dosya izni "bütün disk" demek değildir.** Uygulama kendi klasörünü sormadan kullanır; başka dosya için sistemin dosya
  seçicisi açılır ve uygulamaya yalnızca seçilen dosyanın handle'ı verilir. `filesystem.read/write` genel izni istisnadır.
- **Sahte pencereye karşı:** izin penceresi yalnızca Güvenlik Yöneticisi'nin açabildiği ayrı bir katmanda durur, arkası
  kararır, uygulamanın adı manifestten değil kayıtlı kimlikten yazılır. Açıldıktan sonraki kısa sürede tık sayılmaz.
- **Süre, duvar saatine bağlanmaz.** RTC geri alınabilir; "bu kullanım" iznini işlemin ömrü, oturum iznini oturum bitirir.
- **İptal hemen etkilidir:** yetki maskesi düşer ve o izinle açılmış handle'lar kapatılır.
- **Kurtarma yolu:** fiziksel konsol (UART) yönetici sayılır; bozuk izin dosyası sistemi kilitlemez, güvenli varsayılana döner.

### 18.4 Biçimler

Manifest programın yanında durur (8.3 ad): `/BIN/AURORA.APP`. İzin istemek, izne sahip olmak değildir;
manifestte olmayan izin ise hiç istenemez.

```ini
id=org.zerux.aurora
name=Aurora
version=0.1.0
permissions=network,notifications
```

Karar kaydı (`/CFG/PERMS.CFG`, yalnızca Güvenlik Yöneticisi yazar): `uid, app_id, app_hash, izin, karar, tür, tarih`.
Tür: `once` (her seferinde sor) · `session` (bu kullanım) · `always` · `deny`. `app_hash` programın SHA-256 özetidir;
program değişirse hassas izinler yeniden sorulur.

| İzin | İlk sürümde | Not |
|---|---|---|
| `system.control` | evet | `/live/ctl`, başka işlemi sonlandırma, güvenlik duvarı. Telnet, terminal ve Görev Yöneticisi için |
| `network` · `network.listen` | evet | dinlemek ayrı izindir |
| `filesystem.read` · `filesystem.write` | evet | kendi klasörü dışı |
| `ui.system` | evet | görev çubuğu ve masaüstü katmanı |
| `process.spawn` | evet | sormadan verilir, kaydı tutulur |
| `notifications` | sonra | bildirim sistemi yok |
| `microphone` · `camera` | sonra | HDA ve USB kamera sürücüsü yok; `camera` önce sahte kaynakla sınanır |
| `location` | sonra | konum kaynağı yok |

### 18.5 Uygulama sırası

1. **Kimlik temeli (kernel)**
   - [x] `task_t` sonuna `uid`, `app_id`, `caps`; `spawn`/`execve` yeni kimliği çalıştırılan dosyadan belirler
   - [x] `sec_check()` + syscall → izin tablosu; ret `-EPERM` ve `klog`'a `audit` satırı (sel basmaya karşı sınırlı)
   - [x] `/live/ctl`, `/wire/kbd`, `/live/pcap`, `/BIN` ve `/CFG` yazma, sistem pencere katmanları denetime bağlanır
   - [x] Önce **yalnızca kayıt** kipi (`BOOT.CFG`: `security=log`), testler temizse `security=enforce`
2. **Güvenlik Yöneticisi (kullanıcı alanı)**
   - [ ] `SECMGR.ELF`: manifest okur, kararı saklar, kernel'e tek bir ayrıcalıklı syscall ile bildirir
   - [ ] Sahte kamera kaynağı (`/wire/testcam`) ile iste → sor → izin ver → iptal döngüsü
3. **Gerçek denetim**
   - [ ] Soket ve dosya yolları; dosya seçiciden handle devri; iptalde açık handle'ların kapanması
4. **Hesaplar ve arayüz**
   - [ ] Ön koşul: CSPRNG + SHA-256 + yavaş parola özeti (bölüm 12). i3-540'ta `RDRAND` yok; entropi kesme
         zamanlarından toplanır
   - [x] Giriş ekranı, `/HOME`, yönetici onayı; `LOGIN.CFG`'deki düz parola kalkar
   - [ ] Ayarlar → Gizlilik: verilen izinler, iptal, son erişimler. Kamera/mikrofon açıkken görev çubuğunda gösterge

Yeni syscall'lar 58–63 aralığını tüketmesin: tek numara altında alt komut kullanılır (`ZX_SYS_SEC`).

### 18.6 Testler (her biri izinsiz programın *reddedildiğini* gösterir)

- [x] İzinsiz program `/live/ctl`, `/wire/kbd`, `/CFG/LOGIN.CFG` açamaz; `/BIN`'e yazamaz; `-EPERM` alır ve kayıt düşer
- [ ] Manifesti değiştirmek, dosyayı başka adla kopyalamak ya da `execve` yetki kazandırmaz; yetkili ebeveynin çocuğu yetkisizdir
- [x] Uygulama kendine izin veremez: izin syscall'ı Güvenlik Yöneticisi dışındaki herkese kapalı
- [ ] İptal edilen izinle açık handle bir sonraki kullanımda hata verir
- [ ] Bir kullanıcının izni diğer kullanıcıda geçersiz; bozuk `PERMS.CFG` hiçbir izin vermez, sistem açılır

### 18.7 Sıradaki yeri

Kimlik temeli (adım 1), dosya gezgini ELF olduktan sonra ve Aurora taşınmadan önce yapılır: Aurora dışarıdan gelen
veriyi işleyen en riskli programdır, baştan kısıtlı doğmalıdır. Uygulamalar kernel içinde kaldıkça izin onlara
uygulanamaz; bölüm 5 bu yüzden ön koşuldur. Sınırlar: işlem yalıtımı kernel hatasına karşı korumaz (W^X/NX, bölüm 11
ve 13), diski başka bilgisayara takan kişiye karşı da korumaz (disk şifreleme planda yok).

---

## 19. Dış inceleme (2026-12-27): doğrulananlar ve sıra

İncelemedeki her madde koda bakılarak denetlendi. Ayrıntısı başka bölümde olanlar burada tekrar edilmez.

### 19.1 Yapıldı

- [x] **Uzun ve küçük harfli dosya adları:** `index.html`, `aurora.elf`, `wallpaper.png`, `Çalışma notları.txt`. Eski sınır FAT32'nin
      8.3 kısa ad biçimiydi. FAT32 sürücüsünün dizin katmanı yeniden yazıldı; imaj aracı, `wget`, `httpd`, Gezgin ve Aurora uyarlandı
- [x] **Boşta görevi sıraya girmiyor** (`scheduler_idle_loop`): `hlt` ile zaman dilimi harcıyordu; uyanan görev artık tick'i beklemez
- [x] `connect()`: karşı taraf hemen kapatırsa (`CLOSE_WAIT`) bağlantı başarılı sayılır
- [x] `CR0.WP`: kernel salt okunur sayfaya yazamaz (copy-on-write'ın ön koşulu)
- [x] **FAT yazma/okuma hataları yutulmuyor** (`EIO`); iki FAT kopyası da denetlenir; diske yazılamayan silme zinciri boşaltmaz
- [x] ATA: disk dışı sektör reddedilir; yazma ve önbellek boşaltma sonucu denetlenir
- [x] FSInfo: boş alan "bilinmiyor" yazılır; imaj artık geçerli FSInfo ve yedek önyükleme sektörü taşıyor
- [x] İlk açılışta `net.cfg` 2 bayt fazla yazılıyordu
- [x] **Doğrulanmadı:** hepsi Kali'de `make clean && make test`, `make test-net`, `make run` ile denenmeli

### 19.2 Yeni maddeler (planda yoktu)

- [x] ★★★ **Double fault için ayrı yığın:** vektör 8'e TSS + task gate; kernel yığını bozulunca rapor yazılabilsin.
      Kernel yığınlarına koruma sayfasıyla (bölüm 12) birlikte yapılmalı: biri olmadan diğeri işe yaramaz
- [ ] ★★★ **Uyanınca hemen zamanlama:** `need_resched` + kesme çıkışında `schedule()`; pipe, `poll`, `connect`, `wait` yoklama yerine
      bekleme kuyruğu kullanır (bugün 5-20 ms'de bir bakıyorlar)
- [ ] ★★ Çıkış nedeni ayrımı: çöken, öldürülen ve `exit(-1)` bugün aynı `-1`
- [ ] ★★ _(yazıldı 2026-12-28; QEMU'da test edildi, 901/901)_ İşlem sayısı sınırı (sürekli çocuk açan program sistemi tüketebilir)
- [ ] ★★ Mutex sahibi ölünce bekleyenlere bildirilmesi (`WAIT_ABANDONED` karşılığı) _(2026-12-28: bugün mutex işlemler arasında paylaşılamıyor; program içi thread gelince gerekecek)_
- [ ] ★★ Test derlemesinde kilit sırası denetimi (SMP zamanlayıcısından önce)
- [ ] ★★ `priority` alanı kullanılmıyor; görev başına CPU süresi ölçülmüyor (Görev Yöneticisi için de gerekli)
- [x] ★ LBA48 (128 GB üstü disk): AHCI ile gelir, eski ATA sürücüsüne ayrıca eklenmez
- [ ] ★ SNTP istemcisi (saat yalnızca RTC'den); FAT32 dosya tarihleri RTC'den yazılsın

### 19.3 İncelemede olup bizde farklı olanlar

- Türkçe klavye ve harfler var (2026-12-27); inceleme önceki sürüme bakmış.
- FPU/SSE kaydı eksik, ama bugün ondalık sayı kullanan program yok: gizli hata. SMP adım **e** (bölüm 10) ile yapılır.
- `telnetd` bilerek açık: tek uzaktan yönetim yolu. QEMU'da yalnızca `127.0.0.1`'e açılır. Gerçek makinede yerel ağa açık olur;
  gerçek donanım denemesinden önce varsayılanı kararlaştırılacak.

### 19.4 Önerilen sıra

1. Koruma sayfası + double fault yığını, uyanınca hemen zamanlama, görev başına FPU kaydı
2. Kimlik ve `/live/ctl` yetkisi (bölüm 18.5, adım 1)
3. Ayarlar uygulaması (ağ bölümüyle), masaüstü kabuğunun ELF'e taşınması
4. Blok katmanı + AHCI (gerçek makine)
5. **Karar:** 64 bit. PAE, NX ve çekirdek başına zamanlayıcıdan önce verilmeli; bu üçünün kodu 64 bitte büyük ölçüde değişir

---

## 20. Dayanıklılık yaması (2026-12-27)

Dışarıda hazırlanan yama eski bir sürüme göreydi; bugünkü kodla üç yönlü birleştirildi, körü körüne uygulanmadı.

### 20.1 Alınanlar

- [x] Koruma alanlı kernel yığınları, salt okunur kernel kodu, kapalı 0. sayfa, ayrı yığında çift hata
- [x] Kesme işleyicisinde, PID 1'de ve hata temizliğinde oluşan hatadan kurtulma
- [x] Uyandırılan görev hemen çalışır; pipe, `wait` ve FAT kilidi bekleme kuyruğu kullanır; kuyruklar bellek ayırmaz
- [x] Görev başına x87 kaydı (tembel, #NM ile)
- [x] Çok sektörlü disk okuma; `panic_reboot=N`; `make test-fault` ve `stress.elf`

### 20.2 Birleştirirken düzeltilenler

- [x] `execve` sonrası yeni program eski programın x87 yazmaçlarını görüyordu (`fpu_reset`)
- [x] Paylaşılan hatta susturulmayan aygıt kesme fırtınası yaratabilirdi: tick başına 500 kesmede hat kapanır
- [x] Hata raporu yığının üstündeki koruma alanını okuyup ikinci hataya yol açabilirdi
- [x] Uyumaya hazırlanırken uyandırılan görev "hazır" durumunda çalışmayı sürdürüyordu
- [x] Çift hata yığını 4 KB yerine 8 KB (panic ekranı da orada çiziliyor)
- [x] FAT32 okuma yolu yeniden yazılan sürücüye göre sade biçimde uyarlandı

### 20.3 Kalanlar

- [x] **Doğrulanmadı:** `make test`, `make test-net`, `make test-fault`, `make run` Kali'de çalıştırılmalı
- [ ] ★★ `connect` ve `poll` hâlâ belirli aralıklarla bakıyor; bekleme kuyruğuna geçmeli
- [x] ★★ SSE kapalı (derleme `-mno-sse`): SSE açılırsa kayıt FXSAVE'e geçmeli, görevler diğer çekirdeklere dağılırsa sahiplik çekirdek başına olmalı _(2026-12-28: `fxsave` kullanılıyor, 64 bit programlar SSE2 ile derlenir)_
- [x] ★★ Yazma hâlâ sektör sektör ve her sektörden sonra önbellek boşaltıyor
- [ ] ★ Çöken görevin yarım bıraktığı veri yapıları onarılmaz; bazı durumlarda belleği de geri alınmaz

### 20.4 Kali sonucu (2026-12-27, QEMU)

- [x] `make test-fault`: 8/8 SAGLAM; 60 rastgele sistem çağrısı turunda oops 0, panic 0, heap artışı 0
- [x] Kernel testleri 205/205; uzun adlar, koruma alanları, x87, pipe ve disk grupları dahil
- [x] `make run`: panic, oops, hata ve uyarı 0
- [x] `make test` 542 geçti / 5 kaldı, `make test-net` 35/37: kalanların hepsi büyük harfli eski ad bekleyen testlerdi, düzeltildi
- [x] Düzeltilen testler Kali'de yeniden çalıştırılmalı (beklenen: 0 kaldı, 37/37)
- [ ] ★★ Dosya okuma 2,3 MB/sn: küme 512 bayt ve PIO. Ölçülüp iyileştirilecek (daha büyük küme, sonra AHCI + DMA)

---

## 21. Program yetkileri: kimlik temeli (2026-12-27)

Bölüm 18.5'in 1. adımı. Kod: `kernel/security/security.c`, tablo: `docs/ABI.md`.

### 21.1 Yapılanlar

- [x] Her işlemin kimliği (çalıştırılan dosyanın tam yolu) ve yetki maskesi var; ikisini de kernel belirler
- [x] Yetki = programın izni **ve** başlatanın yetkisi. Terminal ve telnetd'nin `--exec` ara işlemi verilen kernel komutunu
      çalıştırdığı için yalnızca programın iznine bakmak yetmezdi: izinsiz program terminali çalıştırıp yetki kazanırdı
- [x] `/live/ctl`, `/live/pcap`, `/wire/kbd`, `login.cfg`, `bin` ve `cfg` içine yazma, sistem pencere katmanları denetleniyor
- [x] Güvenlik duvarı ve ağ paneli `/live/ctl`'de yalnızca `firewall` ve `dhcp` çalıştırabilir
- [x] Yeni çağrılar: `ZX_SYS_KILL` (58; Aurora ve Görev Yöneticisi artık `/live/ctl` istemez), `ZX_SYS_SEC` (59; oku/bırak)
- [x] Retler loga `audit` etiketiyle, saniyede en çok 10 satır yazılır; programın verdiği metin log satırı uyduramaz
- [x] Masaüstü açıkken konsol girdisi klavyeyi okumaz: arka plandaki program başka pencereye yazılanı alabiliyordu
- [x] Testler: kernel `yetki` grubu, `systest` ve izinsiz çalışan yeni `sectest.elf` (18.6'nın ilk üç maddesi)

### 21.2 Bölüm 18'den ayrılan kararlar

- Varsayılan `security=enforce`: "önce yalnızca kayıt" yerine reddetme testlerle birlikte geldi. Sorun çıkarsa `security=log`.
- `uid` eklenmedi: kullanıcı hesabı yok, kullanılmayan alan olurdu. Adım 4 ile gelir.
- İzin tablosu şimdilik kernel'de. Manifest ve Güvenlik Yöneticisi (adım 2) gelince tablo yalnızca sistem programlarını tutar.

### 21.3 Kalanlar

- [x] **Doğrulanmadı:** `make clean && make test`, `make test-net`, `make test-fault`, `make run` Kali'de çalıştırılmalı
- [ ] ★★ Ağ: her program port dinleyebilir ve her adrese bağlanabilir (18.5 adım 3)
- [ ] ★★ Kenarlıksız, tam ekran normal pencere hâlâ sahte masaüstü çizebilir (izin penceresi gelmeden çözülmeli)
- [ ] ★ Konsol girdisi UART'ı bütün programlarla paylaşıyor; seri konsolda yazılanı arka plandaki program okuyabilir
- [ ] ★ Yeni syscall'ın hangi izni istediği yazılmadan derlenmemesi (18.3) henüz zorlanmıyor

---

## 22. Kullanıcı kararları: Rust ve kullanıcı katmanları (2026-12-27)

### 22.1 Yeni uygulamalarda dil

- Yeni eklenen programlar Rust'ın iyi olduğu yerde Rust, C'nin iyi olduğu yerde C ile yazılır. Çalışan C kodu yalnızca dil
  değişsin diye yeniden yazılmaz (bölüm 9 geçerli).
- **Rust:** dışarıdan gelen veriyi işleyenler: resim/arşiv/belge açıcılar, ağ protokolleri, manifest ve izin kaydı okuyan
  Güvenlik Yöneticisi, Ayarlar uygulaması.
- **C:** kernel, sürücüler, libc/libzui ve birkaç satırlık küçük araçlar.
- [ ] ★★ İlk Rust programından önce derleme yolu. Aday: `i586-unknown-linux-gnu` hedefi, `no_std`, `panic=abort`; SSE
      kullanmadığından bugünkü x87 kaydı yeter ve bölüm 9'daki FPU ön koşulu SSE'siz karşılanır. Kali'de denenecek.
- [ ] ★★ `libc` ve `libzui` için ince Rust sarmalayıcısı; ilk program küçük olacak ve C programlarıyla aynı testlerden geçecek

### 22.2 Kullanıcı katmanları (Android benzeri)

| Katman | Hedef | Bugün |
|---|---|---|
| Sistem | tek, en yetkili kimlik; insan bu kimlikle oturum açmaz | kernel ve init; ayrı bir kullanıcı numarası yok |
| Yönetici insan | en yetkili insan kullanıcı; izin verir, geri alır | yok: terminale oturan herkes tam yetkili |
| Diğer insanlar | kendi klasörü ve izinleri | yok |
| Uygulama | her birinin kendi kullanıcı numarası, veri klasörü ve izinleri | dosya yoluna bağlı kimlik ve izin var; numara, klasör ve sorma yok |

- [ ] ★★★ Her uygulamaya kendi numarası ve veri klasörü; başka uygulamanın dosyasına erişim reddedilir.
      Bugün `bin` ve `cfg` dışındaki dosyaları her program okuyup yazabiliyor
- [ ] ★★ İzin isteme penceresi: sor, izin ver, geri al (18.5 adım 2)
- [x] ★★ Yönetici ve diğer insan hesapları, giriş ekranı (18.5 adım 4)

---

## 23. Kali sonucu (2026-12-27, SSH ile, QEMU)

- [x] Derleme hatasız; kernel 276.968 / 409.600 bayt
- [x] `make test` 578 geçti / 0 kaldı (kernel 212/212, yetki ve `sectest` dahil); `make test-net` 37/37
- [x] `make test-fault`: 8/8 SAGLAM; 60 rastgele çağrı turu iki kez: oops 0, panic 0, heap artışı 0
- [x] Heap artışı artık `test-fault`'u başarısız sayar; ölçüm servisler açıldıktan sonra başlar (telnetd'nin soketi 200 bayt büyüme gibi görünüyordu)
- [x] Ekransız 25 saniyelik normal açılış: hata, uyarı ve yetki reddi yok
- [x] Pencereli `make run`: gezgin, Görev Yöneticisi, güvenlik duvarı, ağ paneli ve terminal elle denenmeli
- [ ] ★★ Rust: Kali'deki `rustc` 1.99.1 yalnızca x86_64 hedefiyle geliyor; ilk Rust programı için 32 bit hedef kitaplığı kurulacak

---

## 24. ZeruX ve Kali aynı yerel ağda (2026-12-27)

`make test-lan` (`tools/test_lan.py`): Kali `192.168.50.1`, ZeruX adresini dnsmasq'tan DHCP ile alır, arada NAT yoktur.
curl, ftplib, telnet, nmap ve ping doğrudan ZeruX'un adresine bağlanır. `sudo` gerekmez, Kali'nin ağ ayarları değişmez.

**Bulunan ve düzeltilen hatalar**

- [x] ★★★ DHCP isteği adres alınmadan `10.0.2.15` kaynağıyla gidiyordu; Linux ağ geçidi atıyor, ZeruX adres alamıyordu. Şimdi `0.0.0.0`
- [x] ★★★ Tanınmayan aygıta yanıt verirken netd uyuyarak ARP bekliyordu: bütün ağ 0,5 sn duruyordu. Paket artık kuyrukta bekler
- [x] ★★ ARP tablosu 16 aygıtla dolunca yenisi hiç öğrenilmiyordu. Şimdi 32 kayıt, en eskisi çıkar, 2 dakika sessiz kalan yeniden sorulur
- [x] ★★ Güvenlik duvarı: varsayılan `drop` ZeruX'un kendi indirme, DNS ve ping yanıtlarını da kesiyordu. Açık bağlantılar ve beklenen yanıtlar geçer
- [x] ★★ Güvenlik duvarı: IP parçaları tek başına paket gibi işleniyordu (port alanı uydurma olabilir). Hepsi atılır
- [x] ★ Güvenlik duvarı: `drop out icmp` kuralı ping yanıtlarını durdurmuyordu
- [x] ★★ Terminalde ve telnette `firewall add ...` yazınca komut yerine pencere açılıyordu. Argüman verilirse komut çalışır

**Kalanlar**

- [x] ★★ Güvenlik duvarı kuralları yeniden başlatınca kayboluyor: `/disk/fat0/cfg/firewall.cfg`'ye yazılıp açılışta yüklenmeli
- [ ] ★ Telnet ve FTP parolayı şifresiz taşır; yalnızca güvenilen ağda açılmalı
- [x] ★ Test ağı QEMU içindedir: gerçek H55 anakartta RTL8168 ve ev yönlendiricisiyle ayrıca denenmeli

### 24.1 Kalıcı güvenlik duvarı kuralları (2026-12-27)

- [x] `kernel/net/firewall_cfg.c`: kurallar ve varsayılan politika `/disk/fat0/cfg/firewall.cfg`'de. Satırlar `firewall`
      komutunun argümanlarıdır, elle de düzenlenebilir; bozuk satır atlanır ve logda uyarı çıkar
- [x] Açılışta ağdan önce yüklenir. Değişiklik en geç 1 sn sonra yazılır; `reboot`, `shutdown` ve kapatma düğmesi yazılmasını bekler
- [x] Kayıt yarıda kesilirse (`firewall.new`) sonraki açılışta tamamlanır
- [x] `firewall status` çıktısında `saved yes|no`
- [x] `make run-disk`: diski yeniden oluşturmadan açar (`make run` her seferinde temiz disk kurar, kurallar da gider)
- [x] Kali: `make test` 587/0, `test-lan` 77/77 (`reboot` ve ani kapanma dahil), `test-net` 37/37, `test-fault` 8/8, heap artışı 0
- [x] ★ Görev Yöneticisi `init`'i kapatmadan önce uyarmalı: `init` ölünce servisler bir daha kendiliğinden açılmıyor
      → İlk istekte kırmızı uyarı ve "Emin misin?" düğmesi; ikinci istek 0,5-10 sn içinde gelmeli. Basılı tutulan
      Delete onay sayılmaz. Terminal ve telnetteki `kill` uyarmaz. `make test` 591/0, ekran görüntüsüyle de doğrulandı

---

## 25. Programa özel klasör ve masaüstü programı (2026-12-27)

### 25.1 Programa özel veri klasörü (22.2'nin ilk adımı)

- [x] `/disk/fat0/data/<ad>/` yalnızca o programa açık: açma, `stat`, `chdir` ve oradan çalıştırma başkasına kapalı
- [x] Yeni yetki `ZX_CAP_FILES`: diskin geri kalanına yazmak. Aurora, httpd, resim gibi programlar artık yalnızca kendi klasörüne yazar
- [ ] ★★ Kimlik hâlâ dosya yoluna bağlı; her programa kendi numarası verilmedi. Okuma da kısıtlı değil (`bin`, `cfg/login.cfg` ve
      veri klasörleri dışındaki dosyaları her program okuyabiliyor). 22.2'deki kutu bu yüzden açık bırakıldı

### 25.2 Masaüstü kernel'den çıktı

- [x] ★★★ `user_apps/apps/desktop/` → `desktop.elf`; `kernel/gui/desktop_ui.c` silindi. Kernel yalnızca pencere ve düz zemin bilir
- [x] Alttaki uygulama çekmecesi (dock): aç, öne getir, küçült, yeni pencere, üstüne dosya bırakma
- [x] Simgeler: sürükle-bırak, alan seçme, Ctrl ile çoklu seçim, klasöre taşıma, yeni dosya/klasör, yeniden adlandırma, silme, ortak pano
- [x] Simge yerleri kalıcı; masaüstü kapanırsa init yeniden açar, açık pencereler etkilenmez
- [x] Büyütülen pencere üst çubuğun ve dock'un altına girmiyor (`wm_work_area`)
- [x] `free()` heap'in sonundaki büyük boşluğu sisteme geri veriyor: masaüstü açıkken boş bellek 15 MB'tan 18 MB'a çıktı (64 MB'lık makine)
- [x] Kali: `make test` 626/0, `test-net` 37/37, `test-lan` 77/77, `test-fault` 8/8, heap artışı 0; fare ve klavye ile ekran görüntüsü alınarak denendi

**Kalanlar**

- [x] ★★ Metin düzenleyici yok: masaüstünde oluşturulan metin dosyası yalnızca görüntülenebiliyor
- [ ] ★★ Gezgin penceresi ile masaüstü arasında sürükle-bırak (iki program arasında bırakma protokolü ister); şimdilik Ctrl+C / Ctrl+V
- [ ] ★ Çöp kutusu: silinen dosya geri alınamıyor
- [ ] ★ Dock'a program ekleme / çıkarma ve sıra değiştirme (bugün liste programın içinde)
- [x] ★ Gerçek H55 anakartta fare ve klavye ile denenmeli

---

## 26. Oturumdaki kullanıcı: system (2026-12-27)

**Karar (kullanıcı):** şimdilik tek kullanıcı `system`; masaüstü onun klasörüdür. 22.2'deki "insan sistem kimliğiyle oturum açmaz"
hedefi, yönetici hesabı ve giriş ekranı gelene kadar bekler.

```
/disk/fat0/
  bin/  cfg/  var/          sistem
  data/<program>/           programa özel
  users/system/             $HOME
  users/system/desktop/     masaüstü
```

- [x] `USER=system`, `HOME=/disk/fat0/users/system` (tek yerde: `kernel/include/kenv.h`); klasörler açılışta oluşturulur
- [x] Masaüstü ve gezgin yolu `$HOME`'dan bulur; gezgin kullanıcının klasöründe açılır; `cd` tek başına oraya gider
- [x] Yazmak `ZX_CAP_FILES` ister: Aurora gibi programlar kullanıcının dosyalarını okuyabilir, değiştiremez
- [x] Kali: `make test` 628/0, `test-net` 37/37, `test-lan` 77/77, `test-fault` 8/8, heap artışı 0
- [x] ★★ İkinci hesap: `users/<ad>` oluşturma, giriş ekranı, başkasının klasörünü okumaya da kapatma (18.5 adım 4)
- [x] ★ Telnet ve FTP parolasındaki kullanıcı adı (`cfg/login.cfg`) ile `system` aynı hesap olmalı

---

## 27. Metin düzenleyici (2026-12-27)

- [x] ★★ `user_apps/apps/editor/` → `editor.elf`: metin motoru (`doc.c`, penceresiz sınanır), dosya seçme kutusu, pencere
- [x] Geri al / yinele, seçim, ortak pano, bul, satıra git, satır numarası, girintiyi sürdürme, Türkçe harfler
- [x] Kaydedilmemiş belge ve üzerine yazma sorulur; yarım kalan kayıt eski dosyayı bozmaz; CRLF ve BOM korunur
- [x] Dock, masaüstü ve gezgine bağlandı: metin dosyaları çift tıkla, diğerleri sağ tık → Düzenle ile açılır
- [x] Kali: `make test` 644/0, `test-net` 37/37, `test-lan` 77/77, `test-fault` 8/8, heap artışı 0; pencere ekran görüntüsüyle denendi

**Kalanlar**

- [x] ★★ Diske yazmak yavaş: QEMU'da 1 MB yazmak 10,5 s, okumak 0,7 s. `fat32.c` her sektörü önce okuyor, tek tek yazıyor ve
      `ata_write_sector` her sektörden sonra disk önbelleğini boşaltıyor. Çözüm: tam sektörde okumayı atlamak, bitişik sektörleri tek
      komutla yazmak, önbelleği işlem sonunda bir kez boşaltmak (kayıt sırası bozulmadan)
- [ ] ★ Düzenleyicide bul-değiştir ve satır kaydırma (uzun satırı alta bölme) yok

---

## 28. USB (2026-12-27)

- [x] ★★★ USB çekirdeği yeniden yazıldı: cihaz ağacı, tanıma ayrı görevde, takma/çıkarma, hub (iç içe 5)
- [x] ★★★ EHCI (USB 2.0) + UHCI (USB 1.1), BIOS'tan devralma, yavaş aygıtı eşlikçiye bırakma, split aktarım
- [x] ★★★ Blok katmanı (`blk.c`): ATA ve USB aynı arayüz, MBR / GPT / bölümsüz; FAT32 aynı anda 4 birim
- [x] ★★ USB bellek `/disk/usbN`; `lsusb`, `mount`, `umount`, `cp`; gezginde "USB bellek" ve "Güvenle çıkar"
- [x] ★★ USB klavye (tekrar, ışıklar, Türkçe Q) ve fare (tekerlek)
- [x] ★★ FAT32 yazması hızlandı: QEMU'da USB 2.0 belleğe 3 MB indirme 120 saniyeden uzun sürerken 5,7 saniye
- [x] Bulunan hata: kopyalarken bellek çekilince sistem donuyordu. Beklerken kesmeler kapalı kaldığı için saat ilerlemiyor,
      süre hiç dolmuyordu. `usb_wait` artık kesmeleri açıyor; test her seferinde bunu dener
- [x] `boot.cfg`: `usb=0` USB'yi bütünüyle kapatır
- [x] `make run-usb`: sanal USB bellekle açar; QEMU ekranından çekilip takılabilir
- [x] Bulunan hata: kalabalık klasör sistemi donduruyordu (her `readdir` ve `stat` klasörü baştan okuyordu). 1500 dosya 60 saniyeden
      uzun sürerken 0,3 saniye; uzun aramalar artık diğer görevlere sıra veriyor
- [x] Kali: `make test` 671/0, `test-usb` 37/37, `test-net` 37/37, `test-lan` 77/77, `test-fault` geçti
- [x] QEMU açıkken yapılan `make` açık diski değiştirip klasörleri bozuyordu: `make run*` artık diskin kopyasını açar

**Kalanlar**

- [x] ★★★ **Gerçek H55 kartta dene:** `lsusb` iki EHCI ve arkalarındaki hub'ları göstermeli; hub arkasında bellek, klavye, fare.
      Split aktarım QEMU'da taklit edilemediği için bu yol hiç çalıştırılmadı. O zamana dek PS/2 klavye takılı kalsın
- [ ] ★★ USB 3 (xHCI): H55'te yok, yeni kartlar için gerekir
- [ ] ★ exFAT ve NTFS; LUN 0 dışındaki yuvalar (çoklu kart okuyucu); 512 bayt olmayan sektör
- [ ] ★ Kart okuyucuda kart sonradan takılırsa görülmez, okuyucuyu çıkarıp takmak gerekir
- [ ] ★ Ayırmadan çekilen bellekte son 1 saniyede yazılanlar kaybolabilir (fsck / günlükleme yok)

---

## 29. JPEG (2026-12-27)

- [x] ★★ `user_apps/libzui/zjpeg.c`: baseline ve progressive JPEG, EXIF yönü (dışarıda yazdırıldı, incelenip uyarlandı)
- [x] Yalnızca program tarafında: bozuk resim en fazla açan programı etkiler, kernel'e JPEG eklenmedi. (Kernel'de yalnızca açılış logosu
      için PNG çözücü duruyor)
- [x] Resim görüntüleyici, gezgin, masaüstü ve Aurora `.jpg` / `.jpeg` açar; `/disk/fat0/wallpaper.jpg` varsa duvar kağıdı odur
- [x] Büyük fotoğraf boş belleğe göre 1/2, 1/4 ya da 1/8 boyda açılır (64 MB'lık makinede 12 MP → 1000 x 750)
- [x] Denetim: 260 resim libjpeg ile piksel piksel aynı; 78 000 bozuk dosyada bellek hatası ve sızıntı yok (ASan + UBSan)
- [x] Kali: `make test` 676/0, `test-usb` 37/37, `test-net` 37/37, `test-lan` 77/77, `test-fault` geçti

**Kalanlar**

- [x] ★ Görüntüleyici küçültülmüş boyu gösteriyor; dosyadaki gerçek boy da yazılmalı
- [ ] ★ 12 bit, aritmetik kodlamalı ve kayıpsız JPEG açılmaz; JPEG kaydetme yok
- [x] ★★ Hedef makinede PS/2 soketi yok: klavye ve fare USB'dir. USB sürücüsü çalışmazsa `usb=0` ile BIOS öykünmesi denenir

---

## 30. AHCI / SATA (2026-12-27)

- [x] ★★★ `ahci.c`: SATA diskler DMA ile okunur ve yazılır; LBA48, BIOS'tan devralma, önbellek boşaltma.
      QEMU'da dosya okuma: IDE 2,2 MB/sn, AHCI 54 MB/sn
- [x] ★★★ `disk.c`: açılış diski imzası ve bölüm tablosuyla bulunur. Makinedeki öteki disklere hiçbir şey yazılmaz
      (önceden bulunan ilk FAT32 bölüm bağlanıyordu; bu, Windows'un EFI bölümü olabilirdi)
- [x] ★★ Hatalar: bozuk sektör yalnızca o isteği bozar; yanıt vermeyen disk sıfırlanır, porttaki disk değiştiyse yazma durur
- [x] `make run DISK=ahci`, `make test DISK=ahci`, `make test-ahci`
- [x] 13.1'deki "BIOS'ta SATA kipi IDE olmalı" şartı artık yok: AHCI ve IDE kiplerinin ikisi de desteklenir (H55'te denenmedi)
- [x] Deneme: bir komut yanıtsız bırakıldı, disk sıfırlanıp devam etti; bütün komutlar yanıtsız kalınca "disk lost", panic yok
- [x] Kali: `make test` 677/0 (hem IDE hem AHCI), `test-ahci` 20/20, `test-usb` 37/37, `test-net` 37/37, `test-lan` 77/77, `test-fault` geçti

**Kalanlar**

- [ ] ★★★ **Gerçek H55 kartta dene:** açılış günlüğünde `ahci sata0: <disk modeli>` satırı görünmeli
- [ ] ★★ Beklerken işlemci boşta dönüyor (ATA'da da öyleydi): yavaş diskte arayüz takılabilir. Kesmeli bekleme ve
      görev değiştirme, FAT32'nin çağrıldığı yerler gözden geçirildikten sonra
- [x] ★★ USB bellekten açılış: BIOS kernel'i yükler ama sistem diski yalnızca SATA/IDE diskler arasında aranır
- [ ] ★ Çalışırken takılan SATA disk görülmez; NCQ, SMART, 512 bayt olmayan sektör, 2 TB üstü yok
- [ ] ★ FAT32 bölümü 32 MB: küme sayısı (64 480) FAT32 için gereken 65 525'in altında, başka sistemler onu FAT16 sanabilir.
      Bölüm büyütülmeli (mkfat32.py, boot.asm)

---

## 31. Ses (2026-12-27)

- [x] ★★★ `hda.c` + `hda_codec.c`: Intel HD Audio, yalnızca çalma (48 kHz, 16 bit, stereo). Çıkış yolu codec'in kendisinden
      okunur; karta özel tablo yok (dışarıda yazdırıldı, incelenip uyarlandı)
- [x] ★★ `pcm.c`: tek yeni sistem çağrısı (61). Aygıtı aynı anda tek program açar, program ölürse aygıt boşalır
- [x] ★★ `libsound` (program tarafında): WAV, MP3 (MPEG 1/2/2.5), hız çevirme, 16 ses karıştırma, dosyasız sistem sesleri
- [x] Müzik uygulaması, `ses` ve `sound` komutları; gezgin ve masaüstü `.mp3` / `.wav` açar; açılış, kapanış ve hata sesleri
- [x] `make run SOUND=...`, `make run MUSIC="a.mp3"`, `make test-ses`, `boot.cfg`: `sound=0`
- [x] Denetim: 47 ayrı MP3 türünde ffmpeg ile fark 1 örnek biriminin altında; 5000 bozuk dosyada bellek hatası ve sızıntı yok.
      QEMU'dan kaydedilen açılış ve kapanış sesi, üretilen sesle örnek örnek aynı
- [x] Kali: `make test` 706/0 (AHCI ile 704/0, ping düzeltmesinden önce), `test-ses` 25/25, `test-usb` 37/37, `test-net` 37/37, `test-lan` 77/77, `test-ahci` 20/20,
      `test-fault` geçti

**Kalanlar**

- [x] ★★★ **Gerçek H55 kartta dene:** açılış günlüğünde `hda Realtek ALC662` satırı görünmeli. Ses yoksa `sound all` çıktısı gerekir.
      ALC662 şimdiye kadar yalnızca veri sayfasına göre yazılmış bir modelle denendi _(H55'te 2026-12-29: `Realtek ALC662` satırı var, ses duyuldu)_
- [x] ★★ Ses servisi: müzik çalarken sistem sesleri şimdilik susar, aygıt tek programındır. Bütün programların sesini tek süreç
      karıştırmalı; genel ses düzeyi ve üst çubuktaki ses simgesi de orada olur
- [ ] ★ Mikrofon / hat girişi, HDMI sesi, 5.1 çıkış, kulaklık takılınca hoparlörü kapatma
- [ ] ★ OGG, FLAC, AAC açılmaz; MP3 etiketleri (sanatçı, kapak) gösterilmez
- [x] Terminal ve telnette `ping` yanıt satırları ile `ls-pci` listesi görünmüyordu: ağ katmanı ve PCI sürücüsü doğrudan seri
      porta yazıyordu. Artık ikisi de komutun çıktısına yazar
- [ ] ★ `ping` satırları terminalde komut bitince toplu görünür; tek tek akması için `/live/ctl` çıktısı parça parça okunabilmeli

---

## 32. Ses düzeyi ve Ayarlar uygulaması (2026-12-27)

- [x] ★★★ Genel ses düzeyi ve sessiz: sürücüde uygulanır, bütün programlara işler. `/live/sound` + yeni yetki `ZX_CAP_SOUND`
- [x] ★★ Üst çubukta ses simgesi: sol tık paneli, sağ tık Ayarlar'ı açar, tekerlek düzeyi değiştirir. Aygıt yoksa ya da sessizse üstü çizili
- [x] ★★ Aygıt durumu: hazır / bulunamadı / boot.cfg ile kapalı / var ama çalışmıyor; jakların takılı olup olmadığı, aygıtı kullanan program
- [x] ★★★ Ayarlar uygulaması (`settings.elf`): *Ağ* ve *Ses* bölümleri, tek pencere, dock'ta
- [x] Düzey `cfg/sound.cfg` içinde saklanır, açılış sesinden önce yüklenir
- [x] `make run MUSIC=...` dosyası yoksa anlaşılır hata

**Kalanlar**

- [x] ★★★ Ayarlar / Ağ: sabit IP, maske, ağ geçidi ve DNS girmek. Kernel şimdilik yalnızca DHCP bilir
- [ ] ★★ Ayarlar: görünüm (tema, duvar kağıdı), klavye düzeni, saat, servisler, kullanıcı ve program yetkileri bölümleri
- [ ] ★ Klavyedeki ses tuşları; program başına ses düzeyi (ses servisiyle birlikte, bkz. 31)

---

## 33. Hesaplar, sabit adres ve ses karıştırma (2026-12-27)

- [x] ★★★ Hesaplar: `system` > `yonetici` > `kullanici`. Her işlem kullanıcısını taşır (`ZX_SEC_LOGIN`, `ZX_SEC_USER`); ev klasörleri,
      parola ve hesap dosyaları, ortak disk alanları kernel'de denetlenir. Yeni yetkiler: `ZX_CAP_ACCOUNT`, `ZX_CAP_USERS`
- [x] ★★★ Giriş ekranı (`giris.elf`): oturum açma ve kapatma. Yalnızca parolasız `system` varsa doğrudan masaüstü
- [x] ★★★ Parolalar: tuzlu PBKDF2-HMAC-SHA256 (8192 tur), hesap başına ayrı dosya. Telnet ve FTP hesaplarla da açılır
- [x] ★★★ Ayarlar: *Kullanıcılar* bölümü; *Ağ* bölümünde otomatik / sabit adres
- [x] ★★★ Her ayar dosyadır: `ayar` komutu ile Ayarlar aynı kodu kullanır. Terminal ve telnette `>` ve `>>`, gizli parola girişi
- [x] ★★ Sabit IP, maske, ağ geçidi, DNS: `cfg/net.cfg` (eski yeri `etc/network/net.cfg`). Geçersiz ayar DHCP'ye döner
- [x] ★★ Ses karıştırma sürücüde: 8 program birlikte çalar; 31'deki ses servisine gerek kalmadı. MP3 üstüne çalınan sistem sesi
      kayıtta örnek örnek doğru
- [x] Kali: `make test` 767/0 (IDE ve AHCI), `test-net` 65/65, `test-lan` 81/81, `test-ses` 31/31, `test-usb` 37/37, `test-ahci` 20/20,
      `test-fault` geçti

**Kalanlar**

- [x] ★★ Bakım girişi `cfg/login.cfg` hâlâ düz metin; hesap parolası konunca kapatılabilmeli
- [ ] ★★ Seri konsol parola sormaz; disk şifreli değildir
- [ ] ★★ Ekran kilidi; aynı anda iki oturum (kullanıcı değiştirme)
- [x] ★ Parola tuzu CSPRNG'den değil zamanlayıcı oynamasından gelir (tuz için yeterli, anahtar üretmek için değil) _(2026-12-29: artık CSPRNG'den)_
- [ ] ★ Görev Yöneticisi'nde kullanıcı sütunu; hesap başına FTP kök klasörü; hesap resmi _(2026-12-29: kullanıcı sütunu var; FTP kök klasörü ve hesap resmi kaldı)_
- [ ] ★ Ayarlar'a yeni bölümler geldikçe `ayar` tablosuna da eklenmeli (görünüm, klavye, saat, servisler)

---

## 34. Olay kanalı ve sıradaki işler (2026-12-27)

- [x] ★★★ Olay kanalı (`kernel/fs/events.c`, dışarıda yazdırıldı, incelenip uyarlandı): disk, ağ, bellek ve çökme olayları.
      `/live/events` geçmişi verir, `ZX_SYS_EVENT_OPEN` (62) canlı dinler, `olay` komutu gösterir
- [x] ★★★ `poll` ve pencere olayları artık 5-10 ms'de bir bakmaz, veri gelince uyanır (bölüm 11 "gerçek uyku" ve bölüm 20 `poll` maddelerinin parçası)
- [x] ★★★ Ağ panelinden açılan Ayarlar ses düzeyini değiştiremiyordu: panelin yetkisiyle sınırlanıyordu. Artık Ayarlar'ı masaüstü açar
- [x] ★★ Ayarlar penceresi büyütülebilir; büyütme düğmesi olmayan pencerelerin başlığında boşluk kalmaz

**Olay kanalının devamı (önerilen sıra)**

- [ ] ★★★ `init`: servisi çalışırken başlatma / durdurma, "önce ağ gelsin" bağımlılığı, servis başına kullanıcı ve bellek sınırı.
      Saniyede bir bakmak yerine olay kanalını dinler
- [ ] ★★ Masaüstü 25 ms'de bir kendiliğinden uyanıyor; olayla uyanmalı. USB bellek takılınca bildirim ve "güvenle çıkar" _(2026-12-29: bildirim ve çıkarma bitti; olayla uyanma kaldı)_
- [x] ★★ `flushd`: disk eşitleme `klogd`'den ayrılsın; yavaş disk logu ve güvenlik duvarı kaydını bekletmesin
- [ ] ★★ Ağ yöneticisi: DHCP kira yenileme, kablo takılınca adresi yeniden isteme
- [x] ★★ Bekçi (`watchdogd`): takılan görev, azalan bellek, işlemci sıcaklığı
- [ ] ★ _(yazıldı 2026-12-28; QEMU'da test edildi, 901/901)_ Dinleyici yeri 16: iki program hepsini doldurabilir; program başına sınır konmalı
- [x] ★ `telnetd` varsayılan olarak kapalı olsun mu? (karar: uzaktan yönetim ihtiyacına göre)
- [ ] ★ Zamanlanmış görevler, saat eşitleme (NTP)

**Ekran çözünürlüğü ayarı**

- [ ] ★★ Bugün 1024x768 sabit: modu açılışta `boot2.asm` BIOS'tan seçer, gölge tamponu da bu boydadır (`g_vbe_shadow`).
      1. Gölge tamponu moda göre ayrılsın. 2. `boot2.asm` BIOS'un mod listesini kernel'e versin, seçimi diskten okusun.
      3. Ayarlar / Ekran ve `ayar ekran.cozunurluk 1280x1024`: yeniden başlatınca geçerli olur; açılmazsa 1024x768'e döner.
      Çalışırken değiştirmek BIOS'suz olmaz: Intel ekran sürücüsü ister (QEMU'da Bochs VBE ile kolaydır)

**Kayıt defteri: durum**

- Windows'taki gibi tek büyük kayıt dosyası yapılmayacak (bölüm 14 kararı): her ayar `/disk/fat0/cfg` içinde ayrı metin dosyasıdır.
  `boot.cfg`, `services.cfg`, `net.cfg`, `sound.cfg`, `users.cfg`, `theme.cfg` çalışıyor; `ayar` ve Ayarlar aynı dosyaları değiştirir
- [ ] ★★ Eksik olan: varsayılan uygulamalar (uzantı → program, "Birlikte aç"). Bugün `user_apps/libc/files.c` içinde sabit; `cfg/uygulamalar.cfg` olmalı
- [ ] ★ Eksik olan: `cfg` yedeği; açılış çökerse son çalışan ayarlarla başlama

**x86_64: tek kaynaktan iki mimari**

Yapılabilir: `make` 32 bit, `make ARCH=x86_64` 64 bit üretir. Ortak kod aynı kalır, mimariye özel olan ayrı klasöre girer.
clang'a 64 bit hedef verilerek ölçüldü: 88 kernel ve 99 kullanıcı kaynağında yaklaşık 330 yer adresi 32 bit sayı sayıyor.
Üçte ikisi 10 dosyada (`syscall.c`, `gui_syscall.c`, `task.c`, `vmm.c`, libc `syscalls.c`...). Ağ, dosya sistemi, ses ve pencere kodunun çoğu olduğu gibi derleniyor.

- [x] ★★★ **1. Hazırlık (32 bitte, davranış değişmeden):** _(yazıldı 2026-12-28, 343 yer sıfıra indi, `make check64` eklendi; QEMU testleri geçti, H55'te denenmedi)_ adres tutan `uint32_t`'ler `uintptr_t` olsun, 330 yer sıfıra insin.
      Bundan sonra yazılan kod da bu kurala uysun; `-m64` ile denetim testlere girsin _(H55'te 2026-12-29 çalıştı)_
- [x] ★★★ **2. Ayırma:** _(x86 tarafı yazıldı 2026-12-28: tablolar, sayfa tabloları, görev geçişi ve çekirdek açılışı `kernel/arch/x86/`'da,
      arayüz `include/arch.h`; `x86_64/` 3. adımla açılır)_ `kernel/arch/x86/` ve `kernel/arch/x86_64/`; ortak kod yalnızca `arch.h` üzerinden konuşsun
      (GDT, IDT, TSS, sayfa tablosu, görev değiştirme, sistem çağrısı girişi, diğer çekirdeklerin açılışı). Assembly yaklaşık 500 satır _(H55'te 2026-12-29 çalıştı)_
- [x] ★★★ **3. 64 bit kernel:** uzun kipe geçiş, 4 düzeyli sayfa tablosu (NX dahil), ELF64, yeni görev değiştirme; sonra kullanıcı programları
      _(2026-12-28 yazıldı: `kernel/arch/x86_64/`, `make ARCH=x86_64`. QEMU'da masaüstüne kadar açılıyor, 43 kullanıcı programı 64 bit; H55'te denenmedi)_ _(H55'te 2026-12-29 çalıştı)_
- [x] ★★ **4.** Bütün testler iki mimaride de koşsun _(2026-12-28: `make ARCH=x86_64 test`, `test-net`, `test-usb`... aynı hedefler)_

**3. adımdan kalanlar** (2026-12-28)

- [x] ★★★ H55'te 64 bit imajla açılış _(2026-12-29)_
- [x] ★★★ 1 GB'ın üstündeki RAM (64 bitte 64 GB'a kadar; 32 bit yine ilk 1 GB'ı kullanır): RAM birebir haritada kaldı (2 MB'lık sayfalarla),
      programlar 512 GB'ın üstüne, kernel heap'i ve yığınları üst yarıya taşındı. 32 bit adres kullanan aygıtlar (USB, SATA, ağ, ses)
      belleği `pmm_alloc_dma` ile 4 GB'ın altından alır; programlara önce 4 GB'ın üstü verilir _(2026-12-28: 6 GB'lık QEMU'da kernel 881/881, aygıt testlerinin hepsi geçti; H55'te denenmedi)_
- [x] ★★ Büyük bellek isteği kesmeleri saniyelerce kapalı tutuyordu (6 GB'ta nöbetçi yakaladı): her 256 KB'ta bir öteki görevlere sıra verilir
- [ ] ★ 6 GB ile `test-net` bir kez "10 kez bağlan-kop" adımında 5/10 kaldı (her ikinci bağlantıya "login:" gelmedi). Yaklaşık 860 bağlantı ve
      sonraki turlarda yinelenmedi, nedeni bulunamadı; yinelenirse paket kaydı (`filter-dump`) ile bakılmalı _(2026-12-28)_
- 6 GB'lık sanal makinenin bellek dosyası diskte değil `/dev/shm`'de olmalı: disk yükünde sanal makine donuyor, süreye bağlı testler boş yere kalıyor
- [x] ★★ İstenen bellek hemen değil, ilk dokunuşta ayrılsın (durak D ile) _(2026-12-28: `malloc`, `sbrk`, `VirtualAlloc`; iki mimaride)_.
      Verilen sözlerin toplamı boş RAM'i aşamaz: bellek yetmezse `malloc` boş döner, program çalışırken öldürülmez. Söz sayısı `/live/meminfo` "Reserved Pages"
- [x] ★★ Aynı yol program yığınına (32 KB sabit; dokundukça büyüsün) ve ELF'in sıfırlı verisine de uygulansın _(2026-12-28: yığın 8 MB'a kadar büyür)_
- [x] ★★ Firefox'un 16 GB'lık boş ayırması (`PROT_NONE`) için söz tablosu değil bölge listesi gerekir: sayfa başına 8 baytla 32 MB tablo tutardı (durak D, `mmap` ile) _(2026-12-29: `kernel/mm/region.c`; 19 GB ayırmak 1 MB'tan az RAM harcıyor)_
- [x] ★★ SSE'yi programlara açmak: kernel yazmaçları artık saklıyor (`fxsave`, testi var), derleme hâlâ `-mno-sse` _(2026-12-28: 64 bit programlar
      SSE2 ile derlenir; kernel ve 32 bit programlar kullanmaz)_
- [x] ★ SSE hatası (#XM, sıfıra bölme) QEMU'da üretilemiyor, `systest` orada "[SKIP]" yazar: H55'te `systest` çalıştırılıp bakılmalı _(2026-12-31: kartta #XM üretildi, sınama geçti)_
- [x] ★★ `cc` yalnızca 32 bit kod üretiyor, 64 bit imajda yok (`Belgeler` içindeki örnek `.c` dosyaları yine duruyor) _(2026-12-29: `-m32` ve `-m64`; iki sistemde üretilen dosyalar bayt bayt aynı)_
- [x] ★★ Program alanı 3 GB (512 GB'ın hemen üstünde); Firefox için bütün 47 bitlik alan gerekecek (durak D) _(2026-12-29: `mmap` 1 TB – 128 TB arasını kullanır; program, heap ve yığın yine 3 GB'lık alanda)_
- Kazanç: 6 GB RAM'in tamamı ve NX. i3-540 64 bittir. Sıra: 1. adım hemen başlayabilir; 3. adım görevleri çekirdeklere dağıtmaktan
  (bölüm 10) **önce** gelmeli, yoksa o kod iki kez yazılır

## 35. Servis yönetimi ve uzak bağlantı (2026-12-27)

- [x] ★★★ `init` servisleri çalışırken yönetir (dışarıda yazdırıldı, incelenip uyarlandı): `servis` komutu, `after=net` bağımlılığı,
      art arda çökende 1-60 sn artan bekleme, `services.cfg` dosyasını yeniden okuma (bölüm 34'teki `init` maddesinin ilk iki parçası)
- [x] ★★★ Uyarlarken düzeltilenler: "never" yapılan servis yeniden okumada durmuyordu; ekransız makinede yeniden okuma masaüstünü başlatıyordu
- [x] ★★★ Telnet ve FTP'nin parolası hesabın kendi parolası; düz metin `cfg/login.cfg` kalktı. Telnet varsayılan olarak kapalı
- [x] ★★★ Ayarlar / Uzak bağlantı: Telnet ve FTP aç / kapat, girebilen hesaplar, SSH'nin yeri. Terminalde `ayar uzak.telnet`, `ayar uzak.ftp`
- [x] ★★ `ayar giris.otomatik`: açılışta parola sormadan açılacak hesap; yalnızca `system` değiştirebilir
- [ ] ★★★ SSH: aynı bölüme gelecek, parola yine hesabın parolası. Sıra: 1. güvenilir rastgele sayı (RDTSC + kesme zamanları; i3-540'ta RDRAND yok),
      2. X25519, Ed25519, ChaCha20-Poly1305 (Ring 3 kitaplığı, bilinen değerlerle test), 3. `sshd` telnetd'nin kabuğunu kullanır,
      4. anahtarla giriş (`users/<ad>/.ssh`). Çalışınca telnet yalnızca acil durum için kalır
- [ ] ★★ Servis başına kullanıcı ve bellek sınırı (bölüm 34'teki `init` maddesinden kalan). `telnetd` bugün hesabı değiştirebilmek için `system` olarak çalışıyor
- [ ] ★★ Hatalı girişler: adres başına bekleme süresi artsın, `/live/events` içine yazılsın
- [ ] ★ Ayarlar'a Servisler bölümü (`servis` komutunun penceresi) ve üst çubukta "uzak bağlantı açık" simgesi
- [ ] ★ `system` parolası unutulunca seri konsol gerekiyor; açılışta klavyeden kurtarma seçeneği

## 36. Bekçi ve `flushd` (2026-12-27)

- [x] ★★★ Kilitlenme bekçisi (dışarıda yazdırıldı, incelenip uyarlandı): kesmeleri kapatıp takılan kernel kodunu ikinci çekirdek fark eder,
      NMI gönderir; yalnızca suçlu görev ya da kesme işleyicisi biter. `make test-fault FAULT="11 12"`
- [x] ★★★ Arka plan işleri ayrıldı (`kernel/services.c`): `klogd` log, `flushd` disk eşitleme ve güvenlik duvarı kuralları, `watchdogd` izleme (diske dokunmaz)
- [x] ★★ Takılan kernel servisi (`watchdog stuck AD`) ve işlemci sıcaklığı (`cpu hot N`) olay kanalında duyurulur
- [x] ★★★ Gerçek kartta doğrula: logda `CPU 1 is watching` ve `cpu ... C, limit ... C` satırları (QEMU'da sıcaklık algılayıcısı yok) _(2026-12-29: `CPU 1 is watching, limit 10 s` ve `30 C, limit 105 C`)_
- [ ] ★★ Tek çekirdekte ya da `smp=0` ile kilitlenme yakalanamıyor; PMU sayacıyla NMI üretilebilir
- [ ] ★★ Görevler çekirdeklere dağıtılınca bekçi her çekirdeği izlemeli (bugün yalnızca ilk çekirdek görev çalıştırıyor)
- [ ] ★★ Takılan `netd` ya da `desktop` yalnızca bildiriliyor; elindeki kilitler bilinince güvenle yeniden başlatılabilir
- [ ] ★ Sıcaklık Görev Yöneticisi'nde ve üst çubukta gösterilsin _(2026-12-29: Görev Yöneticisi'nde var, kartta bakılacak; üst çubuk kaldı)_
- [ ] ★ `panic_reboot` açıkken üç NMI'nin sonuçsuz kaldığı son çare (yeniden başlatma) denenmedi

## 37. Hesap güvenliği: sudo, izinler, istem (2026-12-27)

- [x] ★★★ `system`'e geçiş yalnızca `sudo` / `su` ile; standart hesap hiç geçemez. Yönetici oturumu da dar yetkiyle çalışır
- [x] ★★★ Parolalı yönetici varken `system` giriş ekranında, telnette ve FTP'de kapalı; parolasız `system` ikinci hesap varken açılmaz
- [x] ★★★ SUID (yalnızca `sudo.elf`; bit kernel tablosunda, diskte değil), ayrı okuma / yazma / çalıştırma kuralları, USB ve `var` içinden program çalışmaz
- [x] ★★★ Parola özetleri hesabın kendisine de kapalı; beş yanlıştan sonra artan bekleme (giriş ekranı, telnet, FTP, sudo ortak)
- [x] ★★ `whoami`, `hostname`, `ls -l`, `ali@zerux:~$` istemi; `ayar makine.ad`; Ayarlar'da *Yönetici olarak*
- [x] ★★★ Seri konsol (UART) da parola sorsun; disk şifreleme olmadan elle ulaşan biri hesapları hâlâ aşar
- [ ] ★★ FTP oturumu girenin kimliğine geçsin (bugün yönetici diskin kök dizinine `sudo`suz yazabilir)
- [ ] ★★ Terminalden bağımsız kabuk programı: `sudo -s` pencere açmadan telnette de çalışsın
- [ ] ★★ `sudo` komut geçmişi ayrı bir denetim dosyasında dursun
- [ ] ★ Dosya sahibi ve izinleri diskte tutan bir dosya sistemi (FAT32'de yeri yok): dosya başına izin ve `chmod`
- [ ] ★ Gezgin'de "Yönetici olarak aç" ve özelliklerde sahibi / izinler

## 38. Dış inceleme ve yeni istekler (2026-12-27)

- [x] ★★★ `/live/tasks` 66 görevden sonra kesiliyordu (`init` bile düşüyordu): 32 KB, 70 ek görevle test
- [x] ★★ Olmayan hesaba yanıt hızlıydı ve bekletme iletisi hesabı ele veriyordu: uzaktan girişte süre ve ileti aynı
- [x] ★★★ Seri konsol parolası: varsayılan kapalı, yalnızca system açar (Ayarlar > Güvenlik, `ayar konsol.parola`)
- [x] ★★ Konsolda yazılan parola seri hatta `*` olarak yankılanıyor (kayıt dosyasına düz metin düşüyordu)
- [x] ★★ Hesap açılınca `desktop documents downloads music pictures data` klasörleri; Gezgin'de kısayolları
- [x] ★★ Dock pencerenin önünden çekilir, fare alt kenara değince geri gelir; büyütülen pencere ekranın altına kadar iner
- [x] ★★★ **Dil birliği ve dil ayarı.** Varsayılan İngilizce, Türkçe seçilebilir
  - Bütün metinler tek anahtarla `tr("...")` üzerinden; İngilizce metin anahtarın kendisi, Türkçesi `cfg/lang/tr.txt` içinde
  - `cfg/locale.cfg` (`LANG=en|tr`), Ayarlar > Dil, `LANG` ortam değişkeni; değişince olay kanalından bütün pencereler yenilenir
  - Sıra: libzui ve Ayarlar, masaüstü ve giriş, komutlar, kernel iletileri (kernel hep İngilizce kalır)
  - Komut ve ayar adları (`ayar`, `servis`, `ses.duzey`) İngilizce olur, eskileri bir sürüm boyunca çalışır
  - Test: çevirisi eksik anahtar derlemeyi durdurur; testler metne değil çıkış koduna bakar
- [ ] ★★★ **Disk şifreleme.** Varsayılan kapalı, yalnızca system, Ayarlar > Güvenlik
  - Sektör katmanında (FAT32'nin altında) AES-256-XTS; i3-540'ta AES-NI yok, yazılımla hız ölçülmeli
  - Diskin anahtarı rastgele üretilir, paroladan türetilen anahtarla sarılıp başlıkta iki kopya saklanır; parola değişince disk yeniden yazılmaz
  - Önkoşul: gerçek rastgelelik kaynağı (bugün yok), disk bağlanmadan önce çalışan parola ekranı, `boot.cfg`'nin şifresiz kalan küçük bir alana taşınması
  - Var olan diski yerinde şifrelemek elektrik kesilince veri kaybettirebilir: kaldığı yeri yazan, sürdürülebilir çevirme ve kesinti testi
  - Kurtarma anahtarı: parola unutulursa veri geri gelmez, kullanıcıya açılırken gösterilir
- [ ] ★★ DHCP kirası: süreyi (seçenek 51) oku, yarısında yenile, bitince adresi bırak
- [x] ★★ _(2026-12-28: sınır 1046016 bayt, QEMU'da denendi; H55'te denenmedi)_ Kernel boyutu sınırı: 409600 baytın 359040'ı dolu; `boot2.asm` sınırı büyük bir özellikten önce yükseltilmeli
- [x] ★★ _(2026-12-28, bölüm 34 adım 1)_ 64 bit hazırlığı: adres taşıyan `uint32_t` alanlar `uintptr_t` olsun (çok çekirdekli zamanlamadan önce)
- [ ] ★ Aurora ve `wget` dosyayı kullanıcının `downloads` klasörüne indirsin _(2026-12-29: Aurora indiriyor; `wget` bulunulan klasöre yazmayı sürdürüyor)_

## 39. Güvenlik incelemesi: bellek ve açık dosyalar (2026-12-27)

- [x] ★★★ Programın kodu ve sabitleri salt okunur (ELF bölüm izinleri); eskiden bütün sayfalar yazılabilirdi
- [x] ★ `security=log` ile açılışta uyarı: izinler uygulanmıyor
- [x] ★★★ Veri, yığın ve heap'ten kod çalıştırılamasın (NX). 32 bit sayfalamada yok: PAE ya da 64 bit geçişiyle birlikte
      _(2026-12-28: 64 bitte var; kernel heap'i, yığınları ve verisi de çalıştırılamaz, testi "NX". 32 bitte yok, olmayacak)_ _(64 bit için bitti; 32 bitte olmayacağı kararlaştırıldı)_
- [ ] ★★★ VFS kilitleri: açık dosyanın konumu (`offset`) ve kapanış. Görevler bugün tek çekirdekte çalıştığından çekirdekler arası yarış yok, ama
  aynı açık dosyayı paylaşan iki işlem sırayı bozabilir; çok çekirdekli zamanlamadan önce bitmeli. Test: iki işlem aynı fd'ye yazar, hiçbir satır kaybolmaz
- [ ] ★★ Oturum değişince (`sec_login`) açık kalan fd'ler: bugün `sudo` kendisi kapatıyor. Genel kural `O_CLOEXEC`; giriş ekranı ve telnet için test _(2026-12-29: `O_CLOEXEC` hazır, bu programlar henüz kullanmıyor)_
- [ ] ★★ Bozuk işaretçi testi: her sistem çağrısına geçersiz, sayfa sınırını aşan ve salt okunur adres (stress rastgele deniyor, tek tek liste yok)
- [ ] ★★ Aygıt izinleri: uygulama ses, ağ, USB ya da kamera için ilk kullanımda sorar (bir kez / oturum / kalıcı); kararı kernel uygular
- [ ] ★★ Ölçüm: dosya açma, program başlatma, çizim ve paket süreleri tek komutta (`olcum`); iyileştirme bundan sonra
- [ ] ★ Program büyük bir tampona tamamı alınmadan, parça parça yüklensin (bugün en çok 4 MB geçici bellek)
- Gerek görülmeyenler: kullanıcı grupları ve ACL (tek kişilik bilgisayar; FAT32'de yeri de yok, bkz. bölüm 37), `security.c`'yi bölmek

## 40. Dil ayarından kalanlar ve ses ölçümü (2026-12-27)

Yapılan: `tr("...")`, `cfg/lang.cfg`, Ayarlar > Dil, `ayar language`, İngilizce ayar ve alt komut adları (eskileri de geçerli), eksik çeviride duran
imaj denetimi. Çeviriler `cfg/lang/tr.txt` içinde (kaynağı `user_apps/lang/tr.txt`).

- [x] ★★ Komut ve program adları hâlâ Türkçe: `ayar servis olay ses`, `giris muzik resim agpanel sespanel`. Yetki tablosu, simgeler ve veri klasörleri ada bağlı:
  hepsi tek seferde değişmeli, eski adlar bir sürüm boyunca çalışmalı
- [ ] ★ Dil değişince masaüstü ve açık programlar oturumu kapatmadan yenilensin (olay kanalından)
- [x] ★ Kernel'in çizdiği pencere başlıkları Türkçe harfleri sade gösteriyor ("Görev" -> "Gorev"); başlığı libzui yazı tipiyle çizmek
- [ ] ★ `web/index.html` örnek sayfası ve kendini sınama iletileri Türkçe; sınama iletileri geliştirici içindir, kalabilir
- [ ] ★★ Bekçi ile ses: QEMU'da (KVM yok, TCG) `make test-ses` bekçi açıkken ara sıra MP3 testinde kesilme görüyor, kapalıyken (`watchdog=0`)
  temiz koşularda görülmedi. Bekçinin ikinci çekirdekteki zamanlayıcısı seyreltilip yeniden ölçülmeli; gerçek H55 kartında da denenmeli

## 41. Çökme ekranı, tekerlek, Tab ve program adlarından kalanlar (2026-12-27)

Yapılan: siyah panik ekranı `:(` (seçili dilde), PS/2 ve USB klavyede üç ışığın yanıp sönmesi, fare tekerleği (PS/2 ve USB), terminalde Tab / 1000 satır geçmiş /
kaydırma çubuğu, telnette Tab, İngilizce program adları (eskileri açılıyor), pencere başlıklarında Türkçe harf, `make test-ekran`.

- [ ] ★★ Gerçek H55 kartında denenecek: USB klavyede ışıkların yanıp sönmesi (`boot.cfg`: `inject=13`) ve USB farenin tekerleği (`dmesg` içinde "mouse ready (wheel)") _(2026-12-29: tekerlek H55'te tanındı, `mouse ready (wheel)`; klavye ışıkları kaldı)_
- [ ] ★ Ayar dosyalarının adları hâlâ Türkçe: `cfg/uzak.cfg`, `cfg/giris.cfg`, `cfg/parola/`, `users.cfg` içindeki rol sözcükleri. Yetki kuralları bu adlara bağlı;
  değişirken eski dosya okunup yenisine taşınmalı
- [ ] ★ Eski Türkçe komut adları (`ayar`, `servis`...) 0.3'ten sonra kaldırılacak: `user_apps/libc/syscalls.c` içindeki `OLD` tablosu
- [ ] ★ Terminalde metin seçme, kopyalama ve yapıştırma; Ctrl+R ile geçmişte arama
- [ ] ★ Panik raporu diske de yazılsın (açılışta ayrılmış sektörlere), sonraki açılışta gösterilsin: seri kablosu olmayan makinede rapor kayboluyor

## 42. İkinci güvenlik incelemesi: ağ, pencere ve kaynak sınırları (2026-12-27)

- [x] ★★★ Sistem hizmetlerinin portlarını (1024 altı, 2121, 2122) yalnızca `system` dinler: kapalı telnetin yerine sahte giriş ekranı açılamaz
- [x] ★★★ Bir program başkasının penceresini öne getiremez, küçültemez, büyütemez (`ZX_CAP_UI_SYSTEM` gerekir)
- [x] ★★ `/wire/serial0` yalnızca `ZX_CAP_CONTROL` ile açılır: seri konsola sahte satır basılamaz
- [ ] ★★★ **Sıradaki:** kaynak sınırları. Açık dosya tablosu bütün sistemde 128, program sayısı sınırsız: yetkisiz bir program tabloyu doldurup belleği
  bitirebiliyor. Kullanıcı ve program başına açık dosya, program, pencere, soket ve olay dinleyicisi (bugün 16) sınırı; bir kısmı `system`'e ayrılmalı.
  Test: sınıra dayanan program hata alır, başka oturum dosya açıp program başlatabilir
  - _(yazıldı 2026-12-28; QEMU'da test edildi, 901/901)_ `system` dışındaki her kullanıcı: 64 program, 128 açık dosya (tablo 256 oldu), 32 soket, 8 olay dinleyicisi; hepsi birlikte en çok
    192 dosya, 48 soket, 12 dinleyici alır, kalanı `system`'indir (`security.h`: `SEC_USER_*`). Pencere ve bellek sınırı yok, sırada
- [ ] ★★★ Ağ ve belge izinleri ayrılmalı: bugün her program onu açan kullanıcının bütün belgelerini okuyup dışarı gönderebilir. Bilinmeyen programa ağ kapalı;
  Aurora ve indirme programları belge klasörüne yalnızca dosya seçiciyle ulaşır (bkz. bölüm 39, "ilk kullanımda sorar")
- [ ] ★★ Yeni açılan pencere odağı kendiliğinden alıyor: parola yazılırken açılan pencere tuşları yakalayabilir. Kullanıcı yazarken yeni pencere arkada açılmalı
- [ ] ★ `/live/events` ve olay kanalı: hangi program hangi konuyu dinleyebilir

## 43. Sıradaki işler, konuşulan sırayla (2026-12-27)

Yapılan: USB bellekten açılış (sistem diski SATA/IDE'de yoksa açılan bellek beklenir, bağlanır; öteki disklere yazılmaz), açılış sektörü gerçek
BIOS'lara göre düzeltildi (etkin bölüm, CHS, BPB boşluğu), örnek resimler `users/system/pictures` içinde. QEMU'da H55'e benzeyen makinede denendi.

- [ ] ★★★ 1. **Kaynak sınırları** (bölüm 42): tek program açık dosya tablosunu ya da belleği dolduramasın
- [x] ★★★ 2. **Gerçek Foxconn H55'te deneme**: imaj USB belleğe yazılıp açılır. Bakılacaklar: açılış, USB klavye ve fare, SATA disklerin görünmesi (`dmesg`),
  ses, RTL8111 ağ, üç ışık (bölüm 13.1, 41). Çıkan hatalar bu sırayı değiştirebilir
- [ ] ★★★ 3. **Ağ ve belge izinleri** (bölüm 39, 42): Android'deki gibi ilk kullanımda sorulan izin
- [x] ★★★ 4. **64 bit** (bölüm 34): 6 GB belleğin tamamı ve NX _(2026-12-29)_
- Daha sonra: SSH, disk şifreleme, ekran çözünürlüğü
- [x] ★ USB'den açıkken bellek çekilirse sistem yeniden başlatılmalı; bugün yalnızca loga yazılıyor, ekranda uyarı yok _(2026-12-29: 2 saniye içinde dönmezse ekranda uyarı; geri takılınca sistem yeniden başlatmadan sürer)_

## 44. Gerçek H55'te ilk açılış (2026-12-27)

USB bellekten açıldı. Fotoğraf ve ağdan denetimle görülenler: masaüstü, USB fare, RTL8168 (DHCP, internet, kablo çekilip takılması), ALC662 tanındı
ve hoparlör takılı göründü, dil değişimi, uzaktan telnet ve FTP karşılaması.

- [x] ★★ Kablo çekilince "The internet connection works." yazısı ekranda kalıyordu
- [x] ★ FTP, parolası doğru ama yönetici olmayan hesaba yalnızca "Login failed" diyordu; artık nedenini söyler
- [x] ★★ `tools/test_uzak.py`: gerçek makineyi ağdan dener, donanım çıktılarını `logs/` altına toplar
- [ ] ★★ `test_uzak.py` gerçek H55'te bir yönetici hesabıyla çalıştırılacak (FTP dosya aktarımı ve hızı, donanım çıktıları)
- [ ] ★★ Elle bakılacak: hoparlörden ses gelmesi, SATA disklerin görünmesi, klavye ışıkları, fare tekerleği, uzun süre açık kalma _(2026-12-29: ses, SATA ve tekerlek tamam; klavye ışıkları ve uzun süre açık kalma kaldı)_

## 45. H55'ten ikinci tur: SATA, kapatma, ses ve yeni istekler (2026-12-27)

`lspci` çıktısı: SATA denetleyicisi `8086:3b20` ve `8086:3b26`, sınıf 01.01, yani BIOS'ta "IDE" kipinde.

- [x] ★★★ IDE sürücüsü yalnızca 0x1F0'daki ilk diske bakıyordu: iki kanal, ikişer aygıt, BAR'dan gelen adresler ve 48 bit adres (137 GB üstü) eklendi
- [x] ★★ Genişletilmiş (mantıksal) bölümler; `lsblk`: diskler, bölümler ve dosya sistemlerinin adı
- [x] ★★★ Kapatma: ACPI (FADT + DSDT `_S5_`); önceden yalnızca sanal makinede kapanıyordu. Yeniden başlatmaya iki yedek yol
- [x] ★★ `dmesg` yalnızca 1 KB gösteriyordu; ayrıca `dmesg boot` açılış satırlarını saklar, `boot.log` da onlarla başlar
- [x] ★★★ **ALC662'den ses gelmiyor.** Kart tanınıyor, jak takılı görünüyor, çalma gerçek süresinde bitiyor. `sound all` artık yükselteç, güç, akış, GPIO ve
  DMA durumunu da döküyor; H55'ten gelecek çıktıya göre düzeltilecek _(H55'te 2026-12-29 ses duyuldu, arka çıkış)_
- [x] ★★★ SATA ve kapatma gerçek H55'te denenecek _(2026-12-29: `CT500BX500SSD1, 476940 MB` tanındı, güç tuşu gücü kesiyor)_
- [x] ★★ **Dosya gezgini sol menüsü**: standart sıra: Kullanıcı klasörleri (Masaüstü, Belgeler, Resimler, Müzik), Diskler (sistem, USB, öteki diskler), Ağ, Çöp
- [x] ★★ **Canlı bağlantılar** (`ss -tulnp` gibi): dinleyen portlar, hangi program ve pid, bağlı adresler; telnet/FTP (ileride SSH) ile kimin hangi hesapla bağlı
  olduğu (`who`). Bugün `netstat` var ama program ve hesap göstermiyor
- [x] ★★ **Bildirimler** _(2026-12-29: sol üstte, sesli, çanda son 32 bildirim; "disk doldu" olayı 50. bölümde)_: ekranın köşesinde kısa bildirim ve geçmişi; olay kanalından beslenir. İlk olaylar: USB takıldı/çıktı, sürücüsü yok ("tanınmadı"), kablo, disk doldu
- [x] ★★ **Ayarlar > Aygıtlar** _(2026-12-29)_: USB aygıtları (ad, tür, hız, sürücü var/yok), diskler (`lsblk`), ses ve ağ kartı
- [ ] ★ NTFS okuma, ext4 okuma (yalnızca okuma): Windows ve Linux bölümlerindeki dosyalar; bugün yalnızca adları görünür
- [ ] ★ IDE için DMA (bugün PIO: doğru ama yavaş)

## 46. Ekran: çözünürlük, görünüm, ekran görüntüsü (2026-12-27)

Açılış her zaman 1024x768 (4:3) ister; H55'in monitörü (BenQ G922HDAL) geniş ekran. Görüntü bu yüzden esner ya da kenarda boşluk kalır.

- [x] ★★★ 1. Açılışta monitörün kendi çözünürlüğünü (EDID, VBE 4F15h) öğren, BIOS'un kip listesinde varsa onu seç; yoksa en yakın geniş kip, o da yoksa 1024x768.
  Bulunan kipler loga yazılır. `boot.cfg` ile elle seçim ve açılmayan kipten geri dönüş
  _(2027-01-01: yazıldı; QEMU'da 1280x800, 1366x768 monitörde 1280x768, 1920x1080. Açılmayan kipte 1024x768'e döner. H55'te denendi: monitör 1366x768 dedi ama BIOS yalnız 640x480, 800x600, 1024x768, 1280x1024, 1600x1200, 1920x1440 sunuyor; ekran 1024x768 kaldı -> 5. madde gerekli. Kalan: elle seçim)_
- [ ] ★★ 2. Ayarlar > Ekran: çözünürlük seçimi (yeniden başlatınca geçerli)
- [x] ★★ 3. Ekran görüntüsü: PrtSc tüm ekran, Alt+PrtSc etkin pencere; PNG olarak kullanıcının Resimler klasörüne. Yalnızca oturumdaki masaüstü alabilir,
  parola ekranında kapalı
- [ ] ★★ 4. Görünüm: kenarı yumuşatılmış yazı tipi, düz başlık çubuğu, yuvarlak köşe, yumuşak gölge, ortak boşluk ölçüleri (tema dosyasından)
- [ ] ★★★ 5. BIOS geniş kipi sunmuyorsa (H55'te sunmuyor): Intel HD Graphics (8086:0042) için kendi kip sürücümüz. Zor; ancak 1. madde yetmezse

## 47. Liste denetimi ve küçük işler (2026-12-27)

Açık maddeler tek tek koda ve test kayıtlarına bakılarak denetlendi. Sonradan yapıldığı halde açık kalmış olanlar (programların kernel'den
çıkması, hesaplar ve giriş ekranı, USB klavye ve hub, Türkçe yazı tipi, "Doğrulanmadı" satırları...) işaretlendi. Yarısı yapılmış maddeler
açık bırakıldı; eksik kalan parçaları:

- `rename`, dosya tarihleri ve USB ayırma var; `ftruncate` ve `fsync` yok (bölüm 11) _(2026-12-29: `ftruncate`, `pread`, `pwrite` yazıldı; `fsync` yok)_
- Program kodu salt okunur; veri ve yığın için NX yok (11, 39)
- Gezgin'de sütuna göre sıralama var; simge görünümü yok (5.3)
- `wget` Downloads klasörüne indirir; Aurora henüz indirmez (38)
- Dosya tarihleri RTC'den yazılır; SNTP yok (19.2)

Bu turda yapılanlar:

- [x] Gezgin sol menüsü üç gruba ayrıldı: Klasörler, Diskler (USB bellekler burada), Sistem; ada, türe, boyuta göre sıralama
- [x] `ss`: portlar, bağlantılar, program/pid ve kullanıcı. `who`: masaüstü, telnet ve FTP ile kim, nereden bağlı
- [x] PrtSc / Alt+PrtSc: ekran görüntüsü, `pictures` klasörüne PNG
- [x] Dosyaların oluşturma ve değiştirme tarihi gerçek saatten yazılır (önceden hep 1 Ocak 1980)
- [x] Resim Görüntüleyici küçültülerek açılan fotoğrafın gerçek boyunu da gösterir
- [x] `kernel/implementation_plan.md` (6 bayt, bozuk) silindi
- [ ] ★ Gezgin'de değiştirme tarihi sütunu: `stat` bugün tarih vermiyor, ABI'ye sona ek alan gerekir
- [x] ★ Ekran görüntüsü alınınca ekranda bildirim _(2026-12-29)_
- [x] PNG açıcı (kernel ve libzui): sabit Huffman tablosu 288 simge, dizi 286 yerdi; bazı piksel değerleri bozuk okunuyor, dizinin dışına
      yazılıyordu. Ekran görüntüsünün "yaz, geri aç, karşılaştır" testi yakaladı
- [x] ★★★ Kernel sınırına yaklaşık 30 KB kaldı (379 / 409 KB): sıradaki büyük özellikten önce `boot2.asm` sınırı yükseltilmeli _(2026-12-28: sınır 1021 KB oldu)_
- [ ] ★★ H55: BIOS'ta SATA kipi AHCI yapılabiliyorsa o kip de denenmeli (önce bugünkü IDE kipi)

## 48. C derleyicisi (2026-12-27)

- [x] `cc`: ZeruX'un içinde çalışan küçük C derleyicisi; tek geçişte `.elf` üretir (`user_apps/apps/cc/`, README 9.12)
- [x] int, char, float, işaretçi, dizi, metin; if / for / while / do / switch; printf, scanf ve temel işlevler hazır
- [x] Üretilen program yetkisizdir; testleri `cc test` ile `make test` içindedir
- [ ] ★★ `struct`, `unsigned`, `double`, `enum`, `typedef`
- [ ] ★★ Dosya okuma ve yazma işlevleri (`fopen`): önce derlenen programa dosya izni nasıl verilecek, karar gerekir
- [ ] ★ Metin Düzenleyici'de "Derle ve çalıştır"; hata satırına gitme
- [ ] ★ Birden çok kaynak dosya ve `#include "dosya.h"`
- [ ] ★ Basit en iyileme (sabitler, gereksiz push/pop)

## 49. Büyük hedef: Firefox (2026-12-28)

Hazır Linux x86_64 Firefox paketi ZeruX'ta çalışsın. Ayrıntılı plan, ölçümler ve kodla karşılaştırma: `docs/FIREFOX_PLANI.md`.
Aşağıdakiler duraklardır; maddelerin kendisi o dosyadadır (bölüm 8.4). Her durak testiyle biter.

- [ ] ★★★ **A.** H55 denemesi, kernel yükleyicisi (512 KB duvarı), kaynak sınırları (bölüm 42) _(2026-12-29: kart denemesi ve yükleyici bitti; pencere ve bellek sınırları kaldı)_
- [x] ★★★ **B.** 32 bitte adres türlerinin temizliği ve ABI'deki adres alanları (bölüm 34, 1. adım) _(2026-12-28)_
- [x] ★★★ **C.** 64 bit, 6 GB RAM, 4 GB altı DMA belleği, NX, SSE (bölüm 34) _(H55'te 2026-12-29 açıldı)_
- [ ] ★★★ **D.** Bellek yöneticisi, thread, futex, sinyal, TSC saati _(2026-12-29: mmap, thread, futex ve saat bitti; sinyal, `fork` ve sayfa önbelleği kaldı)_
- [ ] ★★★ **E.** ext2, yerel soket, CSPRNG, ağ ve belge izinleri (bölüm 39, 42) _(2026-12-29: CSPRNG, `epoll`, `eventfd` ve beklemeyen soketler bitti; yerel soket, ext2 ve izinler kaldı)_
- [x] ★★ **F.** Linux kapısı (`kernel/linux/`, kapatılabilir): busybox → glibc → bash → Python → curl _(2027-01-01: hepsi çalıştı; `bash` etkileşimli kullanımda eksik, bölüm 52)_
- [ ] ★★ **G.** Xvfb penceresi, xterm, Pale Moon, `firefox --headless` _(2027-01-01: Xvfb ve `firefox --headless` tamam; xterm ve Pale Moon denenmedi)_
- [ ] ★★ **H.** Firefox penceresi, HTTPS, YouTube, ses, çok çekirdek (bölüm 10) _(2027-01-01: pencere QEMU'da açıldı, gerisi sırada)_

Değişmeyen kurallar: ZeruX'un kendi ABI'si ve programları kalır, Linux kapısı ayrı ve kapatılabilirdir, Linux kaynak kodu kopyalanmaz. Firefox ESR 153'ün istediği çağrılar ve ortam ölçüldü (`FIREFOX_PLANI.md` bölüm 9, araç `tools/linux/trace.c`).

### 49.0 Sürüm hedefleri (karar: 2026-12-28)

| Sürüm | Ne zaman yayınlanır |
|---|---|
| **0.3** | 64 bit kernel ve programlar bütün testlerden geçince ve H55'te açılınca (durak C) |
| 0.3.x | Aradaki duraklar bittikçe: thread ve bellek (D), ext2 ve yerel soket (E), Linux araçları (F), ilk Linux penceresi (G) |
| **0.4** | Firefox penceresi yerel sayfayı açınca (durak H'nin başı) |
| 0.4.x | HTTPS siteleri, YouTube, ses. Ek çağrılar o zaman yeniden ölçülür (`tools/linux/firefox.py`) |

**Amaç Linux'a benzemek değil, bir tarayıcı çalıştırmaktır** (karar: 2026-12-28). Linux kapısı yalnızca bunun aracıdır:

- Bir Linux çağrısı, Firefox ölçümünde gerekli çıktıysa ya da yoldaki deneme programı onsuz ilerleyemiyorsa yazılır; "Linux'ta var" diye yazılmaz
- busybox, bash ve Python hedef değil, kapıyı sınayan basamaklardır. Çalışmaları ek kazançtır
- ZeruX programları kendi ABI'sinde kalır, Linux kapısını kullanmaz. Thread, bellek ve soket gibi ortak parçalar önce ZeruX için tasarlanır

### 49.1 Yazıldı, denenmesi kaldı (2026-12-28)

- [x] ★★★ Kernel yükleyicisi parça parça okuyup her parçayı 1 MB'ın üstüne taşıyor; sınır 400 KB yerine 1021 KB (`boot2.asm`). QEMU'da ve H55'te açılış denemesi gerekir _(QEMU'da geçti; H55 kaldı)_ _(H55'te 2026-12-29 açıldı)_
- [x] ★★★ Ses kartının dökümü kendiliğinden `var/log/sound.log` dosyasına yazılıyor. H55'te bir şarkı çalınıp USB bellekten bu dosya alınacak _(2026-12-29: dosya H55'ten alındı)_
- [x] ★★★ Adres türleri 64 bite hazır; yalnızca 32 bit donanım dosyaları kaldı (`gdt`, `idt`, `tss`, `isr`, `smp`, `usermode`, `vmm`): 2. adımda ayrılacak _(2026-12-28: ayrıldı, `kernel/arch/x86/`; QEMU'da bütün testler geçti: 895 çekirdek testi, ağ, USB, disk, ekran, ses. H55'te denenmedi)_ _(H55'te 2026-12-29 çalıştı)_
- [ ] ★★★ **`testall`** (2026-12-28): bütün testleri çalışan makinede koşar, çıktıyı `var/log/test.log` dosyasına yazar; disk hızı, ağ geçidi ve ses
      ayrıca denenir. QEMU'da `make test-testall` ile sınanır. H55'te yeni yazılmış imajla çalıştırılıp dosya alınacak. Dışarıdan bağlanan testler
      (`test-net`, `test-lan`, `test-usb`, `test-fault`) kapsamında değildir: ikinci bir bilgisayar ya da sanal aygıt isterler
- [x] ★★ Disk kilidi: art arda işlem yapan görev kilidi bırakır bırakmaz geri alıyor, bekleyenlere (log, öteki programlar) uzun süre sıra gelmiyordu _(2026-12-28)_
- [x] ★ Olmayan sistem çağrılarını durmadan deneyen program kernel logunu dolduramaz: saniyede en çok 10 satır _(2026-12-28)_
- [ ] ★★ Sistem USB bellekten açılınca disk işleri QEMU'da çok yavaş (4 MB: yazma yaklaşık 80 KB/sn, okuma 200 KB/sn). Kartta `testall`'un yazdığı hıza bakılacak;
      yavaşsa küçük yazmalar birleştirilmeli
- [x] ★★★ **`mmap`, `munmap`, `mprotect`** (boş bellek): bölge listesi, `PROT_NONE`, `MAP_FIXED`, izin değiştirme; 100.000 rastgele işlem testi iki mimaride _(2026-12-29)_
- [x] ★★★ `mmap` devamı: dosyadan özel eşleme (`MAP_PRIVATE` + fd) _(2026-12-29: içerik çağrı sırasında okunur)_
- [x] ★★★ Sayfa önbelleği _(2027-01-01, kalanı 52. bölümde)_: dosya dokundukça okunsun, aynı dosyayı açan programlar RAM'i paylaşsın; `MAP_SHARED` ve adla açılan paylaşımlı bellek bunun üstüne
      _(2026-12-29: RAM'deki dosya için `MAP_SHARED` ve `memfd_create` yapıldı, programlar arası `futex` ile; kalan: diskteki dosya ve adla açma)_
- [x] ★★★ Thread'ler: aynı bellekte ikinci görev, `futex`, thread'e özel veri (TLS). Sonra görevlerin çekirdeklere dağıtılması (bölüm 10): programlar bugün tek çekirdekte
      _(2026-12-29: thread, futex ve TLS yapıldı, `threadtest`; kalan: çekirdeklere dağıtmak)_ _(2026-12-29: çekirdeklere dağıtma da bitti)_
- [ ] ★★ Thread'lerin devamı: `pthread_rwlock`, semafor, mutlak saatli `pthread_cond_timedwait`; ZXAPI `CreateThread`; çok thread'li bir programın işlemciden daha çok pay alması
      _(2026-12-29: `pthread_rwlock` ve semafor yapıldı: `semaphore.h`)_
      (sıra thread başına dönüyor)
- [ ] ★★ Thread'li uzun deneme: 1 saat `threadtest` döngüsü (kartta `testall` ile birlikte)
- [ ] ★★ `mprotect` yalnızca `mmap` bölgelerinde çalışır; program kodu, heap ve yığın için `-ENOMEM`. Paylaşılan kütüphane yükleyicisi gelince genişletilecek
- [x] ★★★ Kartta bütün loglar diske (2026-12-29): `boot.log` kesintisiz, önceki 9 açılış durur, `hardware.log` eklendi. Panik, donma ya da reset'ten
      sonra son satırlar RAM'den kurtarılır (`make test-konsol` QEMU'da sıfırlayarak sınar; H55'in BIOS'u belleği siliyor mu, denenmedi)
- [ ] ★ `munmap` boşalan sayfa tablolarını hemen vermez, program bitince döner (2 MB adres başına 4 KB)
- [x] ★ `malloc` büyük istekleri `mmap` ile alsın: bugün heap'in ortasında kalan boşluk sisteme dönmüyor _(2026-12-29: 128 KB üstü ayrı bölge, küçükler boy sınıflarında, thread başına önbellek; `malloctest`)_

### 49.2 Kartta toplu deneme

Karta her gün ulaşılamıyor: denemeler birikir, bir oturuşta yapılır, sonra `var/log` klasörünün tamamı alınır.

- [x] 64 bit imaj H55'te açılıyor mu, masaüstü, klavye ve fare çalışıyor mu _(2026-12-29)_
- [ ] `sudo testall` sonuna kadar (yeni yazılmış imajda; diski USB bellek olduğu için uzun sürebilir)
- [x] Bir MP3 ya da sistem sesi çalmak: ses duyulmasa da `sound.log` için gerekli _(2026-12-29)_
- [ ] Denemenin sonunda sistem çalışırken **reset düğmesine** basıp yeniden açmak (fişi çekmeden): `boot-1.log` içinde "kept in RAM" satırı varsa H55 belleği silmiyor demektir.
      Donma ya da panik olursa da fiş çekilmez, reset'e basılır
- [x] Kapatırken menüden kapatmak: güç gerçekten kesiliyor mu _(2026-12-29)_

**İlk 64 bit deneme (2026-12-29):**

- [x] 64 bit imaj H55'te açıldı: 4 çekirdek, 5879 MB, masaüstü, klavye, fare, ağ ve telnet çalıştı
- [x] Ses karttan ilk kez duyuldu (ALC662, arka çıkış; `sound.log`: geç yazma yok)
- [x] Güç tuşuyla kapatma güç kesiyor
- [ ] Reset düğmesi ekranda bir şey değiştirmedi: kablosu takılı olmayabilir. RAM'de saklanan günlük bu yüzden denenemedi
- [ ] `sudo testall` 317/367: "fat32" testinden sonra USB bellek okunamaz oldu. Bellek Mint'te de `boot.log`, `sound.log` ve
      `test.log` dosyalarının sonunu okurken "Input/output error" verdi. Belleğin kopyası incelendi: bellek okunuyor, FAT'in
      1. kopyasında 196. sektörün ve 25176. kümenin yerinde `var/log` klasörünün içeriği var; 2. kopya sağlam. Kopma, testlerin
      405. saniyesinde, günlük diske yazılırken olmuş

### 49.3 Kopan USB diskten geri dönme (2026-12-29)

- [x] Denetleyicinin onayı kaybolursa liste yeniden başlar (önce denetleyici kalıcı olarak kapatılıyordu)
- [x] EHCI: sıra biti (toggle) denetleyici QH'yi bıraktığını onayladıktan sonra okunur. Erken okunan eski değerle gönderilen veriyi
      bellek yineleme sanıp atabilir; yanlış yazmaların en olası nedeni budur ama kartta henüz doğrulanmadı.
      Kart bu durumu yaşarsa günlükte "data toggle is written back late" satırı çıkar
- [x] Yanıt vermeyen belleğin portu sıfırlanır; aynı adresle kaldığı yerden sürer
- [x] Donanım hatasıyla duran denetleyici yeniden başlatılır (en çok 5 kez)
- [x] Kopup geri gelen sistem belleği `/disk/fat0` olarak yeniden bağlanır; o sırada açık dosyalar hata alır
- [x] Okunamayan disk "dosya yok" yerine "Input/output error" gösterir
- [x] `make test DISK=usb`: bütün kernel testleri USB bellekten açılan sistemde
- [x] Bunları H55'te denemek (`testall` içindeki "usb-hata" grubu) _(2026-12-31: kartta 7/7 geçti)_
- [x] Disk tamamen koptuğunda son günlük satırlarını ekranda gösterecek bir yol (reset çalışmadığı için) _(2026-12-29: uyarı ekranının altında son günlük satırları; Esc masaüstüne döner)_
- [x] Kökteki 15 PNG tek klasöre alındı: `/disk/fat0/images` (kendi duvar kağıdın için artık `images/wallpaper.jpg`)

### 49.4 Açılış ve kapanış ekranı, diskler (2026-12-29)

- [x] Fare imleci açılış resminden önce görünmez; masaüstü ya da giriş ekranı çizilince çıkar
- [x] Kapatma ve yeniden başlatma: "Kapatılıyor..." yazısı hemen çıkar (sistemin dilinde), ses ondan sonra çalar
- [x] Kapanırken programlar durdurulur, sonra günlük ve bekleyen yazmalar diske iner. Kapatılamazsa masaüstü geri gelir
- [x] ★ Kapanmadan önce programlara haber verilir: kaydedilmemiş belge varsa Metin Düzenleyici sorar, kapanma bekler
- [x] ★ Gezginin "Sürücüler" bölümünde SATA diskleri ve bölümleri (ad, boyut, tür). İçleri henüz açılmaz

## 50. Bildirimler, aygıtlar ve video (2026-12-29)

- [x] ★★★ Disk kilidi: aynı belleğe iki program birden erişince komutlar birbirine karışabiliyordu. Artık her diskin kilidi var ve sıra bekleyene
      devredilir (sürekli okuyan program ötekileri aç bırakamaz). H55'teki bozuk belleğin olası nedeni; kartta doğrulanacak ("disk-ortak" testi)
- [x] ★★ Güvenli çıkarma her yerde: `eject` komutu, gezginde satırın sağındaki düğme, bildirim listesi, Ayarlar > Aygıtlar
- [x] ★★ Bildirimler: USB takıldı / çıktı / tanınmadı, habersiz çekilen bellek, çöken program, başlatılamayan servis, takılan kernel servisi, ağ kablosu,
      azalan bellek, sıcak işlemci, ekran görüntüsü. Takma ve çıkarma için iki yeni ses
- [x] ★★ Video programı: AVI içinde MJPEG + PCM/MP3; sarma, ses, tam ekran, liste. Bozuk dosyalarla sınanır; `make test-video`
- [x] ★★ Kernel'de tam ekran pencere (`ZX_WIN_FLAG_FULLSCREEN`): yalnızca odaktayken en önde; Esc'i okumayan program ekranı kilitleyemez
- [x] ★ Programların `memcpy`, `memset` işlevleri dörder bayt çalışıyor (bayt bayttı)
- [ ] ★★ H55'te bakılacak: `testall` günlüğündeki "can do N frames per second" satırı, bildirim sesi, USB takma/çıkarma bildirimi
- [ ] ★★ MP4 (H.264 + AAC): kendi çözücüsünü ya da hazır, lisansı uygun bir kitaplığı ister. Hesabın çoğu SSE ile yapılmalı; i3-540'ta 480p gerçekçi hedef
- [ ] ★ Boş dosyaya küme ayrılıyor: Windows ve Linux açar, `fsck.fat` uyarır. Kayıtta küme 0 olmalı (`kernel/fs/fat32.c`)
- [ ] ★ Disk dolunca bildirim (olay kanalına `disk full`)
- [ ] ★ Tam ekran resim görüntüleyicide de olsun
- [x] ★★★ RTL8139 sürücüsü: iki görev birlikte paket yollarken gönderme sırası kayabiliyordu; sonraki paketler kartta bekliyor, telnet saniyelerce
      yanıt vermiyordu (QEMU'da yük altında). Artık yer alma ve yazma bölünmez; "nic" testi eski sürücüde tıkanıyor. H55'teki RTL8168 etkilenmiyordu
- [x] ★★ Kaybolan SYN|ACK 2 saniyede bir yeniden gönderiliyor (eskiden karşı tarafın yinelemesi bekleniyordu)
- [x] ★ Testler: `DISK=usb` süresi 900 sn; ölçüm sırasında bildirim sesi ya da masaüstünün ilk sayfası sızıntı sanılmıyor
- [x] ★ `mremap` yoktu: büyük bloğu büyüten `realloc` her seferinde kopyalıyordu _(2027-01-01: sayfalar kopyalanmadan taşınır; `MREMAP_FIXED` yok)_
- [ ] ★ `user_apps/linker.ld`: ilk değerli `__thread` değişkeni olmayan programda TLS bölümü eksik kalıyor; bugün `malloc.c` içinden gideriliyor
- [x] ★★★ Thread'li program bitince belleği, thread kayıtları toplanana dek (0,1 saniyeye kadar) askıda kalabiliyordu; hemen ardından açılan program
      64 MB'lık makinede yer bulamıyordu. Artık program toplanınca hemen döner ("threadtest": islem)
- [x] ★★ Kernel biten thread'lerin yığınlarını hiç geri vermiyordu (256 thread'den sonra 6 MB); artık en çok 32 boş yığın tutar

## 51. Kartta uzaktan deneme (2026-12-31)

- [x] ★★ Anahtarla telnet girişi (`tools/zx.py`, `make TELNET_KEY=dosya`): betikler parolasız komut çalıştırır, anahtar ağdan geçmez
- [x] ★★★ TCP, yanıt 0,4 saniye gelmeyince bağlantıyı kapatıyordu (yineleme süresinin alt sınırı uygulanmıyordu); H55'te telnet testin ortasında koptu.
      En kısa süre 200 ms, 8 yineleme (yaklaşık 100 sn) oldu; komşunun adresi artık gelen paketten de öğreniliyor.
      Kartta doğrulandı: 9 dakikalık `testall` telnet üzerinden kopmadan bitti
- [ ] ★★ H55'te USB bellekten okuma 641 KB/sn, yazma 276 KB/sn: çok yavaş, sebebi bulunmalı. 480x270 video bu yüzden de saniyede ancak 24 kare açılıyor.
      Aynı bellek Mint'te 16 MB/sn. Ölçüm ("usb-hiz"): 64 KB'lık okuma 20 ms, yani tam bir zaman dilimi sürüyor
- [ ] ★★★ Kernel, seri portu olmayan kartta da port var sayıyordu: boş port hep "veri geldi" der, konsol görevi hiç uyumaz, uyuyan herkes 20 ms
      bekler. USB yavaşlığının beklenen sebebi. Port artık açılışta sınanıyor ("seri" testi) _(kartta doğrulanacak)_
- [x] ★★★ H55'te ilk tam `testall` (2026-12-31, 561 sn): 1170 geçti, 2 kaldı. "disk-ortak" ve "usb-hata" geçti; koşudan önceki bellek Mint'te `fsck` ile
      sağlam çıktı (bir koşu; sonraki denemelerde de bakılacak)
- [ ] ★ Kalan iki hata aynı sınamadan: parola süresi ölçümüne araya giren görev karışıyordu; artık üç ölçümün en kısası alınıyor _(kartta doğrulanacak)_
- [ ] ★★ H55'te video takılıyor, sesi bozuluyordu: ses çalma anında diskten okunuyordu, aygıtta 150 ms'lik yedek var. Artık ayrı bir thread
      dosyanın sıradaki 1 MB'ını bellekte hazır tutuyor (`apps/video/onden.c`) _(kartta doğrulanacak)_
- [x] ★★ README yenilendi: yeni ekran görüntüleri (`docs/ekran/`), H55 sonuçları, artık geçersiz olan sınırlamalar çıkarıldı (2026-12-31)
- [x] Karta gidecek imaj QEMU'da kart gibi sınandı (USB'den açılış, seri portsuz, anahtarlı telnet): `testall` 1176 geçti, 0 kaldı

## 52. Linux programları (2027-01-01)

Amaç yalnızca Firefox'u açmak (`docs/FIREFOX_PLANI.md`). Yalnızca 64 bitte var; ZeruX programları ve 32 bit yapı değişmedi.

- [x] ★★★ Linux kapısı (`kernel/arch/x86_64/linux.c`): statik glibc programı açılır, `syscall` komutuyla girer. Programın ZeruX yetkisi yoktur, yalnızca
      `/linux` klasörünü görür, `int 0x80` ona kapalıdır. Olmayan çağrı `ENOSYS` alır ve günlüğe bir kez yazılır
- [x] ★★★ `fork` (yazınca kopyala), `vfork`, `execve`, `wait4`, `waitid`, `pipe2`, `fcntl`
- [x] ★★★ Sinyaller (`signal.c`): işleyici, maske, ayrı yığın, `SA_RESTART`, `SIGSEGV` yakalama, `sigtimedwait`, `sigsuspend`
- [x] ★★★ glibc thread'leri: `clone`, kilit, koşul değişkeni, TLS, `pthread_cancel`. 8 MB'lık yığınlar dokunulunca RAM harcar
- [x] ★★ Bekleme: `poll`, `ppoll`, `select`, `pselect6`, `epoll`, `eventfd`, `memfd_create`
- [x] ★ `poll` ve `epoll` beklemesi istenenden 10 ms'ye kadar erken bitebiliyordu; ZeruX programlarında da düzeldi
- [x] `linuxtest`: aynı program hem gerçek Linux'ta hem ZeruX'ta koşar, sonuçlar karşılaştırılır
- [x] ★★★ ext2 bölümü (`/linux`) _(2027-01-01: dal birleşti; dosya önbelleğine ve Linux çağrılarına bağlandı. `make LINUX_ROOT=klasor`, `make test-ext2`)_
- [x] ★★★ Yerel soketler ve açık dosya aktarma _(2027-01-01: dal birleşti, `linux_socket.c` ile Linux programlarına açıldı; iki işlem soketten
      geçen `memfd` ile aynı belleği kullanıyor)_
- [x] ★★ Linux programları için `/proc` ve `/dev` _(2027-01-01: dal birleşti ve kapıya bağlandı; `/proc/self/maps`, `/proc/self/fd`, `/dev/shm` çalışıyor)_
- [x] ★★★ Dinamik yükleyici (`PT_INTERP`): Kali'nin kendi `bash`, `dash`, `ls`, `cat` programları ve kitaplıkları çalıştı _(ext2 dalıyla birlikte, deneme
      klasöründe)_. Programın 4 MB'lık boy sınırı kalktı: dosya parça parça okunur
- [x] ★★ `getdents64`, `mkdir`, `rmdir`, `unlink`, `rename`, `chdir`, `fsync`. Linux programı `/linux` içinde yalnızca `home`, `tmp`, `run`, `var` klasörlerine yazar
- [x] ★★★ Dosya sayfa önbelleği: kitaplık bugün her açılışta baştan okunuyor, QEMU'da bir dinamik programın açılışı yaklaşık 3 saniye. Firefox'un 173 MB'lık
      `libxul.so` dosyası bu hâliyle belleğe sığmaz _(2027-01-01: `kernel/mm/filemap.c`. `mmap` okumaz, sayfa ilk dokunuşta 64 KB'lık parçayla gelir, aynı
      dosyayı eşleyen programlar aynı RAM'i kullanır. 128 MB RAM'de 200 MB'lık dosya 0,1 saniyede eşlendi; dinamik program 1,2-1,4 saniyede
      yanıt veriyor. Yalnızca ext2 bölümünde)_
- [x] ★★★ Dosya önbelleği kalıcı _(2027-01-01: program kapanınca sayfalar RAM'de kalır, `read()` ve program yükleme de oradan okur. `curl`'ün ikinci
      açılışı QEMU'da 9 sn'den 0,4 sn'ye indi. RAM azalınca en eskisi bırakılır)_
- [ ] ★★ Önbellekten kalan: RAM dolunca eşli duran sayfalar geri alınmıyor (64 MB'ta Python belleksiz kalıp kapanıyor). `MAP_SHARED` dosya eşlemesi yalnızca okunur
- [x] ★★ Yazma izni yola göre; ext2 birleşince sembolik bağla aşılamayacak biçimde dosyanın kendi iznine bağlanmalı _(2027-01-01: yol önce bağsız
      hâline çevrilir (`vfs_real`), sınır dosyanın gerçek yerine bakar; dosyanın sahip/izin alanlarına da uyulur)_
- [x] ★★ Dosya çağrıları: `symlink` `link` `lstat` `readlink` `chmod` `chown` `umask` `utimensat` `statx` `statfs` `truncate` `time` _(2027-01-01:
      `linuxtest` gerçek Linux'ta ve ZeruX'ta aynı sonucu verdi)_
- [ ] ★★ ext2'den kalan: yazma yavaş (QEMU'da 70 MB ~95 sn), journal yok (ani kesintiden sonra `e2fsck` gerekir), dosya en çok 2 GB,
      değiştirilebilir ortak dosya eşlemesi yok. H55'te denenmedi
- [x] ★ ZeruX'tan başlatılan Linux programına ZeruX'un `PATH`'i geçiyordu _(2027-01-01: `/disk` ve `/user` gösteren değişkenler ayıklanır, `PATH` ve `HOME` verilir)_
- [x] ★★ Dosya kilitleri: `F_SETLK` `F_SETLKW` `F_GETLK`, OFD kilitleri, `flock` _(2027-01-01: `filelock.c`; birbirini bekleyen işlemler ayırt edilmez)_
- [x] ★★ İlk gerçek programlar _(2027-01-01: Kali'nin `busybox` `bash` `perl` `tar` `gzip` `sqlite3` `curl` programları ve Python 3.14; `curl` ve Python gerçek
      bir siteden HTTPS ile sayfa aldı)_
- [x] ★★★ Xvfb (Linux'un ekran sunucusu) ZeruX'ta çalışıyor _(2027-01-01: dört X programının penceresi çizildi, günlükte önemli eksik çağrı kalmadı)_
- [x] ★★★ **Firefox ESR 153 ZeruX'ta çalışıyor** _(2027-01-01, QEMU'da 4 çekirdek, KVM yok: penceresiz ekran görüntüsü alındı, Xvfb içinde
      penceresi açıldı, yerel sayfa ve JavaScript tamam. H55'te, gerçek sitelerde, sesle ve videoyla denenmedi)_
- [x] ★★★ Firefox'u her seferinde başka yerde çökerten bellek bozulması _(2027-01-01: Linux kapısından gelen `munmap` ve `madvise`, harita kilidini işten
      sonra alıyordu (`syscall_native`, belirsiz argüman sırası). Diskten sayfa beklenirken liste kayıyor, yanlış dosya sayfası bağlanıyordu.
      `linuxtest` "dosya sayfasi beklenirken harita degisir" eski kodda düşer)_
- [x] ★★ Firefox için eklenenler: `SO_PASSCRED`, `fallocate` (RAM dosyası), GS tabanı (`arch_prctl`), `getpriority` ailesi, `sched_getparam`, `readahead`;
      çökme raporunda kitaplığın adı ve yeri _(2027-01-01)_
- [x] ★★★ `dosya/ad` biçimindeki yol, dosyanın içeriğini dizin diye okuyup bütün `/linux`'u "hasarlı" sayıyor ve yazmaya kapatıyordu; yetkisiz program da
      yapabilirdi _(2027-01-01: `walk` ve ext2 artık `ENOTDIR` döner; `linuxtest` ve `test_vfs` sınar)_
- [x] ★ İki boru `stat` ile aynı dosya görünüyordu (`diff <(a) <(b)` hep "aynı" derdi) _(2027-01-01)_
- [x] ★★★ Gerçek siteler: Firefox `https://example.com` ve Türkçe Vikipedi'yi açtı _(2027-01-01, QEMU, penceresiz görüntü)_
- [x] ★★★ Firefox ZeruX masaüstünde: dock'taki simgeyle kendi penceresinde açılır; adres yazma, bağlantıya tıklama, Türkçe harf, kaydırma, büyütme, tam ekran ve
      kapatma denendi _(2027-01-01, QEMU; `linuxekran PROGRAM` her X programını açar. Simge yalnızca Linux bölümünde Firefox varsa görünür)_
- [ ] ★★ Firefox'un kendi korumalı alanı (sandbox) kapalı: gereken seccomp ve ad alanları ZeruX'ta yok, Firefox bunu uyarı çubuğuyla söylüyor
- [x] ★★★ ext2 ve FAT32: bir çağrının bulduğu dosya kaydı, çağrı bitmeden başka dosyaya verilebiliyordu (çok dosya açıkken Firefox'ta `/linux` "hasarlı" sayıldı) _(2027-01-01:
      düzeltme yazıldı: `vfs_node_held`; `linuxtest` "cok acik dosya varken" sınar, tam test geçti: 64-bit 1157, 32-bit 1131, ağ 121, ext2 99 ve 92)_
- [x] `make test-ext2` linuxtest'i yazılabilir Linux bölümünde de koşar (`EXT2=linux`) _(2027-01-01; klasör, bağ, kilit ve çok dosya denemeleri `make test`te bölüm olmadığından atlanıyordu)_
- [x] Linux programlarının tarihi saat yongasının gerisinde kalmaz _(2027-01-01; test makinesinde bir dakikadan kısa sürede 3 saniye geri kalıyordu)_
- [x] Kaçan zamanlayıcı vuruşları telafi edilsin: kesmeler uzun süre kapalı kalınca açılıştan beri geçen süre (bekleme, zaman aşımı) yine geri kalır _(2027-01-01; her vuruşun anı PIT sayacından ve TSC'den bulunur, eksikler eklenir. Eski kod zorlama testinde 1183 ms'nin 399'unu sayıyordu; ilk sürüm TSC hızını ilk vuruşlardan tahmin ediyordu, saat bir açılışta 25 kat hızlı gitti; artık hız PIT'ten ölçülüyor. Yük altında 12/12, tam test geçti. H55'te 106 sn'de fark yarım saniyenin altında)_
- [ ] Linux programlarının saati H55'te 3 saat ileri: saat yongası yerel saati tutuyor, biz UTC sayıyoruz. ZeruX'un kendi saati yongayı olduğu gibi gösterdiğinden QEMU'da (UTC) 3 saat geri
      _(2027-01-01: `boot.cfg` `rtc_zone=180` yazıldı, H55'te saat doğru. Kalan: Ayarlar'dan seçim, ağdan saat (SNTP), QEMU'da ZeruX'un kendi saati)_
- [x] ★★★ İnternet yavaştı: H55 aynı hattan 0,76 MB/sn, Kali 3,9 MB/sn _(2027-01-01: TCP alış tamponu 8 KB'tı, hız = tampon / gecikme. Artık 256 KB (az RAM'de 64 KB) ve pencere ölçeği;
      SYN'de MSS bildiriliyor (yoktu, paketler 536 bayttı); RTL8168 alış kuyruğu 256, çekirdeğinki 512 paket. H55'te 0,76 -> 2,2 MB/sn, aynı anda Kali 3,7; Firefox açıkken ölçüldü, düşen paket yok)_
- [ ] ★★ Yükleme (gönderme) hızı: gönderme tamponu hâlâ 8 KB, parça 1024 bayt
- [ ] ★ TCP: SACK yok; kayıplı hatta (Wi-Fi) hız düşer
- [ ] ★★★ Linux programlarına gerçek terminal (pty): `bash` betikleri gerçek Linux'la aynı sonucu veriyor, ama etkileşimli kullanımda iş denetimi, ok tuşları ve
      Tab yok, yazılan satır iki kez görünüyor, Ctrl+C içindeki komutu değil `bash`'in kendisini kapatıyor
- [ ] ★★ İşlem başına işlemci süresi tutulmuyor: `getrusage` bu yüzden yok, `wait4` sıfır bildiriyor
- [ ] ★ Firefox'un isteyip onsuz sürdürdükleri: `inotify`, `timerfd`, netlink, SysV `shmget`, `ioprio_get`, `clone3`, `/proc/self/maps`'ta dosya adları
- [ ] ★★ Firefox kökü imajda hazır gelmiyor: deneme kökü Kali'nin paketlerinden elle kuruluyor (434 MB) ve Kali'nin yer imlerini taşıyor
- [ ] ★★★ Xvfb'nin ekranını masaüstünde gösteren küçük ZeruX programı: ekranı `/dev/shm`'deki dosyadan okur, fare ve klavyeyi X'e yollar
- [ ] ★★ Sabit adrese derlenmiş (PIE olmayan) Linux programı çalışmaz: `0x400000`'de çekirdeğin birebir haritası var. Kali'nin `python3`'ü böyledir, şimdilik
      `libpython` ile küçük bir başlatıcı kullanıldı. Firefox ve Xvfb PIE'dir
- [ ] ★ İzinden kalan: yol çözülürken aradaki klasörlerin `x` izni ve `/tmp`'nin yapışkan biti denetlenmez; yol çözüldükten sonra başka program
      aradaki klasörü bağla değiştirirse sınır aşılabilir (ikisi de `/linux` içinde kalır)
- [x] ★ Açık klasöre göre yollar (`openat(fd, ...)`, `fchdir`) ve `#!` betikleri _(2027-01-01: `linuxtest` gerçek Linux'ta ve ZeruX'ta aynı sonucu verdi)_
- [ ] ★ Listelenirken silinen klasörde girdi atlanabilir; açık klasörün adı değişirse ona göre yollar eskisini gösterir
- [x] ★★ TCP/UDP soket çağrılarının Linux karşılıkları _(2027-01-01: `linux_socket.c`; `sendmmsg`, `FIONREAD`, `MSG_PEEK`, beklemesiz bağlanma)_
- [ ] ★★ Soketlerden kalan: TCP'de tek yönlü `shutdown`, `SO_RCVTIMEO`, `recvmmsg`, IPv6 ve netlink yok (programa "yok" denir). Bütün sistemde 64 TCP/UDP
      soketi var, Firefox'a az gelebilir. Yerel soketin yolu `stat` ile görünmez
- [ ] ★ `/proc`'tan kalan: `cmdline` boş, `maps`'te dosya adı yok, işlemci süreleri ve yük 0
- [ ] ★ `memfd_create` mühürleri (`MFD_ALLOW_SEALING`), durdurma sinyalleri, ~~işlem grupları~~ _(2027-01-01)_
