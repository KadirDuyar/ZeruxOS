# ZeruX Kernel ↔ Userland ABI (Aşama 1)

Tek kaynak: [`include/zerux/abi.h`](../include/zerux/abi.h). Kernel bu dosyayı `-Iinclude` ile,
kullanıcı programları `-I../include` ile kullanır. Numara, bayrak veya struct eklemek/değiştirmek
için **yalnızca** bu dosya düzenlenir.

## Kurallar

1. **Userspace'i bozma.** Var olan bir syscall numarasının anlamı değişmez; yeni çağrılar sona eklenir.
   Struct düzenleri değişmez — gerekirse yeni struct + yeni syscall.
2. **Çağrı kuralı (Linux i386 ile aynı):** `int 0x80`, `EAX` = numara, `EBX/ECX/EDX` = argümanlar,
   dönüş `EAX`.
3. **Hatalar:** kernel `-errno` döndürür (değerler Linux ile aynı). libc bunu `errno`'ya yazar ve `-1` döndürür.
4. **Tek dosya modeli:** dosya, dizin, pipe, soket ve konsol hep **fd** (0..15) ile kullanılır.
   ZXAPI handle'ları (`0x1000+`) yalnızca pencere/mutex gibi dosya olmayan nesneler içindir;
   `CloseHandle(fd)` verilirse kernel bunu `close(fd)` olarak işler.

## İşlem modeli

| Konu | Davranış |
|---|---|
| Başlangıç yığını | `[esp]=argc`, `[esp+4]=argv`, `[esp+8]=envp` (ikisi de NULL ile biter). crt0 `environ = envp` yapar ve `main(argc, argv, envp)` çağırır. |
| Yükleme adresi | `0x50000000` (`user_apps/linker.ld`); program ve heap'i `0x78000000`'a kadar büyüyebilir (640 MB). |
| User stack | En çok 8 MB, `0x7F700000..0x7FF00000`; ilk 32 KB baştan ayrılır, altı dokundukça gelir. Onun altı map'lenmemiş koruma alanı (taşma = program biter). 64 bitte aynı düzen `0x80C0000000`'ın hemen altındadır. |
| `spawn` / `spawnve` | posix_spawn benzeri: yeni işlem, ebeveyn devam eder. **fd'ler (referans sayılarak), cwd ve verilen envp miras alınır.** `envp == NULL` → ebeveynin başlangıç ortamı. |
| `execve` | Çağıran işlemin görüntüsünü değiştirir; pid, ebeveyn, fd'ler ve cwd korunur. Hata durumunda eski görüntü dokunulmadan kalır. |
| Çıkış | `exit` anında tüm fd'ler kapanır (pipe yazarı bitince okuyucu EOF alır); zombi `waitpid` ile toplanır. |
| Ortam değişkenleri | Tamamen libc'de (`environ`, `getenv`, `setenv`, `unsetenv`). Kernel yalnızca spawn/exec'te envp'yi taşır. Kernel'in kendi başlattığı işlemler sistem ortamını (`kenv`: PATH, HOME, TMPDIR, USER, TERM, OS) alır. Tek kullanıcı `system`: `HOME=/disk/fat0/users/system`, masaüstü `$HOME/desktop`. |
| Yollar | Göreli yollar işlemin cwd'sine göre çözülür; `.`, `..` ve `//` normalize edilir. |
| PATH araması | Kernel'de **yok** (Linux'taki gibi). `spawnvp`/`execvp` libc'de `$PATH`'i tarar; `<ad>.elf` de denenir. |

## Syscall tablosu

| No | Ad | Argümanlar | Dönüş |
|---:|---|---|---|
| 1 | write | fd, buf, len | bayt |
| 2 | getpid | – | pid |
| 3 | yield | – | 0 |
| 4 | sleep | ms | 0 |
| 5 | exit | status | dönmez |
| 6 | spawn | path, argv | pid (ortam miras) |
| 7 | waitpid | pid | çıkış kodu / -1 |
| 8 | open | path, flags | fd |
| 9 | read | fd, buf, len | bayt, 0 = EOF |
| 10 | close | fd | 0 / `-EIO` (son yazılanlar diske geçmedi) |
| 11 | readdir | fd, index, `struct zx_dirent*` | 1 / 0 (son) |
| 12 | pipe | `int fds[2]` | 0 |
| 13 | sbrk | increment | eski brk |
| 14–18 | socket, bind, listen, accept, connect | | |
| 19 | creat (eski) | path | 0 — yeni kod `open(O_CREAT)` kullanmalı |
| 20 | close_handle | handle | ZXAPI |
| 21–32 | ZXAPI (bellek, thread, sync, ipc, gui, zaman, bilgi) | | başarı ≥ 0, hata `-ZX_ERROR_*` (aşağıya bakın) |
| 33 | spawnve | path, argv, envp | pid |
| 34 | execve | path, argv, envp | başarıda dönmez |
| 35 | stat | path, `struct zx_stat*` | 0 |
| 36 | fstat | fd, `struct zx_stat*` | 0 |
| 37 | lseek | fd, offset, whence | yeni ofset (pipe/konsol: ESPIPE) |
| 38 | dup | fd | yeni fd |
| 39 | dup2 | oldfd, newfd | newfd |
| 40 | chdir | path | 0 |
| 41 | getcwd | buf, size | uzunluk (ERANGE) |
| 42 | mkdir | path | 0 |
| 43 | unlink | path | 0 (dizin: EISDIR) |
| 44 | rmdir | path | 0 (dolu: ENOTEMPTY) |
| 45 | getppid | – | ppid |
| 46 | poll | `struct zx_pollfd*`, nfds (≤16), timeout_ms | hazır fd sayısı (0 = zaman aşımı) |
| 47 | wait | pid (-1 = herhangi), `int *status`, options (`ZX_WNOHANG`) | toplanan pid / 0 (WNOHANG) / -ECHILD |
| 48 | sendto | fd, `const struct zx_msg*` | bayt (yalnızca UDP; adres 0 ise `connect` adresi) |
| 49 | recvfrom | fd, `struct zx_msg*` (`ZX_MSG_DONTWAIT`) | bayt; gönderenin adresi yapıya yazılır |

UDP soketi en çok 16 okunmamış paket tutar, fazlası düşer. Bir paket en çok 1472 bayttır
(`EMSGSIZE`); tampona sığmayan kısmı atılır.

## Kernel'in dosya olarak sunduğu arayüzler

Servisler (telnetd gibi) kernel iç yapısına bağlanmaz; her şey dosya üzerinden gelir
(Plan 9'daki "her şey dosyadır + ctl dosyası" fikri):

| Yol | Erişim | İçerik |
|---|---|---|
| `/live/tasks`, `/live/meminfo`, `/live/version`, `/live/cpus`, `/live/disks` | oku | görevler, bellek, sürüm, işlemciler (üzerindeki program ve bugüne dek verilen program sayısı; algılayıcı varsa sıcaklık), SATA diskler ve bölümleri |
| `/live/usb` | oku | takılı USB aygıtları, satır başına sekmeyle ayrılmış: tür (`storage` `keyboard` `mouse` `hub` `sound` `camera` `printer` `modem` `wireless` `input` `device`), sürücü (yoksa `-`), hız, üretici:ürün, takılı olduğu yer, adı (aygıt bildirmiyorsa boş) |
| `/live/dmesg` | oku | kernel log halkası (DEBUG dahil) |
| `/live/klog` | oku | aynı log, izlemek için: konum açılıştan beri yazılan bayttır, sona gelince 0 döner ve yeni satırlarla sürer; halkadan silinmiş baytlar `\0` okunur |
| `/live/netstats` | oku | IP, maske, ağ geçidi, DNS, MAC, kablo/adres durumu, sayaçlar (JSON) |
| `/live/sound` | oku / yaz | ses kartının durumu, adı, çıkışları, genel düzey, ses çalan programlar `"a.elf, b.elf"` (JSON). Yazma: `volume 0-100` ya da `mute 0` / `mute 1`; `ZX_CAP_SOUND` yoksa `-EACCES` |
| `/live/events` | oku | son 64 kernel olayı, satır satır metin (aşağıda) |
| `/live/pcap` | oku | son yakalanan paketler, libpcap biçimi |
| `/live/ctl` | yaz, sonra oku | bir kernel konsol komutu çalıştırır (`firewall list`, `netstat`…); çıktıyı yalnızca komutu yazan işlem okur. Komut başına yetki aranır: aşağıdaki tablo; yoksa yazma `-EACCES` |

## Kernel olayları

Her olay bir satırdır: `<sıra> <ms> <konu> <olay> [ayrıntı]`. Örnek: `17 5230 disk mount /disk/usb0`

| Konu | Olaylar | Ne zaman |
|---|---|---|
| `disk` | `mount`, `umount` + yol | anında; yalnızca `/disk` altı |
| `disk` | `lost` + yol; `unreadable` + disk | çıkarılmadan çekildi (ardından `umount` gelir); takılan belleğin dosya sistemi tanınmadı |
| `usb` | `attach`, `detach`, `no-driver` + tür ve ad; `failed` | aygıt takıldı / çıktı / sürücüsü yok; aygıt yanıt vermedi |
| `proc` | `crash` + ad ve pid | anında |
| `net` | `link-up`, `link-down` + kart; `address` + IP | en geç 1 sn sonra |
| `mem` | `low`, `ok` + `free-mb N` | en geç 1 sn sonra; boş bellek %5'in altına inince, %10'u geçince |
| `watchdog` | `stuck AD`, `ok AD` | kernel servisi 10 sn yanıt vermedi / düzeldi |
| `cpu` | `hot N`, `ok N` | işlemci sınıra 10 dereceden çok yaklaştı / soğudu (Intel algılayıcısı) |
| `event` | `lost N` | dinleyici 64 olaydan fazla geride kaldı |
| `app` | programın yazdığı metin | fd'ye yazınca; `ZX_CAP_CONTROL` ister |

`/live/events` geçmişi verir ve beklemez. `ZX_SYS_EVENT_OPEN` yeni olayları dinler: `read()` bekler (tampon en az 128 bayt), `poll()` ile de
dinlenir. En çok 16 dinleyici olur. Terminalden: `events`, `events history`.

## Program yetkileri

Her kullanıcı işleminin yetki maskesini kernel belirler: **programın kendi izni & başlatanın yetkisi**.
`system` dışındaki oturumlarda (yönetici dahil) `ZX_CAP_USERS`, `NETWORK`, `CONTROL`, `SECRETS`, `SYSFILES` ve `MONITOR` girişte bırakılır; o oturumda
başlayan hiçbir programda bulunmazlar.
İzinler `kernel/security/security.c` içindeki tablodadır ve yalnızca `/disk/fat0/bin` içindeki dosyalar için
geçerlidir. `execve` maskeyi yeniden hesaplar ama asla büyütmez; yetki ekleyen bir çağrı yoktur.

**SUID:** tek istisna `bin/sudo.elf`dir. `system` dışındaki bir kullanıcı başlatınca maskesi başlatanla sınırlanmaz ve `ZX_SEC_LOGIN` ile system
olabilir. Yöneticinin parolasını kendisi sorar, ortamı sıfırlar, fazla fd'leri kapatır, yalnızca `bin` içinden çalıştırır.

| Yetki | Neyi açar | Kimde var |
|---|---|---|
| `ZX_CAP_CONTROL` | `/live/ctl`: her kernel komutu; `/wire/serial0` | init, login, service, terminal, telnetd, desktop (aşağıda "hepsi") |
| `ZX_CAP_NETWORK` | `/live/ctl`: `firewall`, `dhcp`, `service`; `cfg/net.cfg` ve `cfg/uzak.cfg` yazma | + firewall, netpanel, settings, config |
| `ZX_CAP_PROCESS` | başkasının programını sonlandırma | + taskmgr |
| `ZX_CAP_SECRETS` | `cfg/login.cfg` (eski sürümün düz parolası; artık kullanılmaz) | + cat (yalnızca terminal ya da telnetten) |
| `ZX_CAP_SYSFILES` | `/disk/fat0/bin` ve `cfg` içine yazma | hepsi |
| `ZX_CAP_MONITOR` | `/wire/kbd`, `/live/pcap` | hepsi |
| `ZX_CAP_UI_SYSTEM` | görev çubuğu ve masaüstü katmanı; başkasının penceresini öne getirme, küçültme, büyütme, kapanmasını isteme; `/live/ctl`: `reboot`, `shutdown` | hepsi |
| `ZX_CAP_FILES` | dosyalara yazma, başka programların veri klasörü (kullanıcının girebildiği yerlerde) | + ftpd, explorer, editor, settings, config, abitest, cat, ls, cp, wget, ftp |
| `ZX_CAP_SOUND` | `/live/sound` içine yazma: genel ses düzeyi; `cfg/sound.cfg` yazma | + soundpanel, settings, config |
| `ZX_CAP_ACCOUNT` | parola dosyaları (`ZX_CAP_USERS` ile birlikte); `/live/ctl`: yalnızca bilgi veren komutlar (`meminfo`, `ifconfig`, `ping`…) | + settings, config, ftpd, cat |
| `ZX_CAP_USERS` | `/live/ctl`: `paniclang`; system: başkasının dosyaları, hesapları ve programları, ortak disk alanlarına yazma, `ZX_SEC_LOGIN` | + ftpd, explorer, editor, taskmgr, settings, config, abitest, cat, ls, cp, wget, ftp |

Listede olmayan programın (Aurora, httpd, wget, gezgin...) hiçbir yetkisi yoktur; izinsiz istek `-EPERM` alır ve
loga `audit` etiketiyle yazılır (saniyede en çok 10 satır). `boot.cfg` içinde `security=log` reddetmeden yalnızca yazar.

**Programın kendi klasörü:** `/disk/fat0/data/<ad>/` yalnızca o programındır; yetki gerekmez, okumak bile başkasına
kapalıdır (`stat`, `chdir` ve oradan program çalıştırmak dahil). `ZX_SEC_DATA_DIR` / `sec_data_dir()` yolunu verir ve klasörü
oluşturur. `ZX_CAP_FILES` olmayan program diskin geri kalanını okur ama yazamaz. Kimlik dosya yoluna bağlıdır. `system` dışındaki
kullanıcıda klasör `/disk/fat0/users/<kullanıcı>/data/<ad>/` olur.

**Kullanıcı:** her işlem başlatanın kullanıcısını taşır (`ZX_SEC_USER`; `/live/tasks` satırının sonunda `User:`). Kernel'in kuralları:

| Yer | Kim |
|---|---|
| `users/<ad>/` | okuma, yazma, çalıştırma: yalnızca sahibi (ve `sudo`) |
| `cfg/parola/<ad>` | yalnızca system; hesabın kendisi `sudo --parola` ile değiştirir |
| `cfg/` | okuma: `users` `theme` `sound` `net` `uzak` `giris` `hostname`.cfg herkese açık, ötekiler system; yazma: system |
| `var/`, `/live/dmesg`, `/live/klog` | yalnızca system |
| USB bellekler | `ZX_CAP_FILES` olan herkes; program çalıştırılamaz |
| diskin geri kalanı | okuma: herkes; yazma: system |
| 1024 altı portlar, 2121, 2122 | dinleme (`bind`): yalnızca system; ötekiler `-EPERM` |

Çalıştırma: `bin` (servisler yalnızca system) ve kullanıcının kendi klasörü. Kurallar `sec_can_exec()` içindedir.

`stat()` bu kuralları `st_mode` içinde `rwx` ve `ZX_S_ISUID` bitleriyle gösterir (grup yoktur: 0070 ve 0007 aynıdır), `ZX_SEC_OWNER` sahibini verir.
`fstat()` yalnızca türü bildirir. `chmod` yoktur.

`ZX_SEC_LOGIN` (ad, kalacak yetkiler) işlemi başka kullanıcıya geçirir; `ZX_CAP_USERS` ister, geri dönüşü yoktur ve system'e yalnızca system ile SUID program geçebilir.

`/live/tasks` metni en çok `ZX_TASKS_TEXT` bayttır; okuyan tampon bu boyda olmalıdır.

Konsolda `ESC[8m` gönderen programın okuduğu tuşlar `ESC[28m` gönderene ya da bitene kadar `*` olarak yankılanır; bu iki kod hatta gönderilmez.

ELF bölümleri `p_flags` izniyle yüklenir: `PF_W` taşımayan bölüm salt okunurdur; oraya yazan program sonlandırılır, tampon olarak verilirse çağrı `EFAULT` döner.

`ZX_SEC_ATTEMPT` (ad, tamam) parola denemelerini sayar: denemeden önce `tamam=0` çağrılır, 0'dan büyükse o kadar ms beklenir; parola doğruysa `tamam=1` sayacı siler.

Denetim açarken yapılır: yetkili bir program, açtığı fd'yi miras bırakarak o dosyaya erişim verebilir.
`/live/ctl` ayrıca her yazmada denetlenir. Masaüstü açıkken konsol girdisi (fd 0) klavyeyi okumaz, yalnızca UART'ı.

## Servisler (init)

Kernel açılışın sonunda `/disk/fat0/bin/init.elf`'i başlatır. init,
`/disk/fat0/cfg/services.cfg` dosyasındaki servisleri başlatır ve izler
(`always` = bitince yeniden başlat, art arda çökerse 1, 2, 4 ... 60 sn bekler; `once`; `never`).
Politikadan sonra yazılan `after=net,ad` servisi ağ adresi alınana ya da o servis hazır olana kadar bekletir.
Dosya yoksa varsayılanı oluşturur.

Giriş ekranı ve masaüstü de bir servistir (`desktop always /disk/fat0/bin/login.elf`). Eski dosyalardaki `desktop.elf` satırı da `login.elf` sayılır. Satır yoksa yine başlar; kapatmak için
`desktop never /disk/fat0/bin/login.elf` yazılır. Grafik ekran yoksa hiç başlatılmaz.

Çalışırken yönetim: `service [list | start AD | stop AD | restart AD | reload]`. İstek ve yanıt olay kanalından geçer:
`app service-request <kimlik> <komut> [ad]` / `app service-reply <kimlik> <metin>`, son satır `= 0` (oldu) ya da `= 1`. Yazmak `ZX_CAP_CONTROL` ister.
Kalıcı değişiklik `services.cfg` dosyasındadır; `service stop` yalnızca bu açılış içindir.

`cfg/uzak.cfg` (`TELNET=0|1`, `FTP=0|1`) bu iki servisin politikasından önce gelir. init dosyayı saniyede bir okur; `0` olunca açık oturumlar da biter.

`cfg/lang.cfg` (`LANG=en|tr`) arayüz dilidir, `LANG` ortam değişkeni önce gelir. Herkes okur; yazmak `ZX_CAP_USERS` ya da `ZX_CAP_SYSFILES` ister.
Çeviriler `cfg/lang/<dil>.txt` içindedir: satır başına `İngilizce<TAB>çeviri`. `%` biçimleri uymayan satır kullanılmaz.

`open` bayrakları: `O_RDONLY/WRONLY/RDWR`, `O_CREAT`, `O_EXCL`, `O_TRUNC`, `O_APPEND`, `O_NONBLOCK`, `O_CLOEXEC`.

`O_TRUNC` dosyayı yerinde boşaltır (açık duran fd'ler aynı dosyayı görür). `O_RDONLY` fd'ye yazmak ve
`O_WRONLY` fd'den okumak `EBADF` döndürür.

`accept`, karşı tarafın adresini doldurur. Bu makineden gelen bağlantılar her zaman `127.0.0.1`
görünür; ağdan gelen 127.x veya kendi adresimiz kaynaklı paketler kernel'de düşürülür.

## ZXAPI hataları (21–32)

Bu çağrılar `-errno` değil, `user_apps/api/core/zx_error.h` kodlarının negatifini döndürür: 5 erişim,
6 geçersiz handle, 8 bellek yok, 50 desteklenmiyor, 87 geçersiz parametre, 1460 zaman aşımı.
Henüz yazılmamış işlevler (VirtualProtect, CreateThread, DeviceIoControl, paylaşılan bellek, adlı pipe)
**-50** döndürür. `VirtualAlloc/Free` yalnızca işlemin heap bölgesinde çalışır.

## Bellek bölgeleri (63–65, 69)

`mmap(const struct zx_mmap *)`, `munmap(addr, len)`, `mprotect(addr, len, prot)`; C'de `<sys/mman.h>`.

- `MAP_PRIVATE | MAP_ANONYMOUS`: sıfırlı ve işleme özel.
- `MAP_SHARED` + `fd`: yalnızca paylaşılan bellek dosyası (aşağıda). Diskteki dosya `-EOPNOTSUPP`. `fd`'siz istenirse özel bellekten farkı yoktur (`fork` yok).
- `MAP_PRIVATE` + `fd`: dosyanın kopyası. İçerik çağrı sırasında **tamamı** okunur (dokundukça değil); sonra dosya değişse, kapansa ya da silinse de
  eşleme aynı kalır, yazılan dosyaya geçmez. `offset` 4096'nın katı olmalıdır (`-EINVAL`); dosyanın sonundan ötesi sıfırdır (Linux'taki `SIGBUS` yok).
  Okunabilir açılmamış `fd` `-EACCES`, dosya olmayan (dizin, aygıt, boru, soket) `-ENODEV`, okuma hatası `-EIO` döndürür.
- Sayfalar ilk dokunuşta ayrılır, ama erişilebilen alanın tamamı boş RAM'e sığmalıdır; sığmazsa `-ENOMEM`.
  `PROT_NONE` alan hesaba yazılmaz: büyük alan böyle ayrılıp parça parça `mprotect` ile açılır. `MAP_NORESERVE` etkisizdir.
- `PROT_NONE` yapılan sayfanın içeriği korunur ve RAM'de kalır; RAM'i geri vermek için `madvise`, `munmap` ya da `MAP_FIXED` ile yeniden `mmap`.
- `madvise(addr, len, öneri)`: `MADV_DONTNEED` ve `MADV_FREE` sayfaları hemen boşaltır, izinler kalır, sonra sıfır okunur. Dosyadan ve ortak
  eşlemede içerik kalır (Linux özel dosya eşlemesini dosyadan yeniden okur). Öteki öneriler etkisizdir; bilinmeyen (`GUARD_INSTALL` gibi) `-EINVAL`.
- `mprotect` yalnızca `mmap` ile ayrılmış, arası boş olmayan aralıkta çalışır, değilse `-ENOMEM`. Yasak erişim programı bitirir;
  sistem çağrısına verilen erişilemez adres `-EFAULT` döndürür. 32 bitte `PROT_EXEC` ayrımı yoktur (NX yok).
- İşlem başına en çok 8192 ayrı bölge; değen bölgeler tek sayılır. 64 bitte adresler 1 TB'ın, 32 bitte heap'in üstündedir.

### Paylaşılan bellek (`ZX_SYS_SHM` 68)

C'de `memfd_create(ad, 0)` ve `ftruncate(fd, boy)`. Sayfaları RAM'de duran adsız bir dosyadır: `read`, `write`, `lseek` çalışır, `fd` çocuk
programlara geçer, `MAP_SHARED` ile eşleyen herkes aynı sayfaları görür. `futex` de bu sayfalarda programlar arasında çalışır.

- Boş yer RAM harcamaz; `MAP_SHARED` istenen sayfaların hepsini baştan ayırır, sığmazsa `-ENOMEM`. Bir dosya en çok 1 GB.
- Dosyanın dışını eşlemek `-EINVAL` (Linux'ta dokununca `SIGBUS`). Küçülünce ve kapanınca eşlenmiş sayfalar yaşar, son eşleme bırakılınca boşalır.

## Thread'ler (`ZX_SYS_THREAD` 66, `ZX_SYS_FUTEX` 67)

Programlar `pthread.h` kullanır; aşağıdakiler onun altındaki çağrılardır.

| İşlem | Parametre | Dönüş |
|---|---|---|
| `ZX_THREAD_CREATE` | `struct zx_thread*`: giriş, yığın, TLS tabanı, numara adresi | thread numarası / `-EAGAIN` (işlemde 256, kullanıcıda 512 thread) / `-EFAULT` |
| `ZX_THREAD_EXIT` | bırakılacak `mmap` bölgesi ve boyu (0: yok) | dönmez |
| `ZX_THREAD_SELF` | – | thread numarası; ilk thread'de pid ile aynı |
| `ZX_THREAD_TLS` | taban | 0; 64 bitte FS, 32 bitte GS bu adresi gösterir |
| `ZX_SYS_FUTEX`, `ZX_FUTEX_WAIT` | `struct zx_futex*`: adres, beklenen değer, süre (ms), bit maskesi | 0 / `-EAGAIN` (değer başka) / `-ETIMEDOUT` |
| `ZX_SYS_FUTEX`, `ZX_FUTEX_WAKE` | adres, en çok kaç thread, bit maskesi | uyanan sayısı |

- **Ortak olanlar:** bellek, fd'ler, çalışma dizini, pencereler, handle'lar, yetkiler, pid. Yazmaçlar, yığın, `errno` ve `__thread` değişkenleri thread'indir.
- `exit`, programı düşüren hata ve `kill` bütün thread'leri bitirir. İlk thread kendi başına bitebilir; işlem son thread'e kadar sürer.
- Biten thread `tid_addr` sözcüğünü sıfırlar ve orada bekleyeni uyandırır: `pthread_join` budur.
- `execve` yalnızca ilk thread'den çağrılır (`-EPERM`); ötekiler biter.
- Bir thread okurken başkası aynı fd'yi kapatırsa okuma sürer, dosya o çağrı bitince kapanır.
- Süreler 10 ms'ye yuvarlanır (saat adımı).

## `epoll` ve `eventfd` (74–76)

C'de `<sys/epoll.h>` ve `<sys/eventfd.h>`; davranış Linux'taki gibidir, ayrı kaldığı yerler:

- `epoll_create1`: 0 ya da `EPOLL_CLOEXEC`. Bir epoll başka bir epoll'e eklenemez (`-EINVAL`).
- Boru, soket, `eventfd`, ses ve olay kanalı izlenir; dosya, `/wire` aygıtları ve konsol `-EPERM`.
- Kayıt fd numarasına değil açık dosyaya bağlıdır: son kopyası kapanınca silinir.
- `EPOLLET`: yeni bir şey oldukça bir kez. Program veriyi bitirip yeniden beklemeden yenisi gelse de bildirilir. `EPOLLONESHOT`, `EPOLLRDHUP` var.
- Sistemde en çok 16384 kayıt (`-ENOSPC`). `EFD_NONBLOCK` değeri Linux'tan farklıdır (`O_NONBLOCK` gibi 0x4000).

## `fcntl` ve beklemeyen bağlantı (77–78)

C'de `<fcntl.h>`; `pipe2`, `accept4`, `getsockopt` libc'dedir. Bayrak değerleri Linux'tan farklıdır, adları kullan.

- `O_NONBLOCK` açık dosyanındır, `dup` ile paylaşılır. Boru, TCP/UDP soketi, `eventfd` ve olay kanalı buna uyar (`-EAGAIN`); konsol kabul etmez (`-EINVAL`), dosyalar zaten beklemez.
- `FD_CLOEXEC` fd numarasınındır, kopyaya geçmez. Başlatılan program (`spawn`) o fd'yi hiç görmez, `execve` kapatır.
- `F_SETFL` yalnızca `O_NONBLOCK` ve `O_APPEND`'i değiştirir. Dosya kilitleri yok (`-EINVAL`).
- Beklemeyen `connect`: `-EINPROGRESS`; bitince `POLLOUT`, olmazsa `POLLERR | POLLHUP`. Sonucu `getsockopt(SO_ERROR)` verir (`ZX_SYS_SOCK_ERROR`); başka seçenek yok (`-ENOPROTOOPT`). Yanıt 5 saniye beklenir.
- `pipe2` ve `accept4` bayrağı fd açıldıktan sonra koyar: o arada başka thread `spawn` ederse fd çocuğa geçebilir. `open`, `socket`, `eventfd` ve `epoll_create1`'de bu aralık yoktur.

## Rastgele sayı (`ZX_SYS_RANDOM` 70)

`getrandom_all(buf, boy)` ya da `/wire/random`: anahtar üretmeye uygun baytlar. Kernel kesmelerin geliş anından en az 256 bit belirsizlik
toplayana dek bekletir (açılıştan sonra birkaç saniye); sonra hiç beklemez. Çağrı bir kerede en çok 256 bayt verir.
Belirsizlik diske saklanmaz, her açılışta yeniden toplanır.

## Dosya sistemi notları

- `pread(fd, buf, boy, yer)`, `pwrite(...)` (71, 72): fd'nin yerini değiştirmez; yalnızca dosyada çalışır, boru ve sokette `-ESPIPE`.
- `ftruncate(fd, boy)` (73): diskteki dosya, `/user` ve `memfd`. Büyüyen yer sıfırdır; diske sığmazsa dosya eski boyunda kalır (`-ENOSPC`).
- Bir program en çok 1024 fd açar. Tablo gerektikçe büyür; sistemde 2048 açık dosya vardır, `system` dışındaki bir kullanıcı 1280 alabilir.

- `/disk/fat0` (FAT32): adlar en çok 127 bayt UTF-8, yazıldığı harflerle saklanır, aranırken ASCII harf büyüklüğüne bakılmaz.
  `" * / : < > ? \ |`, denetim karakterleri, baştaki boşluk, sondaki nokta ya da boşluk: `EINVAL`. Uzun ad: `ENAMETOOLONG`.
- `/user` (userfs, RAM): oluştur/sil destekli, kalıcı değil.
- `/wire` (≈ `/dev`), `/live` (≈ `/proc`), `/`: salt okunur (`EROFS`).

## Doğrulama

```
abitest
```
`/disk/fat0/bin/abitest.elf` ~50 testi çalıştırır (dosya G/Ç, dizinler, errno değerleri, pipe +
dup2 ile çocuk stdout'u yakalama, ortam/cwd mirası, execve, waitpid çıkış kodu). Çıkış kodu =
başarısız test sayısı.

## Bilinen sınırlar (sonraki aşamalar)

- `fork` yok; `spawn` + `execve` var (posix_spawn modeli).
- Sinyaller, kullanıcı/izin modeli yok. `spawn`, `FD_CLOEXEC` olmayan bütün fd'leri miras verir.
- Konsol stdin'i basit bir satır disiplini (yankı + backspace); GUI modunda tuşları odaktaki pencere alır.
  Gerçek tty katmanı Aşama 2'de kullanıcı shell'i ile gelecek.

---

## Pencere ve Olay ABI Taslağı (Adım 0 — 2026-12-27)

Bu bölüm `docs/GOREV_MASAUSTU.md` görevinin Adım 0 inceleme çıktısı ve Adım 1 için
planlanan pencere/olay arayüzüdür. Mevcut `SYS_GUI` (29) davranışını değiştirmez;
yeni çağrılar 50–57 numaralı yuvaları kullanır.

### İnceleme özeti: ne kullanılacak, ne değişecek

| Bileşen | Dosya | Karar | Gerekçe |
|---|---|---|---|
| Pencere tablosu ve z-order | `kernel/gui/window.c`, `window.h` | **Kullanılacak + genişletilecek** | 16 pencere yuvası ve `irq_save` korumalı z-order korunur; katman (`desktop`/`normal`/`taskbar`), `minimized`, en küçük boyut, `owner_pid`/`owner_pdir`, pencere başına olay kuyruğu ve `shared` yüzey eklenir. |
| Hasar takibi ve birleştirme | `kernel/gui/compositor.c`, `dirty_rect.c` | **Kullanılacak + güncellenecek** | `damage_add`, `g_prev[]`, `dirty_mark` ve `repaint()` mantığı korunur; katman sırası, `minimized` atlama ve kullanıcı yüzeyleri için pencere kilidi eklenir. |
| Çizim ve framebuffer | `kernel/drivers/{surface,gfx2d,framebuffer,vbe}.c` | **Kullanılacak + küçük ek** | `gfx_surface_t`, `gfx_blit`, `vbe_flush_rect` ve imleç kaydet/geri yükle aynen kalır; paylaşılan yüzeyler için sayfa hizalı fiziksel çerçeve (`pmm_alloc_block`) desteği eklenir. |
| Paylaşılan bellek koruması | `kernel/mm/vmm.c` | **Küçük ek (`0x200` biti)** | `vmm_free_dir()` ve `region.c`'deki `vmm_user_unmap()` yazılıma ayrılmış `0x200` (`VMM_FLAG_SHARED`) bitli PTE'leri serbest bırakmadan atlar; çerçeveleri `wm_destroy_window()` tek bir kez serbest bırakır. |
| Klavye girdisi | `kernel/drivers/keyboard.c` | **Genişletilecek** | `keyboard_getchar()` korunur; yanında tuş kodu, Ctrl/Shift/Caps ve `0xE0` genişletilmiş tuşları taşıyan ayrı bir olay halkası eklenir. |
| Fare girdisi | `kernel/drivers/{mouse,usb_hid}.c` | **Genişletilecek** | Mevcut `mouse_x/y` ve düğme durumları korunur; `wm_update()` düğme geçişlerinden `DOWN/UP/MOVE` olayları üretir; 4 baytlık USB HID raporundan tekerlek (`wheel`) okunur. |
| Eski `SYS_GUI` (29) | `kernel/arch/syscall.c`, `user_apps/api/gui/zx_gui.c` | **Korunacak** | Mevcut `abitest`/`systest` uyumluluğu bozulmaz; yeni arayüz 50–56 çağrılarıyla gelir. |
| Masaüstü ve gömülü uygulamalar | `kernel/gui/{desktop_ui,*_app}.c` | **Taşındı, silindi** (`user_apps/apps/`) | Adım 4–8'de kullanıcı alanı ELF'lerine taşınır ve kernel'deki kopyaları silinir. |

### Sanal adres yerleşimi (paylaşılan pencere yüzeyi)

- `0x50000000 .. 0x78000000`: kullanıcı ELF segmentleri ve heap (`sbrk` / `VirtualAlloc`)
- `0x78000000 .. 0x7F000000`: paylaşılan pencere yüzeyleri (`USER_GUI_BASE .. USER_GUI_END`, 112 MB)
- `0x7FE00000 .. 0x7FF00000`: kullanıcı yığını (guard boşluğu korunur)

Pencere yüzeyi fiziksel çerçevelerden (`pmm_alloc_block`) ayrılır; kernel birebir harita
üzerinden okur, sahip süreç `VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_SHARED`
ile haritalar. Süreç ölürse veya çökerse `vmm_free_dir()` paylaşılan çerçevelere dokunmaz;
`zx_handle_table_destroy()` → `gui_window_release()` pencereyi kapatma kuyruğuna alır ve
`wm_destroy_window()` çerçeveleri güvenli biçimde tek kez serbest bırakır.

### Planlanan syscall'lar (50–57)

| No | Ad | Argümanlar | Dönüş |
|---:|---|---|---|
| 50 | `ZX_SYS_WIN_CREATE` | `const struct zx_win_create *req` | `win_id` (0..15) / `-errno` |
| 51 | `ZX_SYS_WIN_DESTROY` | `win_id` | 0 / `-errno` |
| 52 | `ZX_SYS_WIN_MAP` | `win_id`, `struct zx_win_surface *out` | 0 / `-errno` |
| 53 | `ZX_SYS_WIN_DAMAGE` | `win_id`, `const struct zx_rect *rect` (`NULL` = tüm yüzey) | 0 / `-errno` |
| 54 | `ZX_SYS_WIN_EVENT` | `win_id`, `struct zx_event *ev`, `timeout_ms` (0=bekleme, <0=süresiz) | 1 (olay) / 0 (zaman aşımı) / `-errno` |
| 55 | `ZX_SYS_WIN_SET` | `win_id`, `cmd` (`TITLE`/`POS`/`SIZE`/`MIN_SIZE`/`STATE`/`FOCUS`/`VISIBLE`/`LAYER`/`RAISE`/`MINIMIZE`/`CLOSE`), `arg` | 0 / `-errno` |
| 56 | `ZX_SYS_WIN_GET` | `win_id`, `cmd` (`INFO`/`SCREEN`/`LIST`/`MOUSE`/`FOCUSED`), `arg` | değer / `-errno` |
| 57 | `ZX_SYS_RENAME` | `oldpath`, `newpath`; hedef varsa `-EEXIST`, başka disk `-EXDEV` | 0 / `-errno` |
| 58 | `ZX_SYS_KILL` | `pid`; kendi çocuğu değilse `ZX_CAP_PROCESS` ister | 0 / `-ESRCH` / `-EPERM` |
| 59 | `ZX_SYS_SEC` | `ZX_SEC_GET`; `ZX_SEC_DROP`, bırakılacak `ZX_CAP_*`; `ZX_SEC_DATA_DIR`, tampon, boy; `ZX_SEC_LOGIN`, ad, kalacak yetkiler; `ZX_SEC_USER`, tampon, boy | kalan yetkiler / `-errno` |
| 60 | `ZX_SYS_UMOUNT` | `path` (`/disk/usb0`); `ZX_CAP_FILES` ister | 0 / `-EBUSY` (açık dosya var) / `-errno` |
| 61 | `ZX_SYS_PCM_OPEN` | yok | fd / `-ENOENT` (ses aygıtı yok) / `-EBUSY` (8 program açık). Açanların sesi sürücüde toplanır |
| 62 | `ZX_SYS_EVENT_OPEN` | `gecmis`: 1 ise son 64 olay da okunur | fd / `-EBUSY` (16 dinleyici var) |

Yeni güvenlik işlemleri yeni numara almaz, `ZX_SYS_SEC`'e alt komut olarak eklenir.

### Ses (`ZX_SYS_PCM_OPEN`)

Dönen fd'ye 48 000 Hz, 16 bit işaretli, stereo örnek yazılır (kare = 4 bayt: sol, sağ). Kuyruk yaklaşık 150 ms'dir; doluysa `write`
bekler. `poll` + `POLLOUT`: en az 1024 kare beklemeden yazılabilir. `close` sıradaki sesin çalınmasını kesmez. Yetki istemez.
Dosya çözme ve karıştırma kernel'de değildir: `zsound.h`, `zsplay.h` (libsound).

### Olay türleri (`struct zx_event`)

- `ZX_EV_NONE` (0), `ZX_EV_KEY_DOWN` (1), `ZX_EV_KEY_UP` (2) — karakter + tuş kodu + `Shift`/`Ctrl`/`Caps` bayrakları
- `ZX_EV_MOUSE_MOVE` (3), `ZX_EV_MOUSE_DOWN` (4), `ZX_EV_MOUSE_UP` (5), `ZX_EV_MOUSE_WHEEL` (6) — pencere içi `(x, y)`, düğme (sol/sağ/orta), tekerlek `delta`
- `ZX_EV_RESIZE` (7) — yeni içerik genişlik/yükseklik
- `ZX_EV_FOCUS` (8) — `a != 0` odak kazandı, `0` kaybetti
- `ZX_EV_CLOSE` (9) — kapatma isteği (uygulama kaydedip `WIN_DESTROY` çağırır). Program isteği 3 saniye
  okumazsa X'e ikinci tık programı sonlandırır.

Kuyruk dolarsa eski `ZX_EV_MOUSE_MOVE` olayları düşürülür; kernel asla beklemez.

### Boyut değişimi kuralı

`ZX_EV_RESIZE` geldiğinde programın elindeki eski yüzey haritalı kalır ve yazılabilir; ekranda artık yeni yüzey
gösterilir. Program `WIN_MAP`'i yeniden çağırınca yeni yüzeyin adresini alır ve eskisi serbest kalır; eski adres
bundan sonra kullanılmaz. Kuyrukta en çok bir `RESIZE` durur, her zaman son boyutu taşır.

`zx_win_create.x` veya `.y` `ZX_WIN_POS_AUTO` ise konumu pencere yöneticisi seçer.
`execve` çağıran programın açık pencereleri kapanır.
