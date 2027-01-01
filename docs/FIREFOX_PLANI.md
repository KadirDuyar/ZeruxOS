# ZeruX — Firefox planı

> Hedef: Firefox, ZeruX'te kendi kendine çalışsın ve YouTube açsın. Uzak masaüstü yok.
> Tarih: 2026-12-27. "Ölçüldü" yazan sayılar gerçek Firefox 136 (Ubuntu paketi, x86_64) çalıştırılarak alındı.
> "Ölçülmedi" yazan yerler tahmindir; ilgili aşamada ölçülmelidir.

---

## 1. Kararlar

1. **Firefox yeniden derlenmez. Hazır Linux x86_64 paketi çalıştırılır.** ZeruX, Linux'un sistem çağrısı
   arayüzünü sunan ikinci bir kapı açar. glibc, GTK ve Firefox değiştirilmeden kullanılır.
2. **ZeruX'in kendi ABI'si değişmez.** `int 0x80` ve `include/zerux/abi.h` aynı kalır. Linux programları 64 bitlik
   `syscall` komutuyla ayrı bir tabloya girer: `kernel/linux/`. Hangi tablonun kullanılacağını ELF yükleyici belirler.
3. **Linux kaynak kodu kopyalanmaz.** Arayüz man sayfalarından ve `strace` çıktısından yazılır (bölüm 0, Lisans).
4. **Ekran için hazır X sunucusu kullanılır:** Xvfb ekranını bir dosyaya yazar, küçük bir ZeruX programı onu pencerede gösterir.
5. **Pale Moon ara sınavdır, hedef Firefox'tur.** İkisi de aynı ortamı kullanır; ek bir çekirdek işi gerekmez.

### Neden derlemek yerine hazır paket?

| | Hazır Linux paketi | ZeruX için derlemek |
|---|---|---|
| Çekirdekte gereken | mmap, thread, futex, sinyal, soket... | aynıları |
| Ek iş | Linux çağrı tablosu, `/proc`'un küçük bir kısmı | C kütüphanesi, C++ ve **Rust** için ZeruX hedefi, Firefox yamaları |
| Yama boyu | 0 | Haiku'nun Firefox 162 yaması: 254 dosya, 12.700 eklenen satır |
| Yeni sürüm | paketi değiştir | yamayı her sürüme uyarla |
| Başka kazanç | Pale Moon ve başka Linux programları da çalışır | yalnızca Firefox |
| Bedeli | davranış Linux ile birebir aynı olmalı | daha "yerli" bir sonuç |

Yerli derleme sonraya kalabilir. Örnek: `haikuports/www-client/firefox`, `cairo-haiku` arka ucu (`widget/haiku`, 50 dosya).

### Tarayıcı seçimi

| Tarayıcı | Karar | Neden |
|---|---|---|
| **Firefox (güncel ESR)** | **asıl hedef** | YouTube, güvenlik yaması, hazır Linux paketi; küçültülmüş ayarlarla aşağıda ölçüldü |
| **Pale Moon** | **ilk sınav** | tek işlem; ama i3-540'ta AVX olmadığı için resmî paket çalışmaz, SSE2 yapısı gerekir |
| Ungoogled Chromium | sonra | çok işlemli, kum havuzuna bağlı; ortam hazır olunca denenir |
| Brave | hayır | Chromium'un üstüne ek katman; Chromium çalışmadan anlamı yok |
| K-Meleon | hayır | arayüzü Win32; Windows katmanı gerekir |

---

## 2. Firefox sistemden ne istiyor? (ölçüldü)

Deneme sayfası: Türkçe metin, JavaScript, Worker, `fetch`, canvas ve 640x360 VP9 video (20 sn).

| | Olağan ayar | Küçültülmüş ayar (bölüm 6) |
|---|---|---|
| İşlem | 10 | 5 |
| Thread | 216 | 138 |
| Gerçek bellek (PSS) | 526 MB | 428 MB |
| Ana işlemin ayırdığı sanal adres | 19 GB | 19 GB |
| Ana işlemde açık dosya | 108 | 91 |
| Ana işlemde bellek eşlemesi | 1847 | 1756 |
| Videoda düşen kare | 0 | 0 |

- **Tek çekirdekte de çalıştı** (0 düşen kare). Çok çekirdekli zamanlayıcı ön koşul değildir. Deneme makinesi i3-540'tan
  hızlıdır; gerçek kartta kare düşebilir.
- Firefox klasörü 269 MB, `libxul.so` tek başına 173 MB.
- Firefox tek işleme indirilemedi: en küçük ayarda bile ayrı içerik işlemleri kaldı. **İşlemler arası soket şarttır.**

### 2.1 ZeruX bugün nerede?

| İstenen | Bugün | Gereken |
|---|---|---|
| İşlemci kipi | 32 bit | x86_64 |
| Sanal adres | program başına 768 MB | 19 GB ayırabilmek (RAM harcamadan) |
| Kullanılan RAM | ilk 1 GB | 6 GB'ın tamamı |
| SSE | derlemede kapalı, kayıt `fnsave` | SSE2 + görev başına `FXSAVE` |
| Program boyu | en çok 4 MB, tamamı belleğe | `mmap` ile sayfa sayfa |
| Dinamik kitaplık | yok | `PT_INTERP`, `PT_TLS` |
| Thread | yok | işlem başına 80'e yakın |
| Açık dosya | program başına 16, sistemde 128 | program başına 1024, sistemde 8192 |
| Sinyal | yok | var |
| Yerel soket | yok | `AF_UNIX`, dosya tanıtıcısı aktarma |
| Disk | 32 MB FAT32 | en az 2 GB, bağlantı ve izin tutan dosya sistemi |

### 2.2 Zorunlu sistem çağrıları

77 çağrı. Bölüm 2.3'tekilerin hepsi aynı anda kapalıyken sayfa ve video çalıştı; geriye bunlar kaldı.

| Alan | Çağrılar |
|---|---|
| Bellek | `mmap` `munmap` `mprotect` `madvise` `brk` `memfd_create` |
| Thread ve işlem | `clone` `execve` `exit` `exit_group` `wait4` `futex` `set_tid_address` `arch_prctl` `gettid` `getpid` `sched_yield` `sched_getaffinity` |
| Sinyal | `rt_sigaction` `rt_sigprocmask` `rt_sigreturn` `sigaltstack` |
| Dosya | `openat` `read` `write` `writev` `pread64` `pwrite64` `lseek` `close` `fcntl` `ioctl` `ftruncate` `dup` `dup2` `pipe2` |
| Dosya bilgisi | `stat` `lstat` `fstat` `newfstatat` `statfs` `fstatfs` `access` `readlink` `getdents64` `getcwd` |
| Dosya yönetimi | `mkdir` `rmdir` `rename` `unlink` `symlink` `chmod` `fchown` |
| Soket | `socket` `socketpair` `connect` `bind` `sendmsg` `recvmsg` `sendto` `recvfrom` `getsockopt` `setsockopt` `getsockname` `getpeername` |
| Bekleme | `poll` `epoll_create` `epoll_ctl` `epoll_wait` |
| Kimlik ve sistem | `getuid` `geteuid` `getgid` `getegid` `getrandom` `uname` `prlimit64` `clock_gettime` |
| "Yok" denebilir | `inotify_init` |

Xvfb için ek: `listen` `accept` `getppid` `getpgrp` `fchmod` `link` `msync` `setuid` `setgid` `vfork`.

**Yanıltıcı olanlar:** `memfd_create` ve `madvise` kapatılınca sayfa açıldı ama **video oynamadı**. İkisi de zorunludur.

### 2.3 Başta `-ENOSYS` dönebilecekler (denendi)

> **ESR 153 ile düzeltildi (bölüm 9):** `epoll_create1`, `eventfd2` ve `fsync` artık bu listede değil, zorunludur.

`clone3` `rseq` `statx` `eventfd2` `epoll_create1` `inotify_init1` `inotify_add_watch` `prctl` `seccomp` `unshare` `capset`
`close_range` `set_robust_list` `getrusage` `sysinfo` `fsync` `fallocate` `fadvise64` `readahead` `mincore` `flock` `umask`
`shmget` `shmat` `shmctl` `setpriority` `getpriority` `sched_setscheduler` `sched_getscheduler` `sched_setaffinity`
`sched_getparam` `get_mempolicy` `quotactl` `tgkill` `getresuid` `getresgid`

`-ENOSYS` dönmek, başarı uydurmaktan iyidir: glibc ve Firefox eski yola geçer. Gerçek kullanımda önce `fsync` ve `flock`
eklenmeli (profil veritabanı bozulmasın).

### 2.4 Ayrıntıda takılınacak yerler

- **futex** en sık çağrı: 75 saniyede yaklaşık 180.000. `WAIT_BITSET`, `PRIVATE` ve `CLOCK_REALTIME` seçenekleri şart.
- **`mmap`:** `MAP_FIXED`, dosyadan özel eşleme ve `MAP_SHARED` yoğun; `MAP_NORESERVE` da kullanılıyor.
- **JavaScript derleyicisi** sayfa izinlerini `mprotect` ile yazılabilir ↔ çalıştırılabilir değiştirir. NX varken doğru çalışmalı.
- **Yerel soket:** `SOCK_SEQPACKET` (144 kez) ve `SOCK_STREAM`; açık dosya `SCM_RIGHTS` ile öbür işleme geçer.
- **`rename` var olan dosyanın üstüne yazmalı.** ZeruX bugün `-EEXIST` döndürüyor. Linux kapısı kendi davranışını izler.
- **`/proc`:** `self/exe`, `self/maps`, `self/fd`, `self/stat`, `self/statm`, `self/status`, `self/task/N/stat`, `cpuinfo`, `filesystems`, `self/mountinfo`.
- **`/dev`:** `null`, `urandom`, `shm/`.

---

## 3. Aşamalar

Her aşamanın bitiş ölçütü bir testtir. Test geçmeden sonrakine geçilmez.

### Aşama 0 — Zemin
- [ ] `boot2.asm` kernel sınırını yükselt (bugün 409.600 bayt); kernel'i LBA ile oku _(2026-12-28: sınır 1021 KB oldu; LBA ile okuma kaldı)_
- [ ] Kaynak sınırları (YAPILACAKLAR 42): kullanıcı başına program, açık dosya, bellek _(2026-12-28: program, açık dosya, soket sınırı var; bellek sınırı kaldı)_
- [x] Çalışan sürümü etiketle, 64 bit işini ayrı dalda yap _(`v0.2.0` etiketi var, 64 bit işi `surum-0.2` dalında)_
- **Bitti sayılır:** bugünkü bütün testler geçiyor, sınırı aşan program yalnızca kendisi hata alıyor

### Aşama 1 — 64 bit (YAPILACAKLAR 34)
- [x] Adres tutan `uint32_t` → `uintptr_t` (önce 32 bitte, davranış değişmeden) _(2026-12-28)_
- [x] `arch/x86` ve `arch/x86_64` ayrımı; uzun kip, 4 düzeyli sayfa tablosu, NX, 6 GB RAM _(2026-12-28; H55'te 2026-12-29 açıldı, 5879 MB)_
- [ ] Kernel yüksek adreste; kullanıcıya 47 bitlik alan _(2026-12-28: heap ve yığınlar üst yarıda, programlar 512 GB'ın üstünde; kernel kodu hâlâ altta)_
- [x] `syscall`/`sysret` girişi (`STAR`, `LSTAR`, `SFMASK`), görev başına FS tabanı _(FS tabanı 2026-12-29; `syscall` girişi 2027-01-01, yalnızca Linux programları için. ZeruX programları `int 0x80` kullanır)_
- [x] SSE açık, görev başına `FXSAVE`/`FXRSTOR`. i3-540'ta AVX yok, `XSAVE` gerekmez _(2026-12-28)_
- [x] ZeruX programları da 64 bit derlenir; ikinci bir 32 bit uyum katmanı yazılmaz _(2026-12-28)_
- **Bitti sayılır:** bütün testler 64 bitte geçiyor, 6 GB görünüyor, H55'te masaüstü açılıyor

### Aşama 2 — Bellek yöneticisi
- [ ] İşlem başına bölge listesi: aralık, izin, kaynak (boş / dosya / paylaşımlı) — _aralık ve izin 2026-12-29'da bitti, dosyadan özel eşleme de (içerik baştan okunarak); paylaşımlı kaynak ve dokundukça okuma kaldı_
- [x] Sayfa hatasında ayırma; `MAP_NORESERVE` ile büyük boş alan RAM harcamaz _(2026-12-29: 19 GB ayırmak 1 MB'tan az RAM harcıyor)_
- [ ] `mmap` `munmap` `mprotect` `madvise` `brk`; bölge bölme ve birleştirme — _boş bellek için ilk üçü ve `madvise` 2026-12-29'da bitti; `brk` Aşama 6'da_ _(2027-01-01: Linux kapısında `brk` de var; dosya önbelleği ayrı madde)_
- [x] Dosya sayfa önbelleği: `libxul.so` bir kez okunur, işlemler paylaşır _(2027-01-01: `filemap.c`, ext2 bölümünde; ayrıntı ve kalanı YAPILACAKLAR 52)_
- [ ] Yazınca kopyala; `memfd` ve `MAP_SHARED` _(2026-12-29: RAM dosyasında `memfd` ve `MAP_SHARED` var; yazınca kopyala ve disk dosyası kaldı)_ _(2027-01-01: yazınca kopyala yapıldı, `fork` ile; disk dosyası kaldı)_
- [ ] Bellek bitince suçlu programı kapatan kural (kernel ve masaüstü ayakta kalır)
- **Bitti sayılır:** 19 GB ayıran program 1 MB'tan az RAM kullanıyor; 100.000 rastgele `mmap/munmap/mprotect` sonrası sızıntı 0 _(ikisi de 2026-12-29'da sağlandı, `systest`)_

### Aşama 3 — Thread, futex, sinyal, zaman
- [x] Görev ve işlem ayrılır: thread'ler adres alanını, açık dosyaları ve sinyal tablosunu paylaşır _(2026-12-29: `process_t` ve `task_t`; sinyal tablosu sinyallerle gelecek)_
- [x] `clone`, `CLONE_SETTLS`, `CLONE_CHILD_CLEARTID`, `set_tid_address`; `fork` ve `vfork` _(2026-12-29: ilk üçünün işi ZeruX çağrısında var, Linux adı Aşama 6'da; `fork` yok)_ _(2027-01-01: hepsi var)_
- [ ] `futex` bekle/uyandır (bitset, süre sınırı, iki saat türü) _(2026-12-29: saat türü dışında hazır, süre 10 ms adımlı)_ _(2027-01-01: Linux kapısında iki saat türü de var; süre hâlâ 10 ms adımlı)_
- [x] Sinyaller: işleyici çerçevesi, `sigaltstack`, maske, `SIGSEGV`, `SIGCHLD`, `SIGPIPE` _(2027-01-01; durdurma sinyalleri yok)_
- [x] `setitimer`, `alarm`; işlem grupları ve oturumlar (`setpgid`, `setsid`, `kill(-grup)`) _(2027-01-01)_
- [ ] TSC tabanlı saat (bugün 10 ms); kısa beklemeler için uygun zamanlayıcı _(2026-12-29: saat yapıldı, `uptime_ns`; bekleme ve uyku hâlâ 10 ms adımlı)_
- [ ] VFS kilitleri (YAPILACAKLAR 39): paylaşılan açık dosyada konum ve kapanış
- **Bitti sayılır:** 200 thread aynı sayacı mutex ile 10 milyon kez doğru artırıyor; 1 saatte kilitlenme yok _(ilki 2026-12-29'da sağlandı, `threadtest`; 1 saatlik deneme yapılmadı)_

### Aşama 4 — Diskte Linux ortamı
- [x] **ext2 okuma/yazma** (ayrı bölüm, 2 GB+). FAT32'de bağlantı, izin ve büyük/küçük harf ayrımı yok _(2027-01-01; tek dosya en çok 2 GB)_
- [x] Linux programları bu bölümü `/` görür; ZeruX dosyaları görünmez _(2027-01-01)_
- [x] ~~`rename` üstüne yazma, `fsync`~~ _(2027-01-01)_, ~~`ftruncate`, `pread/pwrite`~~ _(2026-12-29)_, ~~`fcntl` kilitleri~~ _(2027-01-01)_
- [ ] İmaj aracı: Kali'de `debootstrap` ile küçük bir kök klasör → `mke2fs -d` ile bölüm
- [x] Program başına 1024 açık dosya _(2026-12-29; sistemde 2048, `system` dışındaki kullanıcı 1280)_
- **Bitti sayılır:** Kali'deki `e2fsck` hata bulmuyor; SQLite aç/yaz/kapat testi ve ani kapanma testi geçiyor

### Aşama 5 — Yerel soket ve yardımcı dosyalar
- [x] `AF_UNIX`: `STREAM`, `SEQPACKET`, `socketpair`, adlı soket, `SCM_RIGHTS` _(2027-01-01: Linux programlarına açıldı; ayrıntı YAPILACAKLAR 52)_
- [x] `epoll` ve `eventfd` (olay kanalındaki bekleme kuyruğu üzerine) _(2026-12-29; Linux adlarıyla 2027-01-01)_
- [x] Beklemeyen fd'ler: `fcntl` (`F_GETFL/SETFL/GETFD/SETFD/DUPFD`), `O_CLOEXEC`, `pipe2`, `accept4`, beklemeyen `connect`, `SO_ERROR` _(2026-12-29; kilitler ve diğer soket seçenekleri yok)_
- [x] Bölüm 2.4'teki `/proc` ve `/dev` dosyaları _(2027-01-01: Linux programlarına açıldı; ayrıntı YAPILACAKLAR 52)_
- [x] CSPRNG: `getrandom`, `/dev/urandom` (kesme zamanları + TSC; i3-540'ta `RDRAND` yok). **HTTPS bundan önce açılmaz**
- [ ] TCP hızı: pencere ölçekleme, hızlı yeniden gönderim, 256+ soket, bağlanırken beklememe
- **Bitti sayılır:** açık dosya öbür işleme geçiyor, gönderen ölünce sızıntı yok; 100 MB indirme özeti doğru

### Aşama 6 — Linux programları (küçükten büyüğe)
1. [x] Statik "merhaba" _(doğrudan `-static-pie` glibc ile geçildi)_
2. [x] Statik `busybox`: `ls`, `sh` _(2027-01-01)_
3. [x] Dinamik glibc programı (`ld-linux-x86-64.so.2`) _(2027-01-01)_
4. [x] Dinamik `bash`, `python3` (thread ve sinyal için iyi sınav) _(2027-01-01: Python `libpython` üzerinden)_
5. [x] `curl https://...` (DNS, TLS, sertifika) _(2027-01-01)_
- [x] `strace` benzeri kayıt: eksik çağrı loga bir kez yazılır _(2027-01-01: programın adı ve çağrının numarasıyla)_
- **Bitti sayılır:** Python'un `threading`, `mmap`, `socket`, `subprocess` testleri geçiyor

### Aşama 7 — Ekran
- [x] `Xvfb :1 -screen 0 1024x768x24 -fbdir /run/x`: ekran 3,1 MB'lık bir dosyadadır _(2027-01-01: ZeruX'ta açılıyor; `xclock` `xeyes` `xlogo` `xmessage`
      pencereleri çizildi. Klasör şimdilik `/dev/shm`: diskteki dosyanın yazılabilir ortak eşlemesi yok)_
- [x] `linuxekran.elf`: dosyayı eşler, değişen yerleri ZeruX penceresine kopyalar _(2027-01-01: dosya yerine ortak bellek; X sunucusu değişen satırları doğrudan oraya
      yazar, kernel'e yeni çağrı gerekmedi. Linux tarafı `xbridge.elf`: Xvfb'yi açar, pencere yöneticiliğini de yapar. Boyut değişimi ve tam ekran var. `make test-xbridge`)_
- [x] Klavye ve fare: X sunucusuna XTEST ile gönderilir; Türkçe Q düzeni _(2027-01-01: harf Unicode olarak gider, ZeruX'un klavye düzeni ne ise o yazılır)_
- [ ] Pano: ZeruX ↔ X
- [ ] Fare imlecinin biçimi (el, metin çubuğu): şimdilik hep ok
- [x] Firefox'lu kök klasörü tek komutla kurulur: `tools/firefox_kok.sh KLASOR` _(2027-01-01; kurulu paketlerden kopyalar, indirmez)_
- [ ] `/etc/resolv.conf` DHCP'den gelen DNS'i göstersin: şimdilik QEMU'nun adresi sabit, H55'te `DNS=` ile kurmak gerekir
- [ ] Yazı tipleri: DejaVu ve Noto kök klasöre konur
- **Bitti sayılır:** `xterm` ve bir GTK3 örneği kullanılabiliyor
- Sonra: Xvfb yerine küçük bir Wayland sunucusu; her Linux penceresi ayrı ZeruX penceresi olur

### Aşama 8 — Tarayıcı
1. [ ] Pale Moon SSE2 yapısı: yerel sayfa (tek işlemli, hata bulmak kolay) _(2027-01-01: denenmedi, doğrudan Firefox'a geçildi)_
2. [x] `firefox --headless --screenshot`: pencere olmadan _(2027-01-01: Firefox ESR 153 yerel sayfayı ağdan açtı, JavaScript çalıştı, görüntüyü kaydedip 0 ile çıktı; QEMU'da KVM'siz 42 saniye)_
3. [ ] Firefox penceresi, yerel deneme sayfası (metin, JavaScript, Worker, 360p video) _(2027-01-01: pencere Xvfb içinde açıldı; metin ve JavaScript tamam. Sayfadan Worker ve 360p video denenmedi)_
4. [ ] HTTPS siteleri: Wikipedia, GitHub _(2027-01-01: Wikipedia açıldı, penceresiz; GitHub denenmedi)_
5. [ ] YouTube, önce sessiz ve 360p
- **Bitti sayılır:** 30 dakika YouTube; çökme yok, bellek sürekli büyümüyor

### Aşama 9 — Ses
- [x] **Önce ALC662'den ses gelmeli** (YAPILACAKLAR 45) _(H55'te 2026-12-29 ses duyuldu)_
- [ ] PulseAudio + `module-pipe-sink` → ZeruX PCM aygıtı; ek sürücü yazılmaz (ölçülmedi)
- [x] ★★★ Onun yerine daha kısa yol: Linux tarafına `/dev/dsp` (OSS) → var olan `pcm_open()`; köke ALSA'nın hazır `oss` eklentisi ve `asound.conf`. PulseAudio gerekmez
      _(2027-01-01, H55: YouTube açıldı, video oynadı, ses yok: `OpenCubeb() failed to init cubeb`, çünkü Linux programlarına ses aygıtı sunulmuyor)_
      _(2027-01-01: yazıldı; QEMU'da Firefox'un Web Audio sesi kayda geçti. 44100 Hz'i ALSA bu tampona uyduramıyordu, hızı ZeruX çeviriyor. Yavaş sanal makinede kesintili. H55'te YouTube HD video ve ses birlikte çalıştı)_
- [x] Video kalitesi: YouTube düşük çözünürlük seçti. AV1 kapatıldı (i3-540'ta çözmesi pahalı, VP9 kalır). Kaliteyi elle yükseltince görüntü H55'te düzeldi, takılma internet hızındandı (YAPILACAKLAR); yeni sürümle H55'te HD video oynadı (2027-01-01)
- [ ] ★★★ H55'te Firefox açıkken sistemde takılmalar var (2027-01-01, kullanıcı gördü; nerede olduğu ölçülmedi: çizim, çekirdek kilidi, fare)
- **Bitti sayılır:** görüntü ve ses arasında 10 dakikada fark edilir kayma yok

### Aşama 10 — Hız ve güvenlik
- [x] Çok çekirdekli zamanlayıcı (YAPILACAKLAR 10.2) _(2026-12-29: programlar bütün çekirdeklerde, kernel ilk çekirdekte)_
- [ ] 480p ölçümü. i3-540'ta H.264 VP9'dan hafif olabilir; `media.webm.enabled=false` ile denenir
- [ ] Firefox'un kum havuzu bölüm 6'da kapalıdır. Kapalı kaldıkça tarayıcı ayrı bir kullanıcıyla çalışır, yalnızca kendi
      profilini ve `downloads` klasörünü görür, ZeruX'in hiçbir `ZX_CAP_*` yetkisini almaz
- [ ] Sonra `seccomp` ve kum havuzu açılır. O güne dek banka ve önemli hesap girişi yapılmaz

---

## 4. Sıra ve bağımlılık

```
0 zemin → 1 64 bit → 2 bellek → 3 thread/futex/sinyal → 5 yerel soket → 6 Linux programları → 7 ekran → 8 tarayıcı
                         └────→ 4 ext2 kök ───────────────────↑                              9 ses ─┘   └→ 10 hız
```

En büyük üç iş: **1, 2 ve 3**. Bunlar yalnızca Firefox için değildir; YAPILACAKLAR'da zaten var olan maddelerdir.

---

## 5. Riskler

| Risk | Önlem |
|---|---|
| Futex veya sinyalde ince yarış hatası; Firefox ara sıra donar | Aşama 3'te saatlerce süren test; QEMU'da ve Kali'de aynı program karşılaştırılır |
| Linux davranışından küçük sapma | Aynı program Kali'de `strace`, ZeruX'te çağrı kaydı; iki çıktı `diff` ile karşılaştırılır |
| i3-540 video için yavaş | 360p hedeflenir; Aşama 8'de ölçülür, sonra çok çekirdek |
| Yeni Firefox yeni çağrı ister | Tek bir ESR sürümü sabitlenir; yükseltmeden önce Kali'de `strace` ile bakılır |
| Kernel karmaşıklığı artar | Linux kapısı `kernel/linux/` içinde ayrı durur; `boot.cfg: linux=0` ile kapanır |

---

## 6. Ölçümde kullanılan küçültülmüş ayarlar (`user.js`)

```js
user_pref("gfx.webrender.software", true);
user_pref("layers.acceleration.disabled", true);
user_pref("layers.gpu-process.enabled", false);
user_pref("webgl.disabled", true);
user_pref("fission.autostart", false);
user_pref("dom.ipc.processCount", 1);
user_pref("dom.ipc.processPrelaunch.enabled", false);
user_pref("network.process.enabled", false);
user_pref("extensions.webextensions.remote", false);
user_pref("security.sandbox.content.level", 0);   // yalnızca deneme için
```

`media.rdd-process.enabled` ve `media.utility-process.enabled` **kapatılmamalı**: ikisi birden kapalıyken video oynamadı.

## 7. Ölçümün sınırları

- Sayfa yereldi; YouTube ve HTTPS denenmedi. Gerçek sitelerde bellek daha yüksek olur, ek çağrılar çıkabilir.
- Ses denenmedi. Pale Moon ölçülmedi.
- Firefox 136 ölçüldü; kullanılacak güncel ESR ile liste yeniden çıkarılmalı.
- "Zorunlu" listesi bu denemenin sonucudur, her çağrı tek tek sınanmadı.

---

## 8. Kodla karşılaştırma (2026-12-28)

Bölüm 1–7 olduğu gibi bırakıldı; bu bölüm onları ZeruX'un kodunda denetler. Firefox ölçümleri burada yinelenmedi, yalnızca
ZeruX hakkındaki sözler ve eksik kalan işler incelendi. Kod yazılmadı.

### 8.1 Doğru çıkanlar

| Planın sözü | Kod |
|---|---|
| 32 bit, ilk 1 GB RAM, programa yaklaşık 768 MB | `VMM_RAM_LIMIT` 0x40000000, `VMM_USER_BASE` 0x50000000, `USER_HEAP_LIMIT` |
| Program başına 1024, sistemde 2048 açık dosya | `TASK_MAX_FDS`, `VFS_MAX_FDS` |
| Program en çok 4 MB, tamamı belleğe okunur | `ELF_MAX_FILE_SIZE`, `elf_load_image` |
| SSE yok, x87 durumu `fnsave` ile saklanır | `Makefile`, `fpu.c` |
| `rename` var olanın üstüne yazmaz | `fat32.c`: `-ZX_EEXIST` |
| Kernel sınırı 409.600 bayt ve CHS ile okunur | `boot2.asm`; bugün 379.488 bayt, 30 KB kaldı |

Karar da yerinde: hazır paketi çalıştırmak, Firefox'u ZeruX için derlemekten daha az iştir. Aşama 1, 2 ve 3 zaten YAPILACAKLAR'daydı.

### 8.2 Planda olmayanlar

**Aşama 1'e eklenecekler**

- [x] ★★★ **Kernel yükleyicisi.** Kernel önce 0x10000 adresine okunuyor ve 0x90000'daki yığının altında bitmek zorunda; yani sınır sayıyı
      büyüterek ancak 512 KB'ye çıkar. 64 bit kod daha büyüktür. Parça parça okuyup her parçayı 1 MB'ın üstüne taşımak gerekir _(2026-12-28: sınır 1021 KB; H55'te 2026-12-29 açıldı)_
- [x] ★★★ **Sürücüler için alt bellek.** Bugün fiziksel ve sanal adres aynı ve sayfaların hepsi 1 GB'ın altında. 6 GB açılınca EHCI, UHCI, HDA
      gibi sürücülerin DMA tamponu 4 GB'ın üstüne düşebilir ve disk ya da USB sessizce bozulur. `pmm`'e "4 GB altından ver" seçeneği ve testi _(2026-12-28: `pmm_alloc_dma`)_
- [x] ★★★ **ZeruX ABI'si 64 bitte aynı kalamaz** (karar 2'nin düzeltmesi). `struct zx_msg` (`buf`, `addr`), `zx_win_surface.pixels` ve
      `zx_grab.pixels` adresi `uint32_t` tutar; argv dizisi de 4 baytlık adreslerdir. Ya bu alanlar 64 bite büyür ya da ZeruX programları ilk 4 GB'ta kalır.
      Öneri: alanlar şimdiden adres türüyle yazılsın; 32 bitte boyu değişmez, 64 bitte kendiliğinden büyür _(2026-12-28: alanlar `uintptr_t`)_
- [x] ★★ **`cc` derleyicisi** 32 bit makine kodu üretir. 32 bit programlar kalkarsa `gen.c` 64 bite çevrilir, kullanıcının eski `.elf` dosyaları açılmaz _(2026-12-29: `-m32` ve `-m64`)_
- [ ] ★★ **İki mimari mi, tek mimari mi?** YAPILACAKLAR 34 "ikisi birden" diyor, bu plan "yalnızca 64 bit". Öneri: 64 bit bütün testlerden
      geçene kadar ikisi, sonra 32 bit kernel bırakılsın

**Aşama 2 ve 3'e eklenecekler**

- [ ] ★★★ **Bellek yetmezse ne olur, baştan yazılmalı:** ayrılan ama kullanılmayan bellek sayılmaz; gerçek sayfa kalmayınca hangi programın
      kapanacağı, kernel için ayrılan pay ve takas alanı olmadığı belli olmalı
      _(2026-12-28: bugünkü kural daha sıkı: ayrılan ama dokunulmayan bellek de sayılır, RAM'i aşan istek baştan reddedilir. Yalnızca yığın
      sayılmaz. Firefox'un `PROT_NONE` ayırmaları sayılmamalı; gevşetme gerekip gerekmediği o zaman ölçülür)_
- [x] ★★★ **Büyüyen kullanıcı yığını.** Bugün 32 KB ve sabit; Linux programları 8 MB bekler _(2026-12-28: 8 MB'a kadar dokundukça gelir, iki mimaride)_
- [x] ★★ **Sayfa tablosu değişince öteki çekirdekler.** _(2026-12-29: tablo değişince o belleği kullanan thread'ler geri çağrılır)_ Bugün görevler yalnızca ilk çekirdekte çalışıyor, sorun yok. Aşama 10'da thread'ler
      dağıtılınca `munmap` ve `mprotect` öteki çekirdeklerin TLB'sini de temizlemeli; bellek kodu buna göre tasarlanmalı
- [x] ★★ **Program sonlandırma.** Thread'ler gelince bir işlem ölürken 80 thread'in hepsi çekirdekten güvenle çıkmalı _(2026-12-29: tek çekirdekte; çok çekirdekte de)_

**Aşama 4'e eklenecekler**

- [ ] ★★★ **Linux bölümü nerede duracak?** ZeruX sistem diski dışındaki disklere hiç yazmaz ve bu kural kalmalı. Seçenek A: USB bellekte ikinci
      bölüm (kolay ve güvenli, daha yavaş). Seçenek B: SSD'de yalnızca bu iş için ayrılmış, kullanıcının seçtiği bölüm. Önce A
- [ ] ★★★ **Okuma hızı.** H55'in SATA'sı bugün IDE kipinde ve sürücü PIO kullanıyor: `libxul.so` (173 MB) işlemciyi meşgul ederek okunur.
      AHCI kipi ya da IDE için DMA gerekir; önce `lsblk` ile ölçüm
- [ ] ★★ ext2'de ani kapanma koruması yok. SQLite testi yalnızca `fsync` doğruysa anlamlıdır

**Aşama 5 ve 6'ya eklenecekler**

- [x] ★★★ _(2027-01-01; `AT_BASE` dinamik yükleyiciyle gelecek)_ **`auxv`.** glibc açılışta yığında `AT_PHDR`, `AT_BASE`, `AT_ENTRY`, `AT_PAGESZ`, `AT_RANDOM`, `AT_SECURE` ister; ZeruX yalnızca argc, argv, envp kurar.
      Eksikse ilk dinamik program açılmaz. `uname` da glibc'nin kabul edeceği bir sürüm döndürmeli
- [ ] ★★ **Saat çok sık sorulur.** vDSO olmadan her `clock_gettime` bir sistem çağrısıdır; önce böyle, yavaşsa vDSO _(2027-01-01: görüldü; Firefox izlenen çağrılarının çoğu `clock_gettime`. vDSO hızlandırma adayı)_
- [ ] ★★★ **Linux programının yetkisi.** ZeruX'ta izin program yoluna bağlı. Linux programları için: hiçbir `ZX_CAP_*` yok, ayrı kullanıcı, yalnızca
      Linux bölümü ve `downloads`, ağ izni ayrı. Bu, bölüm 39 ve 42'deki ağ ve belge izinleriyle aynı iştir; Aşama 8'den önce bitmeli
- [x] ★★ _(2026-12-29)_ Rastgele sayı: `net_random()` ağ numaraları içindir, anahtar üretmeye uygun değildir

**Aşama 7'ye eklenecek**

- [x] ★★ _(2027-01-01)_ Xvfb klavye düzeni için `xkbcomp` programını kabukla başlatır: kök klasörde `/bin/sh` ve `xkb` verileri bulunmalı, `fork`/`exec` yolu çalışmalı

### 8.3 Deneme ortamı (bu gece bakıldı)

| | Durum | Sonuç |
|---|---|---|
| KVM | Kali'de `/dev/kvm` yok | QEMU her komutu yazılımla çevirir. Firefox açılır ama hız ölçümü yapılamaz; saatlik testler çok uzar |
| Disk | 3,0 GB boş | 2 GB'lık Linux bölümü ve kopyaları sığmaz |
| RAM | 3,9 GB | 6 GB'lık makine denenebilir (ayrılmadan), ama Firefox ile birlikte dar |
| `strace`, `debootstrap` | kurulu değil | Aşama 4 ve 6'dan önce kurulmalı (izin sorulacak) |
| `firefox-esr`, `Xvfb`, `mke2fs`, `e2fsck`, `busybox`, 64 bit gcc | var | yeterli |

- [ ] ★★ Aşama 4'ten önce: VMware'de iç içe sanallaştırma açılabiliyor mu (KVM), Kali diski büyütülebiliyor mu?
- Hız ve video ölçümü yalnızca gerçek H55'te geçerlidir.

### 8.4 Düzeltilen sıra

Firefox'a kadar her durak kendi başına işe yarar; iş yarıda kalsa da ZeruX daha iyi olur.

| Durak | İçerik | Kendi kazancı |
|---|---|---|
| **A** | H55 denemesi (SATA, kapatma, ses), kernel yükleyicisi, kaynak sınırları | sağlam zemin; tek program sistemi kilitleyemez |
| **B** | 32 bitte adres türlerinin temizliği (yaklaşık 330 yer), ABI alanları | davranış değişmez, hata riski düşük |
| **C** | 64 bit kernel ve programlar, DMA için alt bellek, NX, SSE | 6 GB RAM, veri alanından kod çalışmaz |
| **D** | bellek yöneticisi, thread, futex, sinyal, saat | ZeruX programları da kullanır |
| **E** | ext2, yerel soket, CSPRNG, program izinleri | büyük dosya, HTTPS |
| **F** | Linux kapısı: statik → busybox → glibc → bash → Python → curl | yüzlerce hazır araç |
| **G** | Xvfb penceresi, xterm, Pale Moon, `firefox --headless` | ilk grafik Linux programı |
| **H** | Firefox penceresi, HTTPS, YouTube, ses, çok çekirdek | hedef |

C bitmeden Linux kapısına başlanmaz. İlk gerçek sınav F'deki dinamik glibc programıdır: o çalışırsa yolun yönü doğrulanmış olur.

### 8.5 Denetlenmeyenler

- 77 zorunlu çağrı, bellek ve thread sayıları önceki ölçümden alındı; burada yinelenmedi. ESR sürümüyle yeniden ölçülmeli. _(yapıldı: bölüm 9)_
- "Yüzde şu kadarı hazır" gibi bir oran yazılmadı: çağrı sayısı işin büyüklüğünü göstermez.

---

## 9. ESR 153 ile yeniden ölçüm (2026-12-28)

Kali'deki `firefox-esr` 153.8.0, geçici profil ve Xvfb ile izlendi. Araç: `tools/linux/trace.c` (`ptrace` ile yazıldı) ve `firefox.py`.
Deneme sayfası: Türkçe metin, Worker, WebAssembly, `localStorage`, IndexedDB, WebM video ve ses.
Bir çağrının gerekip gerekmediği, o çağrıya `-ENOSYS` döndürülüp sayfa yeniden açılarak denendi.

### 9.1 Sonuç

- Küçük ayarda **139 ayrı çağrı** kullanıldı. **63 çağrı birlikte kapatılınca** (61'i kullanılanlardan) bütün sayfa testleri yine geçti: 3/3 deneme.
- O çalışmada geriye **79 çağrı** kaldı; ZeruX'un Linux kapısının ilk hedefi budur. Tek tek kapatılmadılar, içlerinde gereksiz olanlar bulunabilir.
- ZeruX'ta bunların yaklaşık üçte birinin **benzeri** var (dosya, soket, `poll`, zaman). Hiçbiri Linux düzeninde değildir; numara, yapı ve hata kodu çevrilmelidir.

| Alan | Gerekli 79 çağrı (parantezde bir çalışmadaki sayı) | ZeruX'ta |
|---|---|---|
| Bellek | `mmap` (3346) `munmap` `mprotect` (5148) `madvise` (971) `brk` `memfd_create` (133) | yalnız `sbrk` |
| Thread | `futex` (113.517) `clone` (168) `exit` `gettid` `set_tid_address` `arch_prctl` `sched_yield` (7067) `sched_getaffinity` | `yield` |
| İşlem | `execve` `exit_group` `wait4` `getpid` `prlimit64` | var, sınır sorgusu yok |
| Sinyal | `rt_sigaction` `rt_sigprocmask` `rt_sigreturn` `sigaltstack` | yok |
| Dosya | `openat` `read` `write` `writev` `pread64` `pwrite64` `lseek` `close` `fcntl` `ioctl` `ftruncate` `dup` `dup2` `pipe2` `fsync` (299) | `writev`, `pread`, `pwrite`, `fcntl`, `ftruncate`, `fsync` yok |
| Dosya bilgisi | `newfstatat` `fstat` `statfs` `fstatfs` `access` `faccessat` `readlink` `getdents64` `getcwd` | `stat`, `fstat`, `readdir`, `getcwd` |
| Dosya yönetimi | `mkdir` `rmdir` `rename` `unlink` `symlink` `chmod` | `symlink`, `chmod` yok |
| Soket | `socket` `socketpair` `connect` `bind` `sendmsg` (7119) `recvmsg` (30.894) `sendto` `recvfrom` `getsockopt` `setsockopt` `getsockname` `getpeername` | yalnız TCP ve UDP; yerel soket yok |
| Bekleme | `poll` (24.804) `ppoll` `epoll_create1` `epoll_ctl` `epoll_wait` (7751) `eventfd2` `inotify_init` | `poll` |
| Kimlik, sistem | `getuid` `geteuid` `getgid` `getegid` `getrandom` (884) `uname` `clock_gettime` | kısmen |

`chdir` kullanıldı ama kapatılarak denenmedi.

### 9.2 Eski listeye göre değişenler

| Çağrı | Yeni bilgi |
|---|---|
| `epoll_create1` | **Zorunlu.** Kapalıyken Firefox açılışta çöküyor (Rust `async-io`); eski `epoll_create` hiç kullanılmadı |
| `fsync` | **Zorunlu.** Kapalıyken sayfa açılıyor ama `localStorage` ve IndexedDB çalışmıyor |
| `eventfd2` | Kapalıyken ses başlamadı (1 deneme) |
| `ppoll` | Kapalıyken GLib "poll failed" diyor, ses ve video testleri bitmedi |
| `stat` `lstat` `fchown` `epoll_create` | Bu sürümde hiç görülmedi; eski programlar için sonra eklenir |
| `semget` `semtimedop` `semctl` `shm*` | Yalnız ALSA'nın karıştırıcısı istiyor. Sade ses çıkışı seçilince gerekmedi |
| `mount` `pivot_root` `chroot` `unshare` `seccomp` | Korumalı alan (`bwrap`) içindir; kapalıyken sayfa çalıştı |

Yalnız `epoll_pwait` kapatıldığında 4 denemenin 3'ünde video testi süresinde bitmedi, ama öbür çağrılarla birlikte kapatıldığında 4/4 geçti. Nedeni bulunmadı.

### 9.3 Parametrelerden çıkan istekler

- [x] ★★★ **`fork` şart.** İşlemlerin çoğu `execve` olmadan, `forkserver` içinden `clone` ile çoğalıyor. ZeruX'ta yalnızca `spawn` var; _(2027-01-01: `fork` ve `forkserver` Firefox'ta çalışıyor)_
      yazılınca kopyalanan bellek (copy-on-write) gerekir (Aşama 2 ve 3)
- [ ] ★★★ **futex:** `WAIT`, `WAKE`, `WAIT_BITSET` ve `CLOCK_REALTIME`. 12 çağrı `PRIVATE` değildi: işlemler arası da çalışmalı
- [ ] ★★★ **Zaman aşımı kesin olmalı:** 27.056 futex beklemesi `ETIMEDOUT` ile bitti
- [ ] ★★★ **`mmap`:** sabit adrese dosya eşleme, `MAP_SHARED`, 16 GB'lık boş ayırma (`PROT_NONE`). 9 istek hem yazılır hem çalıştırılırdı (`prot=7`)
- [x] ★★★ **`mprotect`:** yazılır ↔ çalıştırılır geçişi 2368'er kez _(2026-12-29)_
- [x] ★★ **`madvise`:** `DONTNEED`, `FREE`, `NOHUGEPAGE`, `DONTDUMP`, `WILLNEED`, `GUARD_INSTALL` (102, yeni glibc'nin thread yığını koruması) _(2026-12-29; `GUARD_INSTALL` `-EINVAL` döner, glibc o zaman `mprotect` kullanır)_
- [x] ★★★ **Yerel soket:** `STREAM` ve `SEQPACKET`; `SCM_RIGHTS` 87 kez. X11 bağlantısı `@/tmp/.X11-unix/X…` soyut adresinden _(2027-01-01: Linux programlarına açıldı; ayrıntı YAPILACAKLAR 52)_
- [ ] ★★ **`memfd_create`:** mühür (`F_ADD_SEALS`) isteniyor _(2026-12-29: `memfd_create` ve `MAP_SHARED` var, mühür yok)_
- [x] ★★ **Dosya kilidi:** `F_SETLK` 281 kez (SQLite) _(2027-01-01)_
- [x] ★★ **epoll:** kenar tetikleme (`EPOLLET`) ve `EPOLLONESHOT` _(2026-12-29)_
- [ ] ★★ **Netlink soketi** 44 kez açıldı (ağ kartı listesi). Kapatılarak denenmedi
- [ ] ★★ **Saat:** yalnız 7 `clock_gettime` görüldü, çünkü Linux saati vDSO ile çağrısız verir. ZeruX'ta vDSO olmazsa gerçek sayı çok yüksek olur

### 9.4 Hazırlanacak ortam

- **`/proc`:** `self/exe` `self/maps` `self/fd` `self/mountinfo` `self/stat` `self/statm` `self/status` `self/cmdline` `self/cgroup` `self/smaps`
  `self/task/N/stat` `cpuinfo` `meminfo` `filesystems` `pressure/memory`
- **`/dev`:** `null` `urandom` `shm/`. **`/sys`:** PCI aygıtlarının `class`, `vendor`, `device` dosyaları, işlemci bilgisi
- **`/etc`:** `ld.so.cache` `nsswitch.conf` `hosts` `host.conf` `resolv.conf` `passwd` `localtime` `os-release` `fonts/`
- **Dosyalar:** Firefox klasörü 293 MB. Açılan 189 kitaplığın toplamı 591 MB (Firefox'unkiler dahil); 200 MB'ı ekran kartı içindir
  (`libLLVM` 151 MB, `libgallium` 51 MB). ZeruX'ta 3B hızlandırma olmayacağı için bunlarsız açılış denenmeli
- **Bulunmasa da olan:** `nscd`, PulseAudio. D-Bus sistem soketine bağlandı, yokluğu denenmedi

### 9.5 Bellek ve thread

| | Olağan | Küçük ayar |
|---|---|---|
| İşlem (yardımcılar dahil) | 12 | 7 |
| Thread | 207 | 129 |
| Gerçek bellek (PSS) | 560 MB | 560 MB |
| Ana işlemde açık dosya | 143 | 127 |

Tek anlık ölçümdür ve bölüm 2 ile aynı sayfa değildir; iki tablo doğrudan karşılaştırılmamalı.

### 9.6 Yazım sırası

1. Statik program: `write` `exit_group` `brk` `mmap` `arch_prctl` `uname`
2. Dinamik glibc: dosyadan `mmap`, `mprotect`, `openat` `pread64` `newfstatat`, `getrandom`, `prlimit64`, `/proc/self/exe`
3. Thread: `clone` `futex` `set_tid_address` `madvise`, sinyaller
4. İşlem: `fork`, `execve`, `wait4`, `pipe2`
5. Olay ve soket: `epoll_*` `eventfd2` `ppoll` `socketpair` `sendmsg`/`recvmsg` ve `SCM_RIGHTS`, `memfd_create`
6. Firefox: geriye kalanlar, `/proc`, `/sys`, `fsync` ve dosya kilidi

Her adımda aynı program Kali'de `trace` ile, ZeruX'ta kernel kaydıyla izlenir; iki liste karşılaştırılır. Bu işlerin hepsi 64 bit kernelden sonra başlar.

### 9.7 Ölçümün sınırları

- Sayfa yereldi; HTTPS, YouTube, klavye ve fare denenmedi
- Tekli kapatmaların çoğu bir kez denendi. Sonuç "bu sayfa için yeter" demektir, "her site için yeter" değil
- Debian paketi ölçüldü; Mozilla'nın kendi paketi farklı kitaplıklar isteyebilir
