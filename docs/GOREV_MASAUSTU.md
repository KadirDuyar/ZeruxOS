# Görev: ZeruX masaüstü ortamı

> Bu görev, bu klasöre bağlanan ikinci YZ içindir. Tarih: 2026-12-27.
> Aynı anda başka bir YZ (bundan sonra **kernel oturumu**) bellek ve disk sürücüleri üzerinde çalışıyor.
> Başlamadan önce bölüm 2 ve 3'ü okuyun.
>
> **Güncelleme (2026-12-27):** ikinci YZ'nin kotası doldu; bu işi artık kernel oturumu tek başına yürütüyor, bölüm 3'teki
> sahiplik ayrımı kalktı. Durum: Adım 1, 2 ve 4 yazıldı (Kali'de çalıştırılmadı), Adım 3 kısmen var, 5–9 bekliyor.
> Çok dosyalı uygulamalar `user_apps/apps/<ad>/` altına konur. Ayrıntı: `YAPILACAKLAR.md` 5.1 ve 14.1.

## 1. Amaç

**Kernel içinde hiçbir kullanıcı uygulaması kalmayacak.** Görevin asıl bitiş ölçütü budur.

Dosya gezgini, terminal, görev yöneticisi, güvenlik duvarı arayüzü, Aurora tarayıcı, masaüstü
simgeleri ve görev çubuğu bugün kernel'in içinde derleniyor. Hepsi ayrı birer ELF programı olacak;
masaüstü kernel yeniden derlenmeden değiştirilebilecek.

```
        ZeruX Desktop Shell  (duvar kağıdı, simgeler, görev çubuğu, başlat menüsü)
       /         |          \            \
Dosya Yön.   Ayarlar    Pencere Yön.   Arayüz kütüphanesi (UI Toolkit)
       \         |          /            /
              ZeruX GUI / Kernel API  (syscall'lar)
```

| Parça | Sorumluluğu |
|---|---|
| Desktop Shell | Duvar kağıdı, masaüstü simgeleri, görev çubuğu, başlat menüsü, saat |
| Dosya yöneticisi | Klasör gezme, aç, kopyala, taşı, yeniden adlandır, sil, özellikler |
| Ayarlar | Tema, duvar kağıdı, kısayollar, varsayılan uygulamalar |
| Pencere yöneticisi | Taşıma, boyutlandırma, küçültme, odak, sıra |
| Arayüz kütüphanesi | Düğme, metin kutusu, simge, menü, başlık çubuğu, tema |
| GUI/Kernel API | Pencere yüzeyi, fare/klavye olayları, ekran çıktısı |

Görünüm: koyu lacivert zemin, camgöbeği/mavi vurgular, ince neon çizgiler, siber güvenlik teması,
merkezde CyberHan duvar kağıdı. İlk sürümde Windows Registry taklit edilmeyecek; ayarlar dosyada durur.

## 2. Proje kuralları

1. **Kullanıcı Türkçe konuşuyor.** Yanıtlar, yorumlar ve test metinleri Türkçe.
2. **Commit ve push yapmayın**, kullanıcı açıkça istemedikçe. Bütün değişiklikler şu an commit edilmemiş durumda;
   `git checkout`, `git reset`, `git stash`, `git clean` çalıştırmayın: diğer oturumun işini siler.
3. **Bu bilgisayarda gcc, nasm ve QEMU yok.** Kullanıcı Kali'de derliyor. Derleyici indirmeyin
   (kullanıcı reddetti). Tür denetimi Python `libclang` ile yapılabilir. Çalıştırılmayan kod için "çalışıyor" demeyin.
4. **Yazılan her kodu sınayan başka bir kod olur** ve `[PASS]/[FAIL] grup: açıklama` yazar (bölüm 7).
5. **`docs/YAPILACAKLAR.md` silinmez, yalnızca üstüne eklenir.** Biten iş `[ ]` → `[x]` olur, notlar eklenir.
6. **ABI'ye yalnızca ekleme yapılır:** `include/zerux/abi.h` içindeki numara ve struct'lar değişmez. Bkz. [ABI.md](ABI.md).
7. **Sağlamlık önce gelir.** Kernel panic vermemeli. Kullanıcıdan gelen her işaretçi `vmm_user_range_ok`
   (syscall.c'de `user_readable` / `user_writable`) ile, her boyut taşmaya karşı denetlenir.
8. **Linux/GPL kodu kopyalanmaz.** Ölü kod bırakılmaz: taşınan uygulamanın kernel'deki hâli aynı adımda silinir.
9. **Uzaktan yönetim yalnızca telnet'tir.** Masaüstü ağa açılmaz (VNC, web masaüstü yok).
10. **Hedef makine:** Foxconn H55MXV-LE + Core i3-540. PS/2 klavye/fare, USB HID (UHCI) QEMU içindir.
11. Dosya adları FAT32'de **8.3 ve büyük harf** (`EXPLORER.ELF`, `THEME.CFG`). `kernel.bin` en fazla 409600 bayt.

## 3. Dosya sahipliği

İki oturum aynı klasörde çalışıyor; aynı dosyayı aynı anda düzenlemek değişiklik kaybettirir.

| Bu görev | Kernel oturumu (dokunmayın) |
|---|---|
| `kernel/gui/*` | `kernel/mm/*`, `kernel/include/{pmm,vmm,kheap}.h` |
| `kernel/drivers/{gfx2d,surface,framebuffer,vbe,vbe_terminal,dirty_rect,png,inflate,bmp}.c` ve başlıkları | `kernel/drivers/{ata,pci}.c`, yeni AHCI ve blok katmanı |
| `kernel/drivers/{keyboard,mouse,usb_hid_mouse}.c` | `bootloader/*`, `kernel/linker.ld` |
| `kernel/fs/fat32.c` içinde yalnızca yeniden adlandırma | `kernel/fs/fat32.c` içindeki disk okuma/yazma kısmı |
| `kernel/include/theme.h`, `apps/aurora/*`, `assets/*` | `kernel/net/*`, `kernel/arch/*` (syscall.c hariç) |
| `user_apps/api/gui/*`, yeni arayüz kütüphanesi ve yeni GUI programları | `user_apps/linker.ld`, `user_apps/libc/malloc.c` |

**Ortak dosyalar** (`include/zerux/abi.h`, `kernel/arch/syscall.c`, `kernel/kernel.c`, `Makefile`,
`user_apps/Makefile`, `tools/mkfat32.py`, `kernel/tests/selftest.c`, `user_apps/bin/systest.c`,
`docs/*`, `README.md`):

- Düzenlemeden hemen önce yeniden okuyun; bütün dosyayı yazmayın, küçük ve yerinde değişiklik yapın.
- Kernel testlerini `kernel/tests/selftest_gui.c`, program testlerini `user_apps/bin/guitest.c` gibi
  yeni dosyalara yazın; ortak dosyaya yalnızca çağrıyı ekleyin.
- Syscall numaraları: **50–57 bu görevin**, 58–63 kernel oturumunun. Tablo 64 girdilidir.

`kernel/mm/vmm.c` için tek istisna: paylaşılan pencere yüzeyi (Adım 1) oradaki serbest bırakma koduna
küçük bir ek ister. Bu eki yapabilirsiniz, dosyanın geri kalanına dokunmayın.

## 4. Bugünkü durum

**Bellek düzeni (yeni, `kernel/include/vmm.h`):** RAM birebir harita 0–1 GB, kernel heap'i `0x40000000` (32 MB),
kullanıcı alanı `0x50000000–0x80000000`, üstü aygıt belleği. Program yığını 32 KB; işlem başına 16 fd.

| Dosya | Satır | Ne yapıyor | Hedefi |
|---|---:|---|---|
| `kernel/gui/browser_app.c` + `apps/aurora/*` | ~2360 | Tarayıcı, HTML motoru, HTTP istemcisi | `AURORA.ELF`; HTTP için hazır `libznet` |
| `kernel/gui/firewall_app.c` | 587 | Kural listesi ve ekleme | `FIREWALL.ELF` |
| `kernel/gui/terminal_app.c` | 392 | Kernel kabuğunu ve ELF'leri çalıştırır | `TERMINAL.ELF` |
| `kernel/gui/desktop_ui.c` | 318 | Simgeler, üst çubuk, saat, kapat | `DESKTOP.ELF` |
| `kernel/gui/taskmgr_app.c` | 307 | Görev listesi, sonlandırma | `TASKMGR.ELF` |
| `kernel/gui/explorer_app.c` | 209 | Basit klasör listesi | `EXPLORER.ELF` |
| `kernel/drivers/{png,inflate,bmp}.c` | 637 | Resim çözücüler | Kullanıcı alanı kütüphanesi |
| `kernel/gui/window.c`, `compositor.c` | 595 | Pencere modeli, hasar bölgeli çizim | Şimdilik kernel'de (Adım 9) |

Bilinmesi gerekenler:

- `desktop_thread` (`kernel/kernel.c`) 20 ms'de bir `wm_update` + `compositor_compose` + `vbe_refresh_screen` çağırır.
  Kilit yoktur: pencere yüzeyine ve tablosuna masaüstü thread'i dışından dokunmak yarış yaratır.
- `SYS_GUI` (29) yalnızca pencere açar; çizim ve mesaj yoktur. `user_apps/api/gui/zx_gui.c` büyük ölçüde boştur.
  29'un var olan davranışını değiştirmeyin; yeni çağrıları 50'den başlatın.
- Var: taşıma, büyütme, kapatma, odak, simgede çift tık, zaten açık uygulamayı öne getirme.
  Yok: küçültme, kenardan boyutlandırma, sağ tık olayı, sürükleme olayı, fare tekerleği, klavye tuş kodları
  (yalnızca karakter; oklar VT100 dizisi olarak gelir). Sağ düğme durumu `mouse_right_btn`'dedir.
- **Dosya yeniden adlandırma yok:** ne syscall ne de FAT32 desteği var. Kopyalama read/write ile yapılabilir.
- Durum kaynakları: `/live/tasks`, `/live/meminfo`, `/live/netstats`. Kernel komutları `/live/ctl`'ye yazılarak
  çalıştırılır (ör. `firewall list`); güvenlik duvarı ve görev yöneticisi bunu kullanabilir.
- `user_apps/bin/telnetd.c` içinde kullanıcı alanında çalışan bir komut yorumlayıcısı var; terminal için örnektir.
- Yazı tipi 8x16'dır, `ç ğ ı ö ş ü` yoktur.
- Kernel'de uygulama çağıran diğer yerler: `aurora` komutu (`kernel/commands/cmd_net.c`, `kernel/shell/shell_dispatch.c`),
  `kernel/tests/selftest.c` (`gui`, `png`, `grafik`, `html` grupları) ve Makefile nesne listesi.

## 5. Adımlar

Her adım tek başına derlenir ve testleri geçer. Bir adım bitmeden sonrakine geçmeyin.

### Adım 0 — İnceleme
`compositor.c`, `window.c`, `gfx2d.c`, `surface.c`, `desktop_ui.c`, olay akışı ve odak mantığını okuyun.
Pencere/olay ABI'sini kısa bir metinle [ABI.md](ABI.md)'ye taslak olarak ekleyin.
**Çıkış:** hangi parçanın kullanılacağı, hangisinin değişeceği yazılı.

### Adım 1 — GUI API'si (her şeyin ön koşulu)
- Çağrılar: pencere oluştur / yok et, yüzeyi programa haritala, "şu bölge değişti" bildir, olay al (bekleyerek
  ve zaman aşımıyla), başlık/boyut değiştir. Az sayıda çağrı ve tek bir olay yapısı yeter.
- Olaylar: tuş (karakter + kod + Ctrl/Shift), fare bas/bırak/hareket (sol/sağ), boyut değişti, odak, kapatma isteği.
- Yüzey, sayfa hizalı çerçevelerden oluşur ve hem kernel hem program görür. **Dikkat:** `vmm_free_dir` ve
  `user_pages_unmap` USER bitli her çerçeveyi serbest bırakır; paylaşılan çerçeve iki kez serbest kalır. Sayfa
  tablosu girdisinde yazılıma ayrılmış bir bit (`0x200`) ile işaretleyip oralarda atlayın.
- Program ölünce (çökse de) pencereleri kapanır, belleği geri gelir. Olay kuyruğu dolarsa eski fare hareketleri
  atılır; kernel beklemez.
- Yalnızca kabuğun kullanacağı yetenekler: masaüstü katmanı (en altta), çubuk katmanı (en üstte), pencere listesi,
  pencereyi öne getir/küçült.

**Çıkış:** küçük bir ELF pencere açıp çiziyor, tık ve tuş alıyor; öldürülünce iz kalmıyor.

### Adım 2 — Arayüz kütüphanesi `libzui.a`
`user_apps/libzui/{zui,widget,button,menu,titlebar,theme,text,image}.c`. Tek bir tema kaynağı: renk, köşe yarıçapı,
boşluk, yazı. Durumlar: odaklı, odaksız, üzerine gelinmiş, basılı, devre dışı. PNG/BMP/inflate buraya taşınır.
Türkçe harfler yazı tipine eklenir. Başlangıç renkleri `kernel/include/theme.h`'dedir.
**Çıkış:** örnek program bütün denetimleri gösteriyor; bütün pencereler aynı görsel dili kullanıyor.

### Adım 3 — Pencere yönetimi
Taşıma, kenardan/köşeden boyutlandırma, büyütme, küçültme, geri yükleme, kapatma, odak, sıra. En küçük boyut sınırı
olsun; pencere tamamen ekran dışına çıkamasın.
**Çıkış:** aynı anda en az iki uygulama sorunsuz kullanılıyor.

### Adım 4 — Küçük uygulamalar: `TASKMGR.ELF`, `FIREWALL.ELF`, `TERMINAL.ELF`
API'yi sınamak için önce bunlar. Her biri taşınınca kernel'deki dosyası, başlığı, Makefile satırı ve çağrısı silinir.
Terminal kapanınca içindeki program sonlandırılır (plan, bölüm 12).

### Adım 5 — Dosya yöneticisi: `EXPLORER.ELF`
- Geri, ileri, üst klasör, yenile; adres çubuğu; liste ve simge görünümü; kaydırma ve klavye.
- Sol panel: Hızlı Erişim, Ana Dizin, Belgeler, İndirilenler, sürücüler.
- Sağ tık menüsü nesneye göre değişir. Dosyada: aç, yeniden adlandır, kopyala, taşı, sil, özellikler.
  Boş alanda: yenile, yeni klasör, yapıştır, görünüm.
- Silme onay ister. Dosya türü simgesi ve özellikler penceresi (ad, tür, boyut, yol).
- Gereken `rename` syscall'ı ve FAT32 desteği bu görevdedir.

**Çıkış:** gerçek dosya sistemi üzerinde kopyala, taşı, yeniden adlandır ve sil çalışıyor.

### Adım 6 — Masaüstü kabuğu: `DESKTOP.ELF`
- CyberHan duvar kağıdı merkezde; simge, klasör ve dosyalar okunaklı aralıklarla.
- Sağ tık: yenile, yeni klasör, görüntü ayarları, kişiselleştir.
- Görev çubuğu: açık uygulamalar, başlat menüsü, saat, ağ durumu; tıklayınca küçült/geri getir.
- Kabuk çökerse `INIT.ELF` yeniden başlatır (`SERVICES.CFG`), diğer pencereler açık kalır.

### Adım 7 — Ayarlar: `SETTINGS.ELF`
Tema, duvar kağıdı, kısayollar. Dosyalar: `/disk/fat0/CFG/{DESKTOP,THEME,SHORTCUT}.CFG`. Eksik ya da bozuk dosyada
varsayılanlar kullanılır. (`/system/...` ve `/home/kullanici/.config` düzeni, `/cfg` ve kullanıcı hesapları gelince.)
**Çıkış:** tema ve duvar kağıdı seçimi yeniden başlatmadan sonra korunuyor.

### Adım 8 — Aurora: `AURORA.ELF`
En büyük parça, en sona. `apps/aurora/http_client.c` yerine `libznet` (`user_apps/include/{net,http}.h`) kullanılır.
Bitince kernel'deki `dns.c`'yi yalnızca `ping` kullanıyor olacak; onu kernel oturumuna bildirin, silmeyin.

### Adım 9 — Pencere yöneticisi ve compositor (önce kullanıcıya sorun)
Bunlar uygulama değil, sistem parçasıdır ve ilk sekiz adımda kernel'de kalır. Şemadaki son hâl için onların da
kullanıcı alanına çıkması gerekir. Adım 8 bitince maliyetini yazıp kullanıcının kararını alın.

## 6. Görsel kurallar

- Koyu ve düşük kontrastlı yüzeyler, ince ve düşük yoğunluklu mavi kenarlıklar, belirgin camgöbeği seçim rengi.
- Bütün pencerelerde aynı köşe yarıçapı, yazı tipi, boşluk, başlık çubuğu ve renk değişkenleri.
- Kısa animasyonlar; klavye odağı ve yazı kontrastı görünür.
- Şimdilik yok: bulanık cam, sürekli hareket eden arka plan, ağır gölge. Yazılımsal çizimde yavaşlatır.
- Duvar kağıdı önizlemesi, son kullanılan dosyalar ve pencere geçişleri temel davranış bittikten sonra.

## 7. Testler ve bitiş ölçütü

Kullanıcının Kali'de çalıştıracağı komutlar: `make clean`, `make test`, `make test-net`, `make run`.
Sonuç `=== SONUC: X/Y ===` satırıyla gelir; `tools/test_report.py` okur.

En az şunlar sınanır: geçersiz işaretçi ve boyutla her yeni syscall; pencere aç/kapat 40 kez, bellek sızıntısı yok;
penceresi açıkken öldürülen program; dolu olay kuyruğu; bozuk PNG/BMP yalnızca o programı etkiler;
yeniden adlandırma, taşıma ve kopyalama (içerik karşılaştırmalı); bozuk `.CFG` dosyası.

Görev şunların hepsi doğruyken biter:

- [ ] `kernel/gui/` içinde yalnızca pencere yöneticisi ve compositor var (`*_app.c` ve `desktop_ui.c` yok).
- [ ] Kernel nesne listesinde `aurora_*`, `png`, `inflate`, `bmp` yok; açılış logosu ham piksel ya da kütüphanesiz bir yolla çiziliyor.
- [ ] Kernel kaynaklarında uygulama adı, simge ya da menü metni geçmiyor.
- [ ] Bir masaüstü uygulaması, kernel yeniden derlenmeden değiştirilip çalıştırılabiliyor.
- [ ] Bütün uygulamalar çökse de shell, ağ ve telnet çalışıyor.
- [ ] `make test` ve `make test-net` kullanıcının makinesinde geçti.

Her adımın sonunda `docs/YAPILACAKLAR.md` bölüm 5 ve 17'yi işaretleyin, kullanıcıya neyin denendiğini ve
neyin denenmediğini kısaca yazın.
