# ZeruX OS

**Sıfırdan yazılmış x86 işletim sistemi: aynı kaynaktan 32 bit ve 64 bit.**
Kendi bootloader'ı, bellek yöneticisi, önleyici zamanlayıcısı, TCP/IP yığını, pencere yöneticisi ve web tarayıcısı ile birlikte.

![Dil](https://img.shields.io/badge/dil-C%20%2B%20Assembly-blue)
![Mimari](https://img.shields.io/badge/mimari-IA--32%20(x86)-orange)
![Satır](https://img.shields.io/badge/kod-~31.500%20satır-green)
![Durum](https://img.shields.io/badge/durum-aktif%20geliştirme-yellow)

---

## İçindekiler

- [Proje Hakkında](#proje-hakkında)
- [Ekran Görüntüleri](#ekran-görüntüleri)
- [Özellik Matrisi](#özellik-matrisi)
- [Mimari Genel Bakış](#mimari-genel-bakış)
- [1. Boot Zinciri](#1-boot-zinciri)
- [2. Bellek Yönetimi](#2-bellek-yönetimi)
- [3. CPU Koruma Altyapısı](#3-cpu-koruma-altyapısı)
- [4. İşlem Yönetimi ve Zamanlayıcı](#4-işlem-yönetimi-ve-zamanlayıcı)
- [5. Ring 3 Geçişi ve ELF Yükleme](#5-ring-3-geçişi-ve-elf-yükleme)
- [6. Sistem Çağrıları ve ZXAPI](#6-sistem-çağrıları-ve-zxapi)
- [7. Dosya Sistemi Mimarisi](#7-dosya-sistemi-mimarisi)
- [8. Ağ Yığını](#8-ağ-yığını)
- [9. Grafik Altyapısı](#9-grafik-altyapısı)
- [10. Sürücüler](#10-sürücüler)
- [11. Shell](#11-shell)
- [12. Aurora Tarayıcı Motoru](#12-aurora-tarayıcı-motoru)
- [13. FTP İstemci ve Sunucu](#13-ftp-istemci-ve-sunucu)
- [14. Uzaktan Yönetim (Telnet)](#14-uzaktan-yönetim-telnet)
- [15. Test ve Doğrulama Altyapısı](#15-test-ve-doğrulama-altyapısı)
- [Derleme ve Çalıştırma](#derleme-ve-çalıştırma)
- [Proje Ağacı](#proje-ağacı)
- [Bilinen Sınırlamalar](#bilinen-sınırlamalar)
- [Yol Haritası](#yol-haritası)
- [Lisans](#lisans)

---

## Proje Hakkında

ZeruX OS, hiçbir mevcut çekirdeğe (Linux, BSD, Minix) dayanmayan, tamamen sıfırdan yazılmış bağımsız bir işletim sistemidir. BIOS'un MBR'yi yüklediği andan grafik masaüstünde bir web sayfası açılana kadar olan zincirdeki **her satır bu depoda** bulunur: gerçek mod bootloader, protected mode geçişi, sayfalama, kesme tablosu, ELF yükleyici, FAT32 sürücüsü, TCP durum makinesi, PNG çözücü, kompozitör ve HTML ayrıştırıcı dahil.

Amaç bir üretim sistemi değil; işletim sistemi kavramlarının **çalışan, gözlemlenebilir ve okunabilir** bir uygulamasını ortaya koymaktır. Bu yüzden kod boyunca yoğun Türkçe/İngilizce yorum, çekirdek içine gömülü doğrulama testleri ve her alt sistemin kendini seri porta raporlaması vardır.

**Öne çıkan yönler:**

- **Gerçek bir TCP durum makinesi** — 11 durum, tıkanıklık penceresi, hızlı yeniden iletim, yeniden iletim kuyruğu, sıra dışı paket kuyruğu, keep-alive ve TIME_WAIT temizliği
- **Kirli dikdörtgen (dirty rect) izleyen kompozitör** — hiçbir şey değişmediyse VRAM'e tek bayt bile yazılmaz
- **Windows NT'den ilham alan nesne yöneticisi** — referans sayımlı, tip güvenli handle tablosu
- **Kendi yazdığı tarayıcı** (Aurora) — DOM ağacı, 45 etiketli HTML ayrıştırıcı, blok/satır içi layout motoru
- **Telnet ile uzaktan yönetim** — sıradan istemcilerle parola korumalı komut satırı
- **Otomatik uygulama keşfi** — `user_apps/bin/` içine bir `.c` dosyası bırak, `make` çalıştır, komut shell'de hazır

---

## 📸 Ekran Görüntüleri

### 1. Terminal
![Terminal](assets/terminal.png)

Etkileşimli komut satırı arayüzü. `help` komutu çıktısında görülebildiği üzere dosya yönetimi (`ls`, `cd`, `mkdir`, `rm`), ağ araçları (`ping`, `ifconfig`, `wget`, `tcpdump`) ve sistem yönetimi komutlarını sunar.

---

### 2. Dosya Yöneticisi
![Dosya Yöneticisi](assets/dosya%20y%C3%B6netici.png)

İşletim sisteminin kök dizin yapısını (`/run`, `/cfg`, `/app`, `/user`, `/core`, `/disk`, `/wire`, `/live`) listeleyen grafiksel dosya yöneticisi.

---

### 3. Güvenlik Duvarı - Mevcut Kurallar
![Güvenlik Duvarı Kurallar](assets/g%C3%BCvenlik%20duvar%C4%B1.png)

Mevcut paket filtreleme kurallarının eylem (`DROP`), yön (`IN`), protokol (`TCP`), hedef IP/CIDR ve port detaylarıyla birlikte listelendiği yönetim ekranı.

---

### 4. Güvenlik Duvarı - Kural Ekleme Formu
![Güvenlik Duvarı Kural Ekleme](assets/g%C3%BCvenlik%20duvar%C4%B1%202.png)

Kaynak IP, MAC, Ağ Maskesi, Port aralığı, Protokol (ANY/ICMP/TCP/UDP) ve Yön (Gelen/Giden) kriterlerine göre yeni trafik engelleme veya izin verme kurallarının tanımlandığı arayüz.

---

### 5. Aurora Tarayıcı - Ana Ekran
![Aurora Tarayıcı Ana Ekran](assets/taray%C4%B1c%C4%B1-1.png)

ZeruX OS üzerinde çalışan, adres çubuğu üzerinden ağ üzerindeki HTTP servislerine (`192.168.1.1:8080` vb.) erişim sağlayan hafif sıklet web tarayıcısı.

---

### 6. Aurora Tarayıcı - Render Testi
![Aurora Tarayıcı Render Testi](assets/taray%C4%B1c%C4%B1%202.png)

Tarayıcının metin biçimlendirme (kalın, eğik, altı/üstü çizili), listeler, kod blokları, renkli arka planlar ve köprü bağlantılarını (links) işleme yeteneğini gösteren test sayfası.


## Özellik Matrisi

| Alan | Durum | Detay |
|---|:---:|---|
| Bootloader | ✅ | 2 aşamalı özel MBR, E820, VESA mod arama |
| Fiziksel Bellek | ✅ | Bitmap ayırıcı, 4 KB sayfa, E820 tabanlı |
| Sanal Bellek | ✅ | 32-bit sayfalama, süreç başına Page Directory |
| Kernel Heap | ✅ | Free-list, splitting + iki yönlü coalescing |
| Kesmeler | ✅ | 256 IDT kapısı, 32 exception, 8259A PIC remap |
| Çoklu Görev | ✅ | Önleyici Round-Robin, 100 Hz, 20 ms dilim |
| Ring 3 | ✅ | GDT DPL=3, TSS, `iret` geçişi, süreç izolasyonu |
| ELF Yükleme | ✅ | ELF32, PT_LOAD, güvenlik doğrulamaları |
| Sistem Çağrıları | ✅ | `int 0x80`, 30+ çağrı, pointer doğrulama |
| Nesne Yöneticisi | ✅ | Referans sayımlı, tip güvenli handle tablosu |
| VFS | ✅ | vnode soyutlaması, mount tablosu, poll/select |
| Servis yönetimi | ✅ | `service` komutu: çalışırken başlatma, durdurma, yeniden okuma; `after=net` bağımlılığı |
| Bekçi | ✅ | kesmeleri kapatıp takılan kernel kodunu ikinci çekirdek yakalar; takılan servis ve aşırı ısınma `events` komutunda görünür |
| Olay kanalı | ✅ | disk, ağ, bellek ve çökme olayları: `/live/events`, `events` komutu |
| FAT32 | ✅ | Okuma **ve** yazma, mkdir, create, delete |
| RAM FS | ✅ | `/user` yazılabilir, `/live` procfs, `/wire` devfs |
| Pipe | ✅ | `SYS_PIPE`, VFS düğümü olarak halka tampon |
| Ethernet/ARP/IPv4 | ✅ | Soft-IRQ kuyruğu, ARP cache, ICMP ping |
| TCP | ✅ | Tam durum makinesi, cwnd/ssthresh, retransmit |
| UDP / DHCP / DNS | ✅ | Port listener'ları, DHCP DORA, domain çözümleme |
| Program Yetkileri | ✅ | Programa bağlı yetki maskesi, programa özel veri klasörü; izinsiz istek kernel'de reddedilir ve loglanır |
| Güvenlik Duvarı | ✅ | 64 kural, L2/L3/L4, CIDR, port aralığı, MAC |
| Paket Yakalama | ✅ | 128 paket halka tamponu, Wireshark `.pcap` dışa aktarım |
| Telnet Sunucu | ✅ | Ring 3 servis; dışa açık tek yönetim yolu |
| HTTP Sunucu | ✅ | Ring 3, yalnızca statik dosya; varsayılan kapalı |
| Grafik | ✅ | VESA LFB, 3 MB shadow buffer, kirli dikdörtgen |
| Pencere Yöneticisi | ✅ | 24 pencere, z-order, sürükleme, maximize, kenar çubuklarına yer ayırma |
| Masaüstü | ✅ | Ring 3 program: dock, üst çubuk, sürükle-bırak simgeler, alan seçimi |
| PNG / JPEG / BMP | ✅ | Sıfırdan DEFLATE + PNG; baseline ve progressive JPEG, EXIF yönü. Program tarafında çözülür |
| USB | ✅ | EHCI + UHCI, hub, bellek (`/disk/usb0`), klavye, fare, takma/çıkarma, USB bellekten açılış. Gerçek kartta henüz denenmedi |
| Ses | ✅ | Intel HD Audio (H55 + ALC662, QEMU); WAV ve MP3, Müzik uygulaması, sistem sesleri |
| Video | ✅ | AVI içinde MJPEG + PCM/MP3; sese eşitlenir. MP4 (H.264), YouTube yok |
| Bildirimler | ✅ | USB takma/çıkarma, çöken program, ağ kablosu, bellek, sıcaklık: kısa yazı, ses, geçmiş |
| Depolama | ✅ | SATA (AHCI, DMA) ve ATA/IDE (PIO); açılış diskini kendisi bulur, öteki disklere dokunmaz |
| Tarayıcı | ✅ | DOM, HTML parser, layout motoru, HTTP istemci |
| FTP | ✅ | Ring 3 istemci + sunucu |
| Thread | ✅ | `pthread.h`: thread, mutex, koşul değişkeni, `__thread`; işlem başına 256 |
| SMP / Çok çekirdek | ✅ | programlar ve thread'ler bütün çekirdeklerde; kernel kodu yalnızca ilk çekirdekte |
| TLS / HTTPS | ❌ | Yol haritasında |
| 64-bit (x86_64) | 🔶 | `make ARCH=x86_64`; QEMU'da açılıyor, gerçek donanımda denenmedi, 64 GB'a kadar RAM |

---

## Mimari Genel Bakış

```
┌──────────────────────────────────────────────────────────────────┐
│  RING 3 (Kullanıcı Alanı)                                        │
│  ELF uygulamaları · libc · ZXAPI (zeruxapi.h) · ftp / ftpd / ls   │
└──────────────────────────────┬───────────────────────────────────┘
                     int 0x80  │  EAX=no, EBX/ECX/EDX=arg
┌──────────────────────────────▼───────────────────────────────────┐
│  RING 0 (Çekirdek)                                               │
│                                                                   │
│  ┌──────────┐ ┌──────────┐ ┌──────────┐ ┌──────────┐ ┌─────────┐ │
│  │ Syscall  │ │ Nesne    │ │  Shell   │ │ HTTP/WS  │ │ Aurora  │ │
│  │ Dispatch │ │ Yöneticisi│ │  + Cmd   │ │ Sunucu   │ │ Tarayıcı│ │
│  └────┬─────┘ └────┬─────┘ └────┬─────┘ └────┬─────┘ └────┬────┘ │
│       │            │            │            │            │      │
│  ┌────▼────────────▼────────────▼────────────▼────────────▼────┐ │
│  │  Görev Yönetimi · Zamanlayıcı · Wait Queue · Senkronizasyon │ │
│  └────┬──────────────────────┬──────────────────────┬─────────┘ │
│       │                      │                      │            │
│  ┌────▼─────┐          ┌─────▼──────┐        ┌──────▼─────────┐ │
│  │   VFS    │          │  Ağ Yığını │        │ Grafik / WM    │ │
│  │ rootfs   │          │  TCP · UDP │        │ Kompozitör     │ │
│  │ fat32    │          │  IPv4·ARP  │        │ gfx2d·Surface  │ │
│  │ devfs    │          │  ICMP·DHCP │        │ Dirty Rect     │ │
│  │ procfs   │          │  DNS·FW    │        │ PNG · Font     │ │
│  │ userfs   │          └─────┬──────┘        └──────┬─────────┘ │
│  │ pipe     │                │                      │            │
│  └────┬─────┘                │                      │            │
│       │                      │                      │            │
│  ┌────▼──────────────────────▼──────────────────────▼─────────┐ │
│  │  Bellek: PMM (bitmap) · VMM (paging) · kheap (free-list)   │ │
│  └────┬───────────────────────────────────────────────────────┘ │
│       │                                                          │
│  ┌────▼───────────────────────────────────────────────────────┐ │
│  │  Donanım: GDT·TSS·IDT·ISR·PIC·IRQ                          │ │
│  │  Sürücüler: AHCI · ATA · PCI · RTL8139/8168 · USB · VBE    │ │
│  │             PIT · RTC · Serial · Klavye · Mouse            │ │
│  └────────────────────────────────────────────────────────────┘ │
└──────────────────────────────────────────────────────────────────┘
```

---

## 1. Boot Zinciri

### Stage 1 — `bootloader/boot.asm` (512 bayt, MBR)

BIOS bu sektörü `0x7C00`'a yükler ve 16-bit gerçek modda kontrolü devreder.

```
cli → DS/ES/SS=0, SP=0x7C00 → sti
Boot sürücü numarasını (DL) sakla
INT 13h AH=02h ile 4 sektör oku (Sektör 2–5) → 0x0800:0000 = fiziksel 0x8000
jmp 0x0000:0x8000
```

446. bayttan itibaren **gerçek bir MBR partition tablosu** bulunur:

| Bölüm | Tip | Başlangıç LBA | Sektör |
|---|---|---|---|
| 1 | `0x0C` (FAT32 LBA) | 2048 | 65536 |
| 2–4 | boş | — | — |

Sonda `0xAA55` imzası. Disk okuma hatasında INT 10h ile `'E'` basılıp `hlt` edilir.

### Stage 2 — `bootloader/boot2.asm` (4 sektör, ORG 0x8000)

**1. Boot info yapısını hazırla** — `0x7E00`'daki 32 baytlık `boot_info_t` sıfırlanır.

**2. E820 bellek haritası** — `INT 15h, EAX=0xE820, EDX='SMAP'` ile 24 baytlık kayıtlar `0x9800`'e yazılır (en fazla 64). Başarılıysa magic `0x5A455255` ("ZERU"), kayıt sayısı ve pointer `0x7E00`'a konur.

**3. A20 ve kernel yükleme** — A20 açılır (BIOS, olmazsa port `0x92`) ve denetlenir. `INT 13h AH=08h` ile disk geometrisi okunur; kernel CHS ile, iz sonuna kadar en çok 64 sektörlük parçalarla `0x10000` adresine okunur. Her parça hemen 1 MB'ın üstündeki yerine taşınır (ES'nin sınırı 4 GB yapılarak), böylece kernel boyu 1 MB'ın altındaki boş bellekle sınırlı değildir. Okunacak sektör sayısını Makefile `kernel.bin`'in boyundan verir. Çoklu okumayı beceremeyen BIOS'ta tek sektöre düşülür.

**4. VESA/VBE kurulumu** — `AX=0x4F00` ile VBE2 info block `0x9200`'e alınır. `VideoModePtr`'dan mod listesi dolaşılır, her mod için `AX=0x4F01` ile ModeInfoBlock `0x9400`'e çekilir. Fallback zinciri:

```
1024×768×32  →  1024×768×24  →  800×600×32  →  800×600×24
```

Mod filtresi: `attribute & 0x0091 == 0x0091` (desteklenen + grafik + LFB). Bulunan modun `phys_base (0x9428)`, `pitch (0x9410)`, `width (0x9412)`, `height (0x9414)`, `bpp (0x9419)` alanları `boot_info_t`'ye (`0x7E0C`–`0x7E20`) kopyalanır. Sonra `AX=0x4F02, BX=mode|0x4000` (LFB biti) ile mod ayarlanır.

**5. Protected Mode** — Ekran artık grafik modda olduğundan mesajlar **doğrudan COM1'e (`0x3F8`)** basılır. Geçici 3 girdili GDT (Null / Code 0x08 / Data 0x10, base=0, limit=4 GB, 4 KB granularity) `lgdt` ile yüklenir, `CR0.PE=1`, `jmp 0x08:init_pm`.

**6. 32-bit geçiş** — Segmentler `0x10`, `ESP=0x90000`, stack'e `0x7E00` (boot_info pointer) push edilip `jmp 0x08:0x100000`.

### Stage 3 — Çekirdek (`kernel/linker.ld`)

```ld
ENTRY(kernel_main)
. = 0x100000;
.text : { KEEP(*(.entry))  *(.text)  *(.text.*) }
.rodata / .data / .bss (__bss_start .. __bss_end)
/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.debug*) }
```

`kernel_main` `__attribute__((section(".entry")))` ile işaretlidir; `.entry` en başa yerleştirildiği için **kernel binary'sinin ilk baytı kernel_main'dir** ve bootloader'ın `jmp 0x100000`'ı tam yerine düşer.

### Disk İmajı Düzeni

```
Sektör 0        boot.bin            (MBR, 512 B)
Sektör 1–4      boot2.bin           (Stage 2)
Sektör 5+       kernel.bin          (ham binary, en çok 1021 KB)
Sektör 2048+    fat32_partition.img (32 MB FAT32 birimi)
```

### Tam Açılış Sırası (`kernel_main`)

```
 1. Ham UART probe ("[KM]" → port 0x3F8)   ← kernel yaşıyor kanıtı
 2. BSS sıfırlama (__bss_start → __bss_end)
 3. klog_init() → serial_init() → ASCII banner
 4. gdt_init() (+ tss_init, ltr)
 5. boot_info_init() → pmm_init() → vmm_init() → kheap_init()
 6. task_init() (PID 0 kernel_main + PID 1 init)
 7. idt_init() → isr_init() → irq_init() (8259A remap)
 8. timer_init(100) → keyboard_init()
 9. scheduler_init() → syscall_init()
10. pci_init() → ata_init()
11. vbe_init() → fb_init() → gui_init() → wm_init()
12. mouse_init()
13. vfs_init() → rootfs → userfs → devfs → procfs → fat32
14. rtl8168_init() ?: rtl8139_init() → fw_init() → net/udp/tcp/dhcp/dns
15. net_load_config() (DHCP veya statik IP)
16. cpu_sti()                              ← kesmeler burada açılır
17. boot.png açılış logosu (2 sn)
18. boot.cfg içinde test=1 ise selftest thread'i başlar (make test)
19. klogd, flushd, watchdogd → usb_init() (tanıma ayrı görevde sürer) → shell_init()
20. init.elf → servisler (giriş ekranı → masaüstü, telnetd)
21. ═══ IDLE LOOP ═══
      her 3 tick : wm_update() → compositor_compose() → vbe_refresh_screen()
      her döngü  : net_poll() → tcp_timer_poll() → hlt
      her 1 sn   : uptime güncelle
      her 2 sn   : klog_flush_to_disk() (klogd)
```

---

## 2. Bellek Yönetimi

### 2.1 Boot Info ve E820

```c
typedef struct {
    uint32_t magic;          /* 0x5A455255 "ZERU" */
    uint32_t e820_count;
    uint32_t e820_addr;      /* 0x9800 */
    uint32_t vbe_mode, vbe_phys_base, vbe_pitch;
    uint32_t vbe_width, vbe_height, vbe_bpp;
} __attribute__((packed)) boot_info_t;
```

E820 bölge tipleri: `1=Usable`, `2=Reserved`, `3=ACPI Reclaim`, `4=ACPI NVS`, `5=Bad`.

### 2.2 PMM — Bitmap Fiziksel Sayfa Ayırıcı

Sayfa boyutu **4 KB**. Bitmap `uint32_t` dizisi olarak `_kernel_end` adresine, yani kernelin hemen arkasına yerleştirilir.

**Başlatma algoritması:**

1. E820'den en yüksek kullanılabilir fiziksel adres bulunur (1 GB tavanı uygulanır)
2. Tüm bitmap **DOLU (`0xFFFFFFFF`)** işaretlenir
3. E820'de `Usable` olan bölgeler serbest bırakılır
4. İki kritik bölge tekrar kilitlenir:
   - `0x0 – 0x100000` (BIOS, IVT, VGA)
   - `0x100000 – bitmap_end` (kernel kodu + bitmap'in kendisi)

**API:** `pmm_alloc_block()`, `pmm_free_block()`, `pmm_alloc_blocks(n)` (ardışık blok arama), `pmm_free_blocks()`, `pmm_get_total/used/free_blocks()`.

### 2.3 VMM — 32-bit Sayfalama

```
Sanal adres: [ 31..22 PD index ][ 21..12 PT index ][ 11..0 offset ]
Page Directory (1024 PDE) → Page Table (1024 PTE) → 4 KB sayfa
```

**Bayraklar:** `PRESENT(1)`, `WRITABLE(2)`, `USER(4)`, `WRITETHROUGH(8)`, `CACHE_DISABLE(16)`, `ACCESSED(32)`, `DIRTY(64)`.

**Identity mapping:** `0x00000000`'dan kullanılan RAM'in sonuna kadar (minimum 64 MB, en fazla 1 GB) birebir haritalanır. Sanal = fiziksel olduğu için PMM'den dönen ham adreslere (yeni page table'lar dahil) doğrudan erişilebilir.

`CR3` yüklenir, `CR0.PG` (bit 31) ile donanımsal sayfalama açılır. Her `vmm_map_page` sonunda `invlpg` ile TLB girdisi temizlenir.

**Süreç izolasyonu:** `vmm_create_user_dir()` kernel PD'sinin 1024 girdisini kopyalar (kernel alanı paylaşımlı kalır). `vmm_free_dir()` kernel ile aynı olan PDE'leri atlayarak yalnızca kullanıcı frame'lerini ve page table'ları PMM'e iade eder.

### 2.4 Kernel Heap

```c
#define HEAP_MAGIC              0x48454150  /* "HEAP" */
#define HEAP_START_VIRT_ADDR    0x40000000  /* 1 GB */
#define HEAP_INITIAL_SIZE_BYTES (32 * 1024 * 1024)

typedef struct heap_header {
    uint32_t magic;
    uint32_t size;
    uint8_t  is_free;
    uint8_t  padding[7];      /* 8 bayt hizalama */
    struct heap_header *next, *prev;
} heap_header_t;
```

- `kmalloc` — 8 bayt hizalama, **first-fit** tarama, bölme koşulu `size + header + 16`
- `kfree` — magic doğrulaması (bozulma tespiti), ardından **hem sağ hem sol komşu ile birleştirme (coalescing)**
- `kzalloc` — kmalloc + sıfırlama

### 2.5 Sanal Bellek Haritası

| Adres | İçerik |
|---|---|
| `0x00000000 – 0x000FFFFF` | Düşük bellek (rezerve, PMM'de kilitli) |
| `0x00100000` | Çekirdek (`.entry/.text/.rodata/.data/.bss`) |
| `_kernel_end` | PMM bitmap |
| `… 0x3FFFFFFF` | RAM'in birebir haritası (en fazla 1 GB; üstü kullanılmaz) |
| `0x40000000` | Kernel heap (32 MB) |
| `0x50000000` | Kullanıcı ELF yükleme adresi, ardından program heap'i |
| `0x78000000` | Kullanıcı heap üst sınırı; üstü pencere yüzeyleri |
| `0x7F700000 – 0x7FF00000` | Kullanıcı stack'i (en çok 8 MB, dokundukça gelir; her işlemin kendi sayfa dizininde) |
| `0x80000000 +` | Aygıt belleği: framebuffer, PCI BAR (identity map) |

---

## 3. CPU Koruma Altyapısı

### 3.1 GDT — 6 Tanımlayıcı

| Selector | İçerik | Access | DPL |
|---|---|---|---|
| `0x00` | Null | — | — |
| `0x08` | Kernel Code | `0x9A` | 0 |
| `0x10` | Kernel Data | `0x92` | 0 |
| `0x18` | User Code (RPL3 → **`0x1B`**) | `0xFA` | 3 |
| `0x20` | User Data (RPL3 → **`0x23`**) | `0xF2` | 3 |
| `0x28` | **TSS** | `0x89` | 0 |

Hepsi base=0, limit=`0xFFFFF`, granularity=`0xCF` (4 KB, 32-bit). `gdt_flush` ile `lgdt` + far jump.

### 3.2 TSS

Tek statik `tss_entry_t`; yalnızca `ss0 = 0x10` ve `esp0` kullanılır, `iomap_base = sizeof(tss)` (I/O bitmap yok). `ltr` ile TR ← `0x28`. Doğrulama `str ax` ile yapılır.

**Kritik:** Zamanlayıcı her bağlam değişiminde `tss_set_kernel_stack(next->kernel_stack_top)` çağırır — Ring 3 → Ring 0 geçişinde doğru stack'e düşmek için.

### 3.3 IDT / ISR

256 kapı: **0–31** CPU exception, **32–47** IRQ, **`0x80`** sistem çağrısı.

```c
/* registers_t alan sırası (isr.h) */
ds, edi, esi, ebp, esp, ebx, edx, ecx, eax,
int_no, err_code, eip, cs, eflags, useresp, ss
```

32 exception'ın tam isim tablosu mevcuttur: `#DE #DB NMI #BP #OF #BR #UD #NM #DF #TS #NP #SS #GP #PF #MF #AC #MC #XM #VE` ve Security Exception.

**Ring ayrımı:**

```c
if ((regs->cs & 3) == 3) {
    /* Ring 3 hatası → sadece süreci öldür, sistem ayakta kalsın */
    task_exit(-1); schedule();
} else {
    /* Ring 0 hatası → kernel panic */
    kernel_panic(reason, regs);
}
```

**Kernel panic ekranı:**

- `cli` ile tüm kesmeler kapatılır
- COM1'e tam register dump: EAX–EDI, EIP, CS, EFLAGS (binary), DS/SS/UserESP, CR0
- **Page Fault'ta CR2 okunur ve error code bit bit çözülür**: present/write/user/reserved/instruction-fetch
- Siyah ekranda `:(`, "The system crashed" / "Sistem çöktü" (seçili dilde), panik nedeni, çalışan görev ve adres (`kernel/arch/panic.c`)
- Klavyenin **Num, Caps ve Scroll Lock ışıkları birlikte yanıp söner**: PS/2 ve USB. USB'ye kesmesiz, kilitsiz ve süre sınırlı yazılır
- Panik ekranı hazırlanırken yeni bir hata olursa makine yalnızca durur (`panic_reboot` varsa hemen yeniden başlar); ilk rapor seri portta kalır

### 3.4 PIC ve IRQ

```
ICW1 (INIT|ICW4) → ICW2 (Master 0x20, Slave 0x28)
                 → ICW3 (Master 0x04, Slave 0x02 cascade)
                 → ICW4 (8086 modu)
Başlangıç maskesi: 0xFF / 0xFF  (tüm hatlar kapalı)
```

Bir sürücü `irq_install_handler()` çağırdığında ilgili hat **otomatik olarak unmask edilir**. Slave'den bir hat açılırsa Master'daki cascade (IRQ2) da otomatik açılır.

`irq_handler` **önce EOI gönderir**, sonra kayıtlı C callback'i çalıştırır (iç içe kesme güvenliği).

**Kullanılan hatlar:** IRQ0 PIT · IRQ1 Klavye · IRQ12 PS/2 Mouse · NIC (PCI) · UHCI.

---

## 4. İşlem Yönetimi ve Zamanlayıcı

### 4.1 Process Control Block

```c
typedef struct task {
    uint32_t          pid, parent_pid;
    char              name[32];
    task_state_t      state;
    uint32_t          priority, time_slice;
    uint32_t          esp, ebp, eip, eflags;
    page_directory_t *page_directory;
    void             *kernel_stack;
    uint32_t          kernel_stack_top;
    uint32_t          wake_tick;
    int32_t           exit_code;
    int32_t           fds[16];
    zx_handle_table_t handle_table;      /* ZXAPI nesne handle'ları */
    uint32_t          heap_start, heap_end;  /* sbrk */
    struct task      *next, *prev;       /* dairesel çift yönlü liste */
} task_t;
```

**Durumlar:** `READY` · `RUNNING` · `SLEEPING` · `WAITING` · `BLOCKED` · `ZOMBIE`

**Kernel stack:** görev başına `kmalloc(16384)` = **16 KB**.

### 4.2 Görev Oluşturma

| Görev | PID | Açıklama |
|---|---|---|
| `kernel_main` | 0 | Statik `g_main_task`, stack `0x7000–0x7BDC` |
| `init` | 1 | Sonsuz `task_waitpid(-1)` döngüsü — **zombie toplayıcı** |

**`kthread_create()`** — PCB `kzalloc`, 16 KB stack, tepe 8 bayt hizalanır, ardından **trampoline frame** kurulur:

```c
ctx->eflags = 0x202;              /* IF=1 */
ctx->eip    = (uint32_t)entry_point;
/* edi,esi,ebp,esp,ebx,edx,ecx,eax = 0 */
```

Böylece ilk `switch_to` doğrudan `popad; popfd; ret` ile göreve dalar.

**`user_process_create()`** — Ring 3 için:

- FD'ler: `fds[0]=-10` (stdin), `fds[1]=-11` (stdout), `fds[2]=-12` (stderr), kalanlar `-1`
- Kullanıcı stack'i: `0x7FEF8000 – 0x7FF00000`, 8 sayfa, PMM'den alınıp sıfırlanır, `PRESENT|WRITABLE|USER` ile map edilir
- **argc/argv SysV ABI'ye uygun kurulur:** string'ler tepeden aşağı kopyalanır → 4 bayt hizalı `argv[]` dizisi (+NULL) → **16 bayt hizalama** → `push argv` → `push argc`
- Kernel stack'e `enter_usermode(entry, ustack_top)` için C çağrı çerçevesi yerleştirilir

### 4.3 Zamanlayıcı

**Önleyici Round-Robin**, PIT IRQ0'a bağlı (100 Hz = 10 ms tick), zaman dilimi **2 tick = 20 ms**. PID 0 (boşta görevi) sıraya girmez; yalnızca hazır başka görev yokken çalışır. Uyandırılan görev, uyandıran kesme biter bitmez çalışır; sık uyananlar sırayı yutmasın diye en geç 2 tick'te bir seçim sıradan yapılır.

**Kernel'in kendini koruması:** kod ve sabitler salt okunur, 0. sayfa haritada yok, her kernel yığınının altında 16 KB boş koruma alanı var.
Yığın taşması çift hata olarak ayrı yığında işlenir ve yalnızca taşan görev ölür. Kesme işleyicisindeki hata o işleyiciyi kapatır.
`boot.cfg` içinde `panic_reboot=10`: panic'ten 10 saniye sonra yeniden başlar (varsayılan kapalı).
`watchdog=20`: ikinci çekirdek, saat 20 saniye ilerlemezse kilitlenen görevi bitirir (varsayılan 10, `0` kapatır; tek çekirdekte çalışmaz).

```c
void schedule(void) {
    /* Dairesel listede sonraki READY/RUNNING görevi bul */
    tss_set_kernel_stack(next->kernel_stack_top);   /* Ring 3 güvenliği */
    task_set_current(next);
    if (old->page_directory != next->page_directory)
        vmm_switch_page_directory(next->page_directory);  /* CR3 */
    switch_to(old, next);
}
```

Aynı IRQ0 callback'inde **uyku kuyruğu** da işlenir: `WAITING` durumundaki görevlerin `wake_tick`'i geldiyse `READY` yapılır.

**`switch_to` (assembly):**

```asm
pushfd                  ; EFLAGS
pushad                  ; 8 genel register (toplam 36 bayt)
mov eax, [esp + 40]     ; old task_t*
mov edx, [esp + 44]     ; next task_t*
mov [eax + 52], esp     ; old->esp = ESP
mov esp, [edx + 52]     ; ESP = next->esp
popad
popfd
ret                     ; next görevin EIP'sine sıçra
```

### 4.4 Yaşam Döngüsü

| Fonksiyon | Davranış |
|---|---|
| `task_exit(code)` | **Orphan reparenting** (çocukları PID 1'e devret) → ZOMBIE → `schedule()` |
| `task_kill(pid)` | PID ≤ 2 korumalı (kernel/init öldürülemez) |
| `task_sleep_ms(ms)` | `wake_tick` hesapla → WAITING → `schedule()` + `hlt` döngüsü (busy-wait yok) |
| `task_block()` / `task_unblock()` | I/O ve soket beklemeleri (BLOCKED) |
| `task_waitpid(pid)` | `-1` = herhangi bir çocuk; zombie'yi listeden çıkar, `task_destroy()`, exit code dön |
| `task_destroy()` | FD'leri kapat → handle table yok et → `vmm_free_dir()` → kernel stack + PCB `kfree` |

**Wait Queue (`task/wait.c`):** `wait_event_interruptible()` — `pushf; cli` ile atomik kuyruğa ekleme, sonra `task_block()`. `wake_up()` ilk görevi uyandırır. TCP soketlerinde rx/tx/accept kuyrukları bu yapıyı kullanır.

**Senkronizasyon (`task/sync.c`):** `k_mutex_create/lock/unlock`, `k_sem_create/wait/release`, `k_event_create/set/reset/wait` — hepsi kernel nesnesi olarak sarılır.

---

## 5. Ring 3 Geçişi ve ELF Yükleme

### 5.1 Kullanıcı Moduna Geçiş

```asm
enter_usermode_asm:
    mov ax, 0x23        ; User Data Selector
    mov ds, ax  / es / fs / gs

    push dword 0x23     ; SS  (User Data)
    push ecx            ; ESP (User stack top)
    push dword 0x202    ; EFLAGS (IF=1)
    push dword 0x1B     ; CS  (User Code, RPL 3)
    push ebx            ; EIP (entry point)
    iret                ; Ring 3'e düş!
```

Doğrulama testi CS=`0x1B` / DS=`0x23` kontrolü yapar, ardından **kasten Ring 3'te `cli` çalıştırıp `#GP` tetiklenmesini** bekler.

### 5.2 ELF32 Yükleyici

**Doğrulamalar:** magic `0x464C457F` · `ELFCLASS32` · `ELFDATA2LSB` · `EM_386` · `ET_EXEC`

**Güvenlik kontrolleri:**

```c
/* 1. Program header'lar dosya boyutunu aşamaz (64-bit aritmetik = overflow korumalı) */
if ((uint64_t)e_phoff + (uint64_t)e_phnum * e_phentsize > (uint64_t)bytes_read)
    return -1;  /* REJECTED */

/* 2. Yükleme adresi kullanıcı alanında olmalı (privilege escalation koruması) */
if (vaddr < VMM_USER_BASE || (uint64_t)vaddr + memsz > USER_HEAP_LIMIT)
    return -1;  /* REJECTED */
```

**Yükleme:** Her `PT_LOAD` segmenti 4 KB sayfalara bölünür, her sayfa PMM'den alınır, **sıfırlanır (BSS garantisi)**, `p_filesz` kadarı dosyadan kopyalanır, `PRESENT|WRITABLE|USER` ile yeni Page Directory'ye map edilir.

`max_vaddr` üzerinden **kullanıcı heap başlangıcı** (`sbrk` tabanı) 4 KB hizalı hesaplanır. Sonunda `user_process_create()` çağrılır ve yeni PID döner.

### 5.3 `/BIN` Klasörü Mantığı

```
user_apps/bin/*.c
      ↓  user_apps/Makefile (kendi crt0.asm ve linker.ld'si ile)
user_apps/bin/*.elf
      ↓  tools/mkfat32.py — glob() ile OTOMATİK KEŞİF
FAT32 imajında /bin/adin.elf
      ↓  shell_dispatch fallback
Shell'de doğrudan "adin" yazarak çalıştır
```

Dosya adı olduğu gibi yazılır (`aurora.elf`); 8.3 sınırı yoktur.

`/BIN` dizini FAT32'de gerçek bir alt dizin olarak (`.` ve `..` girdileriyle) yaratılır.

Birden çok dosyadan oluşan uygulamalar `user_apps/apps/<ad>/*.c` altına konur ve aynı yolla `/bin/<ad>.elf` olur.

> **Sonuç:** `user_apps/bin/` içine yeni bir `.c` at, `make` çalıştır — uygulama otomatik olarak sistemde belirir. Hiçbir yerde manuel kayıt gerekmez.

**Mevcut uygulamalar:** `hello`, `ls`, `cat`, `echo`, `clear`, `testapp`, `ftp`, `ftpd`

### 5.4 `crt0.asm`

```asm
_start:
    pop eax      ; argc  (kernel user stack'e push etmişti)
    pop ebx      ; argv
    push ebx     ; main(argc, argv) SysV sırası
    push eax
    call main
    push eax     ; main dönüşü = exit status
    call exit
```

Kullanıcı ELF'leri `ENTRY(_start)`, `. = 0x50000000` ile linklenir; kernel daha alttaki adresleri reddeder.

---

## 6. Sistem Çağrıları ve ZXAPI

### 6.1 Çağrı Konvansiyonu

```
int 0x80
EAX = çağrı numarası
EBX = arg1     ECX = arg2     EDX = arg3
Dönüş: EAX
```

IDT gate `0x80`, flag `IDT_FLAGS_USER_INT` (`0xEE`) → **DPL=3**, Ring 3'ten erişilebilir.

**Assembly stub akışı:**

```
dummy err_code + int_no push → pusha → push ds
→ kernel data (0x10) yükle → push esp (registers_t*)
→ syscall_handler_c() → dönüş değerini [esp+32] (pusha EAX slotu)
→ pop ds → ES/FS/GS'i user data (0x23)'e döndür
→ popa → add esp, 8 → iret
```

### 6.2 Sistem Çağrısı Tablosu

| No | İsim | Argümanlar | İşlev |
|---:|---|---|---|
| 1 | `SYS_WRITE` | handle, buf, len | fd 1/2 için doğrudan serial + VGA |
| 2 | `SYS_GETPID` | — | Mevcut PID |
| 3 | `SYS_YIELD` | — | CPU'yu gönüllü bırak |
| 4 | `SYS_SLEEP` | ms | Non-blocking uyku |
| 5 | `SYS_EXIT` | status | ZOMBIE'ye geç |
| 6 | `SYS_SPAWN` | path, argv | `elf32_load_and_exec` |
| 7 | `SYS_WAITPID` | pid | Çocuk bekle + reap |
| 8 | `SYS_OPEN` | path, mode | **handle** döner |
| 9 | `SYS_READ` | handle, buf, len | |
| 10 | `SYS_CLOSE` | handle | |
| 11 | `SYS_READDIR` | fd, index, `dirent*` | |
| 12 | `SYS_PIPE` | `int fds[2]` | |
| 13 | `SYS_SBRK` | increment | Kullanıcı heap büyütme |
| 14–18 | socket/bind/listen/accept/connect | | BSD soket ailesi |
| 19 | `SYS_CREAT` | path | Yalnızca `/disk/fat0/` önekli, alt dizin yasak |
| 20 | `SYS_CLOSE_HANDLE` | handle | Nesne yöneticisi |
| 21–23 | VirtualAlloc / Free / Protect | | Win32-vari bellek API'si |
| 25 | `SYS_THREAD` | action | Kullanılmıyor; thread için 66 ve 67 (`pthread.h`, bkz. docs/ABI.md) |
| 26 | `SYS_SYNC` | action, ... | Mutex / Semaphore / Event / Wait |
| 27 | `SYS_IPC` | action, ... | SharedMem / Pipe / Event |
| 28 | `SYS_DEVICE_EXT` | handle, code, args | IoControl *(stub)* |
| 29 | `SYS_GUI` | action, ... | CreateWindow → window handle |
| 30 | `SYS_TIME` | mode | Tick / tarih |
| 31 | `SYS_INFO` | mode, buf | Sürüm, bellek, uptime |
| 32 | `SYS_ENV` | — | *(henüz -1)* |

### 6.3 Güvenlik Katmanı

Pointer alan **her** sistem çağrısında iki primitif kullanılır:

```c
/* Adres kullanıcı alanında mı? Her 4 KB sayfa için PDE ve PTE'nin
   hem PRESENT hem USER biti set mi? */
static int is_user_range_valid(page_directory_t *pdir, uint32_t addr, uint32_t len);

/* String uzunluğunu ölçerken HER SAYFA SINIRINDA yeniden doğrula
   (sayfa sınırında biten string ile kernel'e taşmayı engeller) */
static int strnlen_user(page_directory_t *pdir, const char *str, uint32_t max_len);
```

Sınırlar: `0x50000000 ≤ addr` ve `addr + len ≤ 0x80000000`.
`sys_spawn` ayrıca `argv` dizisini eleman eleman doğrular, 128 argüman sanity limiti uygular.

**Program yetkileri** (`kernel/security/security.c`): bir programın yetkisi, kendi izni ile onu başlatanın yetkisinin
kesişimidir. `/live/ctl`, `login.cfg`, `bin` ve `cfg` içine yazma, klavye ve paket izleme, başkasının programını sonlandırma ve
sistem pencere katmanları yetki ister. Dosyayı kopyalamak, adını değiştirmek, `execve` ya da yetkili bir programı çalıştırmak
yetki kazandırmaz. Her programın `/disk/fat0/data/<ad>/` klasörü yalnızca kendisine açıktır; diskin geri kalanına yazmak ayrı
bir yetkidir. Tablo: `docs/ABI.md`. Oturum açan kullanıcının
kuralları bunun üstüne eklenir (bkz. 9.11). Yalnızca loglamak için: `ZERUX_BOOT_CFG="security=log" make run`.

### 6.4 Nesne Yöneticisi (NT-benzeri Handle Modeli)

```c
/* Nesne tipleri */
ZX_OBJ_FILE · ZX_OBJ_THREAD · ZX_OBJ_MUTEX · ZX_OBJ_EVENT
ZX_OBJ_PIPE · ZX_OBJ_SHARED_MEM · ZX_OBJ_WINDOW

/* API */
zx_obj_create(type, ptr, ops)
zx_handle_alloc(table, obj)
zx_handle_get(table, id, beklenen_tip)   /* tip güvenli erişim */
zx_obj_deref(obj)                        /* referans sayımı */
zx_handle_close(table, handle)
```

Her görevin kendi `zx_handle_table_t` tablosu vardır. `SYS_OPEN` artık ham fd değil, `FILE` nesnesini saran bir handle döndürür (0/1/2 için legacy fallback korunur).

### 6.5 ZXAPI — Kullanıcı Alanı SDK'sı

Win32 API'sinin kasıtlı bir yeniden yorumu. Tek başlık: `#include "zeruxapi.h"`

```
core/     zx_types.h · zx_error.h · zx_handle.h
memory/   zx_memory.h        → VirtualAlloc/Free/Protect
process/  zx_process.h · zx_thread.h · zx_sync.h
ipc/      zx_pipe.h · zx_event.h · zx_sharedmem.h
io/       zx_io.h · zx_device.h
gui/      zx_window.h · zx_msg.h · zx_graphics.h
network/  zx_network.h · transport/zx_socket.h
system/   zx_system.h · zx_time.h · zx_env.h
```

**Temel tipler:**

```c
typedef uint32_t DWORD, UINT, ULONG, HANDLE, HWND, WPARAM, LPARAM;
typedef uint16_t WORD;   typedef uint8_t BYTE;
typedef int32_t  BOOL, INT, LONG;
typedef char* LPSTR;     typedef const char* LPCSTR;   /* UTF-8 */
#define INVALID_HANDLE_VALUE ((HANDLE)0xFFFFFFFF)
```

**Hata kodları:**

```c
ZX_SUCCESS 0 · NOT_FOUND 2 · PATH_NOT_FOUND 3 · ACCESS_DENIED 5
INVALID_HANDLE 6 · NO_MEMORY 8 · NOT_SUPPORTED 50
INVALID_PARAMETER 87 · IO_DEVICE 1117 · TIMEOUT 1460

DWORD  GetLastError(void);
void   SetLastError(DWORD err_code);
LPCSTR GetErrorString(DWORD err_code);
```

Protokol: kernel negatif kod döndürür (`-6`, `-8`, `-87`), sarmalayıcı `SetLastError((DWORD)(-res))` yapıp `FALSE`/`NULL` döner.

**Bellek API'si:**

```c
void* VirtualAlloc(void* addr, uint32_t size, DWORD alloc_type, DWORD protect);
BOOL  VirtualFree(void* addr, uint32_t size, DWORD free_type);
BOOL  VirtualProtect(void* addr, uint32_t size, DWORD new_protect, DWORD* old_protect);
/* Bayraklar: ZX_MEM_COMMIT 0x1000, ZX_MEM_RESERVE 0x2000,
              ZX_MEM_RELEASE 0x8000, ZX_MEM_DECOMMIT 0x4000
   Koruma:    ZX_MEM_READ/READWRITE/EXECUTE/EXECUTE_READ/EXECUTE_READWRITE */
```

> `int 0x80` yalnızca 3 argüman taşıdığı için `alloc_type` ve `protect` tek DWORD'e paketlenir:
> `flags = (alloc_type << 16) | (protect & 0xFFFF)`

**Süreç / Thread / Senkronizasyon:**

```c
HANDLE CreateProcess(LPCSTR path, LPCSTR args);
BOOL   TerminateProcess(HANDLE process, int exit_code);
DWORD  GetCurrentProcessId(void);
BOOL   WaitForProcess(HANDLE process);
void   ExitProcess(int exit_code);
BOOL   GetProcessInfo(DWORD pid, PROCESS_INFO *info);

HANDLE CreateThread(ZX_THREAD_START_ROUTINE start, void* param,
                    DWORD flags, DWORD* thread_id);
void   ExitThread(DWORD exit_code);
BOOL   SuspendThread(HANDLE t);  BOOL ResumeThread(HANDLE t);
void   Sleep(DWORD ms);          void YieldProcessor(void);

HANDLE CreateMutex(BOOL initial_owner, LPCSTR name);
BOOL   ReleaseMutex(HANDLE mutex);
HANDLE CreateSemaphore(int initial, int max, LPCSTR name);
BOOL   ReleaseSemaphore(HANDLE sem, int count, int* prev);
DWORD  WaitForSingleObject(HANDLE handle, DWORD ms);   /* ZX_INFINITE = 0xFFFFFFFF */
```

`WaitForSingleObject` nesne tipine göre dallanır (`k_mutex_lock` / `k_event_wait` / `k_sem_wait`) — gerçek Win32 davranışı.

**IPC:**

```c
HANDLE CreatePipe(LPCSTR name);
BOOL   ReadPipe / WritePipe(HANDLE, void*, uint32_t, uint32_t* transferred);
HANDLE CreateEvent(BOOL manual_reset, BOOL initial_state, LPCSTR name);
BOOL   SetEvent(HANDLE) / ResetEvent(HANDLE);
HANDLE CreateSharedMemory(LPCSTR name, uint32_t size);
void*  MapSharedMemory(HANDLE);   BOOL UnmapSharedMemory(void*);
```

**Dosya ve Cihaz:**

```c
HANDLE CreateFile(LPCSTR filename, DWORD access, DWORD creation_disposition);
BOOL   ReadFile / WriteFile(HANDLE, void*, DWORD, DWORD* transferred);
DWORD  SetFilePointer(HANDLE file, LONG distance, DWORD move_method);
BOOL   DeleteFile(LPCSTR filename);
/* ZX_CREATE_NEW 1 · CREATE_ALWAYS 2 · OPEN_EXISTING 3 · OPEN_ALWAYS 4 · TRUNCATE 5
   ZX_GENERIC_READ 0x80000000 · ZX_GENERIC_WRITE 0x40000000 */

HANDLE OpenDevice(LPCSTR device_name);
BOOL   DeviceIoControl(HANDLE dev, DWORD code, void* in, DWORD in_sz,
                       void* out, DWORD out_sz, DWORD* returned);
```

**GUI (mesaj sabitleri Win32 ile birebir aynı):**

```c
typedef struct { HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam; DWORD time; } ZX_MSG;

#define ZX_MSG_PAINT       0x000F    #define ZX_MSG_QUIT        0x0012
#define ZX_MSG_KEYDOWN     0x0100    #define ZX_MSG_MOUSEMOVE   0x0200
#define ZX_MSG_LBUTTONDOWN 0x0201    #define ZX_MSG_RBUTTONDOWN 0x0204

HWND   CreateWindowEx(DWORD exStyle, LPCSTR className, LPCSTR windowName, DWORD style,
                      int x, int y, int w, int h, HWND parent,
                      HANDLE menu, HANDLE instance, void* param);
BOOL   ShowWindow(HWND hwnd, int command);
BOOL   GetMessage / PeekMessage / PostMessage(...);
LPARAM DispatchMessage(const ZX_MSG *msg);

HDC    BeginPaint(HWND hwnd, ZX_PAINTSTRUCT *ps);
BOOL   FillRect(HDC hdc, const ZX_RECT *rect, DWORD color);
BOOL   DrawText(HDC hdc, LPCSTR text, int length, ZX_RECT *rect, DWORD format);
```

> 12 argüman `int 0x80`'e sığmadığı için `ZX_CREATE_STRUCT` paketleme yapısı kullanılır.

**Ağ — `ZX_PROTOCOL` eklenti çerçevesi:**

```c
typedef struct {
    const char *name;
    HANDLE (*connect)(LPCSTR host, WORD port);
    BOOL   (*send)(HANDLE ctx, const void* data, DWORD size);
    BOOL   (*recv)(HANDLE ctx, void* buffer, DWORD size);
    BOOL   (*close)(HANDLE ctx);
} ZX_PROTOCOL;
```

Amacı kodda açıkça yazılı: *"HTTP, FTP, MQTT, SMTP vb. bütün yüksek seviye protokoller bu arayüzü uygulayarak sisteme eklenecek — kernel'e dokunmadan yeni protokol ekleme mimarisi."*

```c
HANDLE SocketCreate(DWORD socket_type);     /* ZX_SOCKET_TCP/UDP/TLS */
BOOL   SocketConnect(HANDLE s, LPCSTR ip, WORD port);
BOOL   SocketSend / SocketRecv(HANDLE, void*, DWORD, DWORD* transferred);
BOOL   SocketClose(HANDLE s);
```

**Sistem / Zaman / Ortam:**

```c
BOOL   GetSystemInfo(SYSTEM_INFO *info);    /* kernel_version, total/free mem, uptime */
DWORD  GetTickCount(void);
BOOL   GetSystemTime / GetLocalTime(SYSTEMTIME *t);
LPCSTR GetEnvironmentVariable(LPCSTR name);
BOOL   SetEnvironmentVariable(LPCSTR name, LPCSTR value);
LPCSTR GetCurrentDirectory(void);  BOOL SetCurrentDirectory(LPCSTR path);
LPCSTR GetCommandLine(void);
```

### 6.6 POSIX Benzeri libc

```c
int syscall0/1/2/3/4(...);

int   write(int fd, const void *buf, int count);
int   getpid(void);       void yield(void);      void sleep(int ms);
void  exit(int status);
int   spawn(const char *path, const char **argv);
int   waitpid(int pid);
int   open(const char *path, int flags);
int   read(int fd, void *buf, int count);
int   close(int fd);
struct dirent *readdir(int fd, int index);
int   socket / bind / listen / accept / connect(...);
int   creat_fat0(const char *path);
```

open bayrakları: `O_RDONLY 0x0000` · `O_WRONLY 0x0001` · `O_RDWR 0x0002` · `O_CREAT 0x0100` · `O_TRUNC 0x1000` · `O_APPEND 0x2000`

---

## 7. Dosya Sistemi Mimarisi

### 7.1 VFS Çekirdeği

```c
typedef struct {
    int32_t (*read)(vfs_node_t*, uint32_t offset, uint32_t size, uint8_t *buf);
    int32_t (*write)(vfs_node_t*, uint32_t offset, uint32_t size, const uint8_t *buf);
    void    (*open)(vfs_node_t*);
    void    (*close)(vfs_node_t*);
    struct dirent* (*readdir)(vfs_node_t*, uint32_t index);
    vfs_node_t*    (*finddir)(vfs_node_t*, const char *name);
    int     (*poll)(vfs_node_t*, short events);
} vfs_node_ops_t;

typedef struct vfs_node {
    char             name[128];
    uint32_t         flags, inode, length;
    vfs_node_ops_t  *ops;
    struct vfs_node *ptr;           /* mountpoint hedefi */
    void            *device_data;
} vfs_node_t;
```

**Düğüm tipleri:** `FILE` · `DIRECTORY` · `CHARDEVICE` · `BLOCKDEVICE` · `PIPE` · `MOUNTPOINT`
**Limitler:** 64 global FD · 256 karakter yol · 128 karakter isim

`sys_poll()` ve `sys_select()` (fd_set ile) uygulanmıştır; poll callback'i sürücü seviyesinde çalışır (TCP dahil). Bekleyen program, veri gelince hemen uyanır (`kernel/fs/events.c`).

### 7.2 Mount Ağacı

Unix'ten kasten farklı isimlendirme kullanılır:

```
/              rootfs   Statik dizinler: /run /cfg /app /user /core /disk
                        + dinamik mount'ları da aynı listede gösterir
/wire          devfs    serial0 · kbd · null · zero
/live          procfs   tasks · meminfo · version
/user          userfs   RAM tabanlı, YAZILABİLİR (64 düğüm, düğüm başına 4 KB)
/disk/fat0     FAT32    Gerçek disk, okuma + yazma
```

`rootfs_readdir` hem 6 statik dizini hem de `/` altına sonradan mount edilenleri tek listede birleştirir.

### 7.3 FAT32 Sürücüsü

- Birim başlangıcı LBA **2048**; BPB okunarak hesaplanır:
  ```
  first_fat_lba  = start + reserved_sector_count
  first_data_lba = first_fat_lba + (num_fats * fat_size_32)
  total_clusters = (total_sectors_32 - data_offset) / sectors_per_cluster
  ```
- **Gerçek okuma + yazma:** oluşturma, silme, taşıma, dizinler; FAT'in iki kopyası da yazılır ve sonucu denetlenir. Okunamayan FAT girdisi "zincir bitti" sayılmaz, `EIO` döner
- **Uzun ad (LFN):** en çok 127 bayt UTF-8 (`index.html`, `Çalışma notları.txt`). 8.3'e sığan adlar tek girdide, küçük harf
  bilgisi NTRes bitlerinde durur; uzunların yanında 8.3 takma adı olur (`INDEX~1.HTM`). Windows ve Linux aynı adları görür
- Arama **büyük/küçük harf duyarsızdır** (ASCII); ad yazıldığı harflerle saklanır
- 256 düğümlük vnode önbelleği (anahtar: üst dizin + ad)
- **Birden çok birim:** en çok 4 (`/disk/fat0`, `/disk/usb0`...); her birimin kilidi ve önbelleği ayrıdır. Diske `blk.c` üzerinden
  ulaşılır: AHCI, ATA ve USB aynı arayüz, MBR / GPT / bölümsüz disk
- **Geciktirilmiş yazma:** FAT ve dizin girdisi dosya kapanınca, en geç 1 saniyede bir ve `umount`/kapatma sırasında yazılır.
  Sıra: veri → FAT → dizin girdisi. Yazma hatası `close()`'tan `EIO` olarak döner
- **Kalabalık klasör:** aramalar kaldıkları yerden sürer; 1500 dosyalı klasör 0,3 saniyede listelenir

### 7.4 `mkfat32.py` — İmaj Üretici

32 MB (65.536 sektör) FAT32 düzeni:

```
Sektör    0        VBR / BPB      (OEM "ZERUXOS ", 512 B/sektör, 1 sektör/cluster)
Sektör    1        FSInfo         (boş alan "bilinmiyor": açan sistem sayar; 0 ve 1'in yedeği 6-7'de)
Sektör   32–543    FAT1           (512 sektör)
Sektör  544–1055   FAT2           (512 sektör)
Sektör 1056+       Veri alanı     (cluster 2 = kök dizin)
```

Açılışta kernel eksik olan şu klasörleri oluşturur:

| Klasör | İçerik |
|---|---|
| `/disk/fat0/users/system/` | oturumdaki kullanıcının klasörü (`$HOME`; kullanıcı adı `$USER` = `system`) |
| `/disk/fat0/users/system/desktop/` | masaüstünde görünen dosyalar |
| `/disk/fat0/users/<ad>/` | `desktop` `documents` `downloads` `music` `pictures` `videos` `data`: hesap açılınca oluşur; Müzik uygulaması `music` klasörünü açar |
| `/disk/fat0/data/<program>/` | programın yalnızca kendisine açık verisi |

Kök dizine eklenenler: `welcome.txt`, `notes.txt`, `index.html`. Sistemin resimleri `/images` klasöründedir: `wallpaper.png`, `aurora.png`, `explorer.png`, `firewall.png`, `terminal.png`, `logo.png`, `taskmgr.png`, `viewer.png`, `music.png`, `video.png`, `settings.png`, `network.png`, `editor.png`, `boot.png`, `shutdown.png`, `restart.png`.

`/BIN` dizinine tüm kullanıcı ELF'leri otomatik eklenir. Disk dolarsa açıklayıcı `RuntimeError` fırlatılır.

---

## 8. Ağ Yığını

### 8.1 Katman Haritası

```
Uygulama   HTTP istemci · DNS · DHCP · Telnet, FTP, HTTP sunucuları (Ring 3)
Soket      BSD API: socket/bind/listen/accept/connect/send/recv/close
Taşıma     TCP (tam durum makinesi)  ·  UDP (port listener)
Ağ         IPv4 · ICMP · ARP (cache + resolve)
Bağlantı   Ethernet II
Sürücü     RTL8168/8111 (öncelikli) → RTL8139 (yedek)
Güvenlik   Firewall — L2/L3/L4 kural motoru, IPv4 akışında devrede
```

### 8.2 Ethernet / ARP / IPv4 / ICMP

Tüm başlıklar `#pragma pack(push,1)` ile bit-tam: `eth_hdr_t` (14 B), `arp_hdr_t` (28 B), `ipv4_hdr_t` (20 B), `icmp_hdr_t` (8 B). `htons/ntohs/htonl/ntohl` ve standart 16-bit one's complement checksum kendi implementasyonudur.

**Soft-IRQ mimarisi (önemli tasarım tercihi):**

```
NIC kesmesi → net_receive_packet()
                 ↓  pushf; cli ile atomik kopyalama
           128 girdilik RX ring buffer
                 ↓
Kernel idle loop → net_poll()  ← IRQ BAĞLAMI DIŞINDA
                 ↓
           ARP (0x0806) / IPv4 (0x0800) işleme
```

Böylece uzun protokol işlemleri kesme içinde kilitlenme yaratmaz.

**Paket yakalama:** 128 paketlik `g_pcap_buffer` halka tamponu, her paket zaman damgalı (`PCAP_MAX_LEN 1514`). `/live/pcap` dosyasından **gerçek Wireshark uyumlu `.pcap`** dosyası indirilebilir (libpcap global header `0xa1b2c3d4`, per-packet header, Ethernet link tipi).

**İstatistikler:** `rx_packets` · `rx_bytes` · `tx_packets` · `tx_bytes` · `rx_dropped`

### 8.3 TCP

**64 soket** (`MAX_TCP_SOCKETS`), her biri için tam TCB.

**11 durumlu durum makinesi:**

```
                  ┌─────────┐
                  │ CLOSED  │
                  └────┬────┘
          passive open │ active open
        ┌──────────────┴──────────────┐
        ▼                             ▼
   ┌────────┐                   ┌──────────┐
   │ LISTEN │                   │ SYN_SENT │
   └───┬────┘                   └────┬─────┘
       │ SYN alındı                  │ SYN+ACK alındı
       ▼                             │
┌──────────────┐                     │
│ SYN_RECEIVED ├─────────────────────┤
└──────┬───────┘      ACK            │
       └─────────────┬───────────────┘
                     ▼
              ┌─────────────┐
              │ ESTABLISHED │
              └──┬───────┬──┘
     close │     │       │     │ FIN alındı
           ▼     │       │     ▼
   ┌────────────┐│       │┌────────────┐
   │ FIN_WAIT_1 ││       ││ CLOSE_WAIT │
   └──────┬─────┘│       │└──────┬─────┘
          ▼      │       │       ▼
   ┌────────────┐│       │┌────────────┐
   │ FIN_WAIT_2 ││       ││  LAST_ACK  │
   └──────┬─────┘│       │└──────┬─────┘
          ▼      ▼       ▼       ▼
     ┌───────────┐  ┌─────────┐  ┌────────┐
     │ TIME_WAIT │  │ CLOSING │  │ CLOSED │
     └─────┬─────┘  └─────────┘  └────────┘
           │ 5 sn MSL
           └──────────► CLOSED
```

**TCB içeriği:**

| Grup | Alanlar |
|---|---|
| Sıra numaraları | `snd_una` · `snd_nxt` · `rcv_nxt` |
| Akış/tıkanıklık | `window` · `snd_wnd` · **`cwnd`** · **`ssthresh`** · `dup_acks` (Fast Retransmit) |
| Opsiyonlar | `rcv_wscale` / `snd_wscale` (Window Scaling) · `mss` |
| Tamponlar | 8 KB RX + 8 KB TX |
| Kuyruklar | `tx_queue` (yeniden iletim) · **`rx_ooo_queue`** (sıra dışı paketler) |
| Sunucu | `backlog` · 16 girdilik SYN kuyruğu · 16 girdilik accept kuyruğu · `parent_socket` |
| Bekleme | `rx_wait_queue` · `tx_wait_queue` · `accept_wait_queue` |
| Zamanlayıcılar | `rto` · `smoothed_rtt` · `retransmit_deadline` · `last_activity_tick` |

**`tcp_send` davranışı:** Gönderim penceresi `min(snd_wnd, cwnd)` ile sınırlanır, veri **1024 baytlık MSS parçalarına** bölünür, son parçaya `PSH` bayrağı konur, RTO `smoothed_rtt * 2` olarak dinamik hesaplanır. Pencere doluysa `wait_event_interruptible()` ile görev bloklanır (`O_NONBLOCK` destekli).

**`tcp_timer_poll()`** (idle loop'tan sürekli çağrılır) üç iş yapar:

| İş | Davranış |
|---|---|
| **Yeniden iletim** | RTO dolan segmentleri tekrar yollar. **5 deneme sonrası RST + soket imhası.** İlk timeout'ta `ssthresh = cwnd/2` (min 1024), `cwnd = 1024` (slow start'a dönüş), **RTO exponential backoff** (×2, maks 60 sn) |
| **Keep-alive** | ESTABLISHED + 10 sn sessizlikte boş ACK |
| **TIME_WAIT** | 5 sn MSL sonrası soket temizliği |

Checksum, IPv4 pseudo-header (`tcp_pseudo_hdr_t`) ile doğru hesaplanır.

### 8.4 UDP / DHCP / DNS

- **UDP** — port bazlı listener kayıt sistemi: `udp_register_listener(port, callback)`
- **DHCP** — client 68 ↔ server 67, magic cookie `0x63825363`, XID doğrulaması, **DISCOVER → OFFER → REQUEST → ACK** akışı, opsiyon ayrıştırma (IP, mask, gateway, DNS)
- **DNS** — `dns_resolve(hostname, out_ip)`, domain label encoding'i, UDP 53 üzerinden sorgu/yanıt

### 8.5 Ağ Yapılandırması

`/disk/fat0/cfg/net.cfg` okunur. **Dosya yoksa adres DHCP'den istenir.** Sabit adres için:

```ini
DHCP=0
IP=192.168.1.50
MASK=255.255.255.0
GW=192.168.1.1
DNS=192.168.1.1
```

`GW` boşsa yalnızca yerel ağ, `DNS` boşsa ağ geçidi kullanılır. Geçersiz sabit adres (ağ ya da yayın adresi, kesintili maske, başka
ağdaki geçit) uygulanmaz: loga yazılır ve DHCP kullanılır. Dosyayı değiştirmenin üç yolu vardır, üçü de aynıdır: Ayarlar → Ağ →
*Adresi değiştir*, `config net.ip 192.168.1.50` … `config net.mode static`, ya da dosyayı düzenleyip `service network restart`.

### 8.6 Güvenlik Duvarı

```c
typedef struct {
    bool           active;
    fw_action_t    action;      /* DROP · ALLOW · LOG */
    fw_direction_t direction;   /* IN · OUT · BOTH */
    uint32_t       src_ip, src_mask;     /* CIDR */
    uint8_t        src_mac[6];
    bool           mac_filter_active;
    uint8_t        protocol;    /* 0=ANY · 1=ICMP · 6=TCP · 17=UDP */
    uint16_t       port_min, port_max;
    char           name[32];
    uint32_t       hit_count;
} fw_rule_t;
```

**64 kural**, varsayılan politika `ALLOW` (değiştirilebilir). İstatistikler: `total_in/out`, `dropped_in/out`, `allowed_in/out`, `logged_count`.

Varsayılan `DROP` iken açık bağlantıların ve ZeruX'un kendi isteklerinin yanıtları geçer; açık kurallar her pakete uygulanır. Parçalanmış IP paketleri atılır. Kurallar `/disk/fat0/cfg/firewall.cfg` dosyasında saklanır ve açılışta ağdan önce yüklenir.

Yönetim iki kanaldan yapılabilir: **GUI penceresi** (`user_apps/apps/firewall/`) ve **shell komutu** (`firewall`, telnet üzerinden de).

### 8.7 Ağ Sürücüleri

- **RTL8139** — PCI keşfi, 8 KB+16 RX ring, TX slot rotasyonu, IRQ handler
- **RTL8168/8111** — descriptor tabanlı modern NIC. `rtl8168_init()` başarısız olursa kernel otomatik olarak 8139'a düşer; `net_init()` hangisinin aktif olduğunu raporlar

---

## 9. Grafik Altyapısı

### 9.1 Katmanlı Akış

```
Uygulama pencereleri (terminal · explorer · browser · firewall · taskmgr)
        │  her biri kendi gfx_surface_t içeriğine çizer
        ▼
compositor_compose()   — hasar (damage) hesabı, z-order, duvar kağıdı, taskbar
        ▼
gfx2d                  — surface üzerinde 2D primitifler
        ▼
g_vbe_shadow[1024*768] — 3 MB shadow buffer (BSS'te statik)
        ▼
vbe_refresh_screen() / fb_present()   — SADECE kirli dikdörtgenler
        ▼
VRAM (Lineer Framebuffer, PCI BAR)
```

### 9.2 VBE

Mod bilgisi bootloader'dan `boot_info_t` ile gelir (çalışma anı için BGA portları `0x1CE`/`0x1D0` de tanımlıdır). LFB fiziksel adresi **sayfa sayfa identity map** edilir çünkü genel identity map yalnızca RAM'i kapsar, BAR0 çok daha yukarıdadır. İşlemcide PAT varsa sayfalar **write-combining** eşlenir.

**Hızlandırma:** `rep stosl` (`vbe_stosl`) ve `rep movsl` (`vbe_movsl`) inline assembly.

**Primitifler:** `put_pixel` · `fill_rect` · `draw_rect` · **Bresenham** `draw_line` · `draw_char`/`draw_string` (8×16 bitmap font).

**Pitch farkı doğru ele alınır:** shadow buffer `width` stride'ında, VRAM `pitch` stride'ında — satır satır kopyalama yapılır.

### 9.3 Surface Soyutlaması

```c
typedef struct {
    uint32_t *pixels;       /* row-major 32bpp, 0xAARRGGBB (AA yalnızca resimlerde) */
    uint32_t  width, height, pitch;
    bool      owns_memory;
    int32_t   clip_x, clip_y, clip_w, clip_h;   /* her çizimde uygulanır */
    bool      is_dirty;
    int32_t   dirty_x0, dirty_y0, dirty_x1, dirty_y1;   /* otomatik takip */
} gfx_surface_t;
```

`surface_wrap()` ile sahiplenmeyen görünüm oluşturulur — ekran surface'i shadow buffer'ın üstüne bu şekilde wrap edilir.

### 9.4 gfx2d Çizim Kütüphanesi

| Grup | Fonksiyonlar |
|---|---|
| Temel | `gfx_put_pixel` · `gfx_draw_line` · `gfx_draw_rect` · `gfx_fill_rect` |
| Daire | `gfx_draw_circle` · `gfx_fill_circle` |
| Yuvarlatılmış | `gfx_draw_round_rect` · `gfx_fill_round_rect` |
| Metin | `gfx_draw_char` · `gfx_draw_text` · `gfx_draw_text_over` (saydam zemin) |
| Blit | `gfx_blit` · `gfx_blit_alpha` (sabit alfa harmanlama) |
| Gradyan | `gfx_gradient_rect` (dikey/yatay) |
| Ölçekleme | `gfx_stretch_blit` (nearest-neighbor, FPU'suz, piksel başına alfa) |
| Desen | `gfx_fill_hatched` — GDI tarzı: HORIZONTAL · VERTICAL · FDIAGONAL · BDIAGONAL · CROSS · DIAGCROSS |

### 9.5 Kirli Dikdörtgen Sistemi

- Maksimum **64 ayrık dikdörtgen**; aşılırsa otomatik "tam ekran" moduna düşer
- API: `dirty_mark(x,y,w,h)` · `dirty_mark_all()` · `dirty_is_full_screen()` · `dirty_count()` · `dirty_get(i)` · `dirty_reset()`
- **Mouse imleci kendi hasarını kendi işaretler:** `vbe_refresh_screen()` içinde imlecin hem eski hem yeni 12×18 ayak izi kirli işaretlenir (üst katmanlar imlecin hareketini bilmez)
- **Hiçbir şey değişmemişse VRAM'e tek bayt bile yazılmaz**

### 9.6 Kompozitör

**Hasar listesi (en çok 16 dikdörtgen):** Taşınan veya boyutlanan pencerenin hem eski hem yeni yeri, değişen içeriğin kendi kirli bölgesi ve kapanan pencerelerin eski yeri eklenir. Değen dikdörtgenler birleşir, uzak olanlar ayrı ayrı çizilir.

Hasar yoksa fonksiyon hiçbir şey yapmadan döner.

**Hasar varsa çizim sırası:**

```
her dikdörtgen için: clip ayarla
→ masaüstü penceresi bölgeyi kaplamıyorsa düz zemin rengi
→ z-order'a göre ARKADAN ÖNE pencereler   ← occlusion doğru kalır
```

Duvar kağıdı, simgeler, dock ve üst çubuk da birer penceredir (en alt ve en üst katman); kernel onları tanımaz.
Masaüstü programı ilk penceresini açana kadar (en çok 10 sn) açılış resmi ekranda kalır.

**Pencere dekorasyonu:** başlık çubuğu (odaklıyken mavi geçiş, odaksızken `THEME_PANEL`), maximize butonu, kırmızı kapatma butonu (X çizgileriyle), 1 px kenarlık.

### 9.7 Pencere Yöneticisi

```c
struct window {
    int32_t  id, x, y, w, h;
    char     title[64];
    gfx_surface_t *content;         /* client alanı: w × (h - 24) */
    bool     visible, focused, dirty, maximized;
    int32_t  orig_x, orig_y, orig_w, orig_h;
    void    *app_data;
    wm_key_handler_t     on_key;
    wm_click_handler_t   on_click;
    wm_destroy_handler_t on_destroy;
    wm_update_handler_t  on_update;   /* kare başına */
    wm_resize_handler_t  on_resize;
};
```

**24 pencere** (`WM_MAX_WINDOWS`), başlık çubuğu 24 px, başlık maks 64 karakter. Z-order ayrı bir dizide tutulur.

**`wm_update()` her karede:**

```
1. Bekleyen kapatma ve boyutlandırma istekleri uygulanır
2. Yeni mouse-down ise hit-test:
     kapatma butonu → wm_destroy_window()
     maximize butonu → wm_toggle_maximize()
     başlık çubuğu   → sürükleme başlat (offset sakla)
     içerik alanı    → on_click(pencere-yerel koordinatlar)
3. Sürükleme sürüyorsa → wm_move_window()
4. Klavye: bekleyen tüm karakterler odaklı pencerenin on_key'ine
           (odak yoksa kuyruk yine boşaltılır — tuş birikmesin)
5. Tüm pencerelerin on_update callback'leri
```

`wm_toggle_maximize` eski geometriyi saklar, ekran boyu çubukların ayırdığı yeri (`wm_work_area`: üst çubuk; dock yer ayırmaz, pencere gelince gizlenir) hesaba katar, **content surface'i yeni boyutta yeniden yaratır** ve `on_resize` tetikler.

### 9.8 Görüntü Çözücüler

- **PNG** — sıfırdan yazılmış **DEFLATE/zlib inflate** implementasyonu (`inflate.c`, 261 satır) + PNG chunk ayrıştırma + filter reversal (`png.c`, 259 satır). `png_load(path)` doğrudan VFS'ten okuyup `gfx_surface_t*` döndürür
- **BMP** — `drivers/bmp.c`

### 9.9 Masaüstü Ortamı

**Tema:** bütün renkler `kernel/include/theme.h` dosyasındadır ve logodan (`assets/zerux_logo.png`) alınmıştır.

| Öğe | Renk |
|---|---|
| Görev çubuğu, terminal | `0x06101C` |
| Pencere içi | `0x0B1A2B` |
| Panel | `0x10233B` |
| Düğme | `0x1C3F5E` |
| Kenarlık | `0x2A5C80` |
| Vurgu | `0x35B4E6` · `0x6FF3FA` |
| Metin / sönük metin | `0xE4EEF7` · `0x8FA9C0` |
| Başarı / uyarı / hata | `0x3DDC97` · `0xFFC857` · `0xFF6B81` |

Görseller: `assets/zerux_duvar_kagidi.png`, `zerux_acilis.png` (1024×768), `zerux_logo.png`, `zerux_terminal.png`, `zerux_gorevler.png`, `zerux_duzenleyici.png`.

**Masaüstü** ayrı bir programdır: `user_apps/apps/desktop/` → `/bin/desktop.elf`. Giriş ekranı (`login.elf`) oturum açılınca başlatır; çökerse
yeniden açılır, açık pencereler etkilenmez.

- **Dock** (altta): Dosyalar · Aurora · Metin Düzenleyici · Terminal · Resimler · Müzik · Video · Güvenlik duvarı · Görev Yöneticisi · Ayarlar. Tık açar, öne getirir ya da
  küçültür; açık programın altında nokta vardır. Sağ tık: yeni pencere. Üstüne bırakılan dosya o programla açılır
  (Dosyalar, Aurora, Metin Düzenleyici, Resimler, Müzik, Video).
- **Üst çubuk:** logo (bütün pencereleri küçült / geri getir), bildirim çanı, açık pencereler, kullanıcı, ağ ve ses simgeleri, saat, yeniden başlat, kapat.
  Ağ ve ses simgesine sol tık paneli, sağ tık Ayarlar'ı açar; ses simgesinin üstünde tekerlek düzeyi değiştirir.
  Kullanıcı simgesi: hesap ayarları ve *Oturumu kapat*. Son ikisi 3 sn içinde ikinci bir tık ister.
- **Simgeler:** kullanıcının `desktop` klasörünün (`/disk/fat0/users/system/desktop`) içeriği ve "Disk". Tek tık seçer, Ctrl+tık ekler, boş alanda sürüklemek alan
  seçer, çift tık açar. Sürüklenen simgeler ızgaraya oturur; klasörün üstüne bırakılırsa içine taşınır (aynı ad varsa ezmez).
  Yerler `/disk/fat0/data/desktop/icons.cfg` dosyasındadır.
- **Sağ tık:** yeni klasör, yeni metin dosyası, yapıştır, sırala; simgede aç, düzenle, kopyala, kes, yeniden adlandır, sil, özellikler.
- **Tuşlar:** oklar, Enter, F2, Delete, F5, Ctrl+A/C/X/V, Esc. Pano Dosya Gezgini ile ortaktır.
- **Bildirimler:** USB aygıtı takılıp çıkınca, bir program çökünce, ağ kablosu çıkınca, bellek azalınca ya da işlemci çok ısınınca sol üstte 5 saniye
  görünür ve sesi çalar. Çana tıklayınca son 32 bildirim ve takılı USB bellekler listelenir; bellekler oradan **Çıkar** ile ayrılır.
- **Ekran görüntüsü:** PrtSc bütün ekranı, Alt+PrtSc öndeki pencereyi kullanıcının `pictures` klasörüne PNG olarak kaydeder
  (`screenshot-yıl-ay-gün-saat.png`). Giriş ekranında çalışmaz; başka programlar ekranı okuyamaz (`ZX_CAP_UI_SYSTEM`).

### 9.10 GUI Uygulamaları

Kernel'de uygulama yoktur. Hepsi ayrı programdır (`user_apps/apps/`, arayüz kütüphanesi `libzui`):

| Uygulama | Program | Kendi testi |
|---|---|---|
| Ağ Durumu paneli | `/bin/netpanel.elf` | `netpanel test` |
| Ayarlar | `/bin/settings.elf` | `settings test` |
| Aurora tarayıcı | `/bin/aurora.elf` | `aurora test` |
| Dosya Gezgini | `/bin/explorer.elf` | `explorer test` |
| Güvenlik Duvarı | `/bin/firewall.elf` | `firewall test` |
| Giriş ekranı | `/bin/login.elf` | `login test` |
| Görev Yöneticisi | `/bin/taskmgr.elf` | `taskmgr test` |
| Masaüstü | `/bin/desktop.elf` | `desktop test` |
| Metin Düzenleyici | `/bin/editor.elf` | `editor test` |
| Müzik | `/bin/music.elf` | `music test` |
| Resim Görüntüleyici | `/bin/viewer.elf` | `viewer test` |
| Ses paneli | `/bin/soundpanel.elf` | `soundpanel test` |
| Terminal | `/bin/terminal.elf` | `terminal test` |
| Video | `/bin/video.elf` | `video test` |

Gezgin `.PNG` ve `.BMP` dosyalarını Resim Görüntüleyici ile, `.MP3` ve `.WAV` dosyalarını Müzik ile, `.AVI` dosyalarını Video ile, `.HTM` dosyalarını Aurora ile, metin dosyalarını (`txt md log cfg ini csv json css js c h asm s py rs sh`) Metin Düzenleyici ile açar. Aynı kural masaüstünde de geçerlidir (`user_apps/libc/files.c`). Başka uzantılar sağ tık → **Düzenle** ile düzenleyicide açılır.

**Ayarlar** (`settings [network|sound|users|remote|devices|security|language]`): *Ağ* bağlantı bilgilerini gösterir, otomatik ya da sabit adres ayarlar, bağlantıyı sınar. *Ses* genel düzeyi
ve sessizi değiştirir; kartın bulunup bulunmadığını, jakların takılı olup olmadığını ve ses çalan programları gösterir. *Kullanıcılar*
hesapları yönetir (9.11). *Aygıtlar* diskleri, USB aygıtlarını, ses ve ağ kartını listeler; USB belleği güvenle çıkarır. Yeni bölüm eklemek için `user_apps/apps/settings/settings.h` yeterlidir.

**Müzik** (`music [dosya]`): klasördeki parçaları listeler, bitince sıradakine geçer. Boşluk duraklatır, sol/sağ 5 sn sarar, yukarı/aşağı
ses düzeyi, PgUp/PgDn önceki/sonraki. MP3 süresi tahminidir (`~`). Konsoldan: `play dosya.mp3 [0-100]`.

**Video** (`video [dosya.avi]`): AVI içinde MJPEG görüntü, PCM ya da MP3 ses. Boşluk duraklatır, sol/sağ 5 sn sarar, yukarı/aşağı ses, F ya da çift
tık tam ekran, Esc geri. Görüntü sese göre ilerler; bilgisayar yetişemezse kare atlanır, ses kesilmez. `video speed dosya.avi` saniyede kaç kare
açılabildiğini ölçer. Başka biçimler (MP4, MKV, WebM) önce bir bilgisayarda çevrilir:
`ffmpeg -i film.mp4 -vf scale=640:-2 -c:v mjpeg -q:v 4 -c:a libmp3lame film.avi`. Büyük videolar USB bellekten oynatılır (en çok 2 GB);
küçükleri imaja koymak için: `make run VIDEO="film.avi"`.

**Terminal**: Tab komut, program ve dosya adını tamamlar; birden çok aday varsa listeler (`cd` için yalnızca klasörler). Son 1000 satır saklanır:
tekerlek, PgUp/PgDn ya da sağdaki çubuk kaydırır, yeni çıktı gelse de okunan yer kaymaz. ↑/↓ son 64 komut, Ctrl+C durdurur, Ctrl+D girdiyi bitirir.

**Metin Düzenleyici** (`editor [dosya]`): Ctrl+N yeni, O aç, S kaydet, Shift+S farklı kaydet, Z / Y geri al / yinele, X / C / V, A tümü,
F bul (F3 sonraki, Shift+F3 önceki), G satıra git. Shift+oklar ve fare sürüklemesi seçer, çift tık sözcüğü seçer. En çok 1 MB; ikili
dosyayı açmaz. Windows satır sonu ve BOM korunur. Kaydederken önce `<ad>~` yazılır, sonra yerine konur. `bin` ve `cfg` dosyaları
okunur ama kaydedilemez (`ZX_CAP_SYSFILES` yetkisi yoktur).

### 9.11 Hesaplar ve Ayar Dosyaları

Üç tür hesap vardır; sınırları kernel uygular:

| Tür | Yapabildiği |
|---|---|
| `system` | Tektir, silinemez. Her şey |
| `yonetici` | Oturumu standart hesapla **aynı** sınırlardadır; farkı, kendi parolasıyla `sudo` kullanabilmesidir |
| `kullanici` (standart) | Kendi klasörü (`/disk/fat0/users/<ad>`), kendi parolası, ses düzeyi, bilgisayarı kapatma. `sudo` ona parola bile sormaz |

**system'e geçiş yalnızca `sudo` iledir:**

```
ayse@zerux:~$ sudo config user add veli     tek komut (program ya da kernel komutu)
ayse@zerux:~$ su                                system terminali açar (sudo -s)
ayse@zerux:~$ whoami                            oturumun hesabı;  hostname: makinenin adı
ayse@zerux:~$ ls -l /disk/fat0/bin              izinler ve sahipleri
```

Ayarlar'da aynı işi soldaki *Yönetici olarak* düğmesi görür.

- Yalnızca `system` varsa ve parolası yoksa masaüstü doğrudan açılır. İkinci hesap ancak `system` hesabına parola konunca açılabilir.
- Parolalı bir yönetici varsa `system` giriş ekranında görünmez; telnet ve FTP ile de giremez.
- Beş yanlış paroladan sonra o hesap 5, 10, 20, 40, 60 saniye bekletilir. Sayaç kernel'dedir ve giriş ekranı, telnet, FTP, `sudo` için ortaktır.
- Oturum kapanınca o hesabın programları da kapanır. Parolalar tuzlu PBKDF2-HMAC-SHA256 özeti olarak saklanır; özeti hesabın kendisi bile okuyamaz.

| | Okuma | Yazma | Çalıştırma |
|---|---|---|---|
| `users/<ad>` | yalnızca sahibi | yalnızca sahibi | yalnızca sahibi, yetkisiz |
| `bin` | herkes | system | herkes; servisler (`init`, `login`, `httpd`, `ftpd`) yalnızca system |
| `cfg` | hesap listesi, tema, ses, ağ, uzak, giriş ve makine adı dosyaları | system | - |
| `cfg/parola`, `var` (loglar), öteki `cfg` dosyaları | system | system | - |
| diskin geri kalanı | herkes | system | system |
| USB bellek | herkes | herkes | hiç kimse |

FAT32'de izin bitinin yeri yoktur: `rwx` ve SUID (`s`) bitleri kernel'in tablosundan hesaplanır, `chmod` yoktur. SUID yalnızca `bin/sudo.elf` dosyasındadır;
kopyası ya da aynı adlı başka bir dosya güç kazanmaz.

**Her ayar bir dosyadır.** Ayarlar uygulaması ile `config` komutu aynı dosyaları aynı kodla (`libsysinfo`, `libhesap`) değiştirir:

```
config                              bütün ayarlar, değerleri ve dosyaları
config sound.volume 40              cfg/sound.cfg    (yalnızca şimdilik: echo volume 40 > /live/sound)
config net.mode static|auto         cfg/net.cfg
config remote.telnet yes|no         cfg/uzak.cfg     (remote.ftp de böyle; açık oturumlar da kapanır)
config hostname zerux               cfg/hostname.cfg (istemde görünür)
config console.password yes         cfg/console.cfg: seri konsol system parolasını sorar
config login.auto system|-          cfg/giris.cfg    (açılışta parola sormadan açılacak hesap; yalnızca system değiştirir)
config user                         cfg/users.cfg    (hesaplar)
config user add ali [admin]
config user password ali            cfg/parola/ali   (yazılan görünmez; boş parola kaldırır, system ve yönetici parolasız kalamaz)
config user type ali admin
config user del ali                 users/ali klasörü yerinde kalır
config language en|tr               cfg/lang.cfg     (arayüz dili)
```

0.2'deki Türkçe adlar hâlâ çalışır: `ayar ses.duzey 40`, `ayar kullanici ekle ali`, `evet`, `servis durdur ftpd`. Program adları da değişti
(`ayar servis olay ses muzik resim agpanel sespanel` → `config service events play music viewer netpanel soundpanel`); eskisi yazılınca yenisi açılır.

**Dil.** Arayüz varsayılan olarak İngilizcedir; *Settings > Language* ya da `config language tr` bütün sistemi Türkçe yapar. Sonradan
açılan programlar hemen, masaüstü oturum kapanıp açılınca değişir. Tek komut için: `env LANG=tr ls /yok`. Kernel iletileri, servis kayıtları ve
FTP yanıtları hep İngilizcedir. Kaynakta metin `tr("Open")` biçimindedir, Türkçesi `user_apps/lang/tr.txt` içindedir; çevirisi unutulan
metin imaj oluşurken hata verir (`tools/check_lang.py`). Yeni dil: aynı biçimde bir dosya ve `user_apps/libc/lang.c` içindeki `LANGS` tablosuna bir satır.

Parola unutulursa: seri konsolda (UART) `rm /disk/fat0/cfg/parola/system`, sonra `config user password system`. Seri bağlantı yoksa disk başka bir
bilgisayara takılıp aynı dosya silinir; ikinci hesap varken parolasız `system` açılmadığı için `cfg/users.cfg` de silinmelidir.

Seri konsol (UART) varsayılan olarak parola sormaz. *Ayarlar > Güvenlik* ya da `config console.password yes` açınca `system` parolasını ister;
10 dakika boş kalınca ya da `lock` yazınca yeniden kilitlenir. Bu ayarı yalnızca `system` değiştirir. Konsol kilitliyken yukarıdaki kurtarma yolu
için disk başka bir bilgisayara takılmalıdır. Kernel log satırları kilitliyken de görünür.

> **Sınırı:** disk şifreli değildir. Bilgisayara ya da diske elle ulaşabilen biri hesapları aşabilir.
> FTP servisi diskin kök dizinini açar: parolasını bilen yönetici oraya `sudo` olmadan dosya koyabilir.

---

### 9.12 C Derleyicisi (`cc`)

`cc program.c` doğrudan çalışan `program.elf` üretir; ayrı assembler, linker ya da kütüphane dosyası yoktur (`user_apps/apps/cc/`).
Örnekler `documents` klasöründedir: `hello.c`, `guess.c`.

| Var | `int` (`long` aynı), `char`, `float`, `void`, işaretçi, çok boyutlu dizi, ilk değerler, genel ve yerel değişkenler |
|---|---|
| Deyimler | `if` / `else`, `for`, `while`, `do`, `switch`, `break`, `continue`, `return`, işlevler (özyineleme, prototip) |
| İşleçler | C'dekilerin hepsi: `+ - * / %`, karşılaştırma, `&& \|\| !`, bit işlemleri, `+=` ailesi, `++ --`, `? :`, `sizeof`, tür dönüşümü |
| Önişlemci | parametresiz `#define`; `#include <...>` yok sayılır, aşağıdaki işlevler hazır gelir |
| İşlevler | `printf sprintf scanf puts putchar getchar fgets`, `strlen strcpy strcat strcmp atoi atof`, `isdigit isalpha isspace toupper tolower`, `abs rand srand time malloc free exit`, `sqrt sin cos fabs`, `sleep(ms)` |
| **Yok** | `struct`, `double`, `unsigned`, `short`, `enum`, `typedef`, `goto`, işlev işaretçisi, birden çok kaynak dosya, dosya açma |

- `cc -m32 program.c` 32 bit, `cc -m64 program.c` 64 bit program üretir; seçenek en başa yazılır. Yazılmazsa çalıştığı sistemin türü üretilir.
  Öteki tür burada **çalışmaz** (64 bit kernel 32 bit program açmaz, tersi de öyle): dosya o sisteme kopyalanır, `-r` de bunu söyleyip durur.
  `int` ve `float` ikisinde de 32 bittir, işaretçi 4 ya da 8 bayttır: işaretçiyi `int` içinde saklayan program 64 bitte bozulur.
- İlk hatada durur ve satırını yazar: `hello.c:12: error: ';' expected`. Hatalı kaynaktan program dosyası oluşmaz.
- Üretilen programın **hiçbir yetkisi yoktur**: dosyaları okur ama diske yazamaz, ağ ve hesap ayarlarına dokunamaz.
- Bir işlevin yerel değişkenleri en çok 16 KB olabilir: büyük dizileri işlevin dışında tanımlayın. `free` bir şey yapmaz; bellek program bitince geri verilir.
- `float` 32 bittir (yaklaşık 7 basamak). Kod en iyilenmez.
- `cc test` kendi testlerini çalıştırır.

## 10. Sürücüler

| Sürücü | Dosya | Detay |
|---|---|---|
| **PIT Timer** | `timer.c` | 100 Hz (10 ms). Zamanlayıcı IRQ0'ı devraldığı için tick artırımını `timer_increment_tick()` yapar |
| **PS/2 Klavye** | `keyboard.c` | IRQ1, Türkçe Q (varsayılan) ve ABD düzeni, AltGr, sayı takımı, Num/Caps Lock ışıkları. `boot.cfg`: `keyboard=trq\|us`, komut: `keymap` |
| **PS/2 Mouse** | `mouse.c` | IRQ12, `mouse_x/mouse_y/mouse_left_btn` globalleri; tekerlek (IntelliMouse, 4 baytlık paket) |
| **USB** | `usb.c` · `ehci.c` · `uhci.c` · `usb_hub.c` · `usb_msc.c` · `usb_hid.c` | Aşağıda ayrıntılı |
| **Blok katmanı** | `blk.c` | AHCI, ATA ve USB için ortak okuma/yazma/boşaltma, MBR ve GPT bölüm tablosu |
| **Diskler** | `disk.c` | Diskleri tarar, BIOS'un açtığı diski imzası ve bölüm tablosuyla bulup `/disk/fat0` yapar |
| **AHCI (SATA)** | `ahci.c` | DMA, LBA48, BIOS'tan devralma, hatada yeniden deneme, bağlantı sıfırlandıysa aynı disk mi denetimi |
| **ATA/IDE** | `ata.c` | PIO modu, IDENTIFY (0xEC), BSY/DRQ timeout'lu bekleme, floating bus tespiti (0xFF) |
| **HD Audio** | `hda.c` · `hda_codec.c` · `pcm.c` | Yalnızca çalma: 48 kHz, 16 bit, stereo. Aşağıda ayrıntılı |
| **PCI** | `pci.c` | `0xCF8`/`0xCFC` konfigürasyon alanı, 32 cihaz tablosu, sınıf bazlı arama |
| **RTC** | `rtc.c` | CMOS'tan gerçek tarih/saat, taskbar saatini besler |
| **Serial (COM1)** | `serial.c` | 38400 baud 8N1, kendi `serial_printf`'i (`%s %d %u %x %p %b`) |
| **klog** | `klog.c` | Halka tampon kernel log'u, **her 5 saniyede diske flush** (bare-metal debug) |
| **VGA metin** | `include/vga.h` | `0xB8000`, renk attribute'ları, panic ekranı ve durum çubuğu için korunmuş |

### 10.1 USB Yığını

```
usb_hub.c   usb_msc.c → blk.c → fat32.c   usb_hid.c → keyboard / mouse      sınıf sürücüleri
                      usb.c                                                 cihaz ağacı, tanıma, takma/çıkarma
              ehci.c          uhci.c                                        denetleyiciler
```

- **EHCI (USB 2.0):** 480 Mb/s. Doğrudan takılan yavaş aygıt eşlikçi UHCI'ye bırakılır; hızlı hub'ın arkasındaki yavaş aygıta
  (H55'te klavye ve fare) split aktarımla ulaşılır
- **UHCI (USB 1.1):** 12 ve 1,5 Mb/s
- **Hub:** iç içe en çok 5; takma ve çıkarma çalışırken algılanır
- **Bellek:** ilk FAT32 bölümü `/disk/usb0`, `usb1`... olarak bağlanır. Çıkarmadan önce `eject`, bildirim listesinde ya da Ayarlar > Aygıtlar'da **Çıkar**, gezginde
  sağ tık → *Güvenle çıkar*. Ayırmadan çekilirse açık dosyalar `EIO` alır, sistem çalışmayı sürdürür; son yazılanlar kaybolabilir
- **Fare:** rapor tanımı okunur, tekerlek ve 12/16 bit hareket buradan bulunur; tanım anlaşılmazsa tekerleksiz boot protokolü
- **Klavye:** boot protokolü. Tuşlar PS/2 klavyeyle aynı yoldan geçer: Türkçe Q, kısayollar ve ışıklar aynıdır
- Kesme kullanılmaz; aktarımın bitişi yoklanır, uzun sürerse görev uyur

`lsusb` aygıtları, `mount` bağlı diskleri gösterir. Sorun çıkarsa `cfg/boot.cfg` içine `usb=0` yazmak USB'yi bütünüyle kapatır;
klavye ve fareyi o zaman BIOS'un PS/2 öykünmesi sürdürür ("Legacy USB" açık olmalı).

### 10.2 Ses

```
play · music →  libsound (WAV/MP3 çözme, hız çevirme, karıştırma)      program
                    write()                                            sistem çağrısı 61
                pcm.c → hda.c → hda_codec.c                            kernel: hazır örnekleri karta taşır
```

- Bozuk bir MP3 yalnızca onu açan programı etkiler; kernel ses dosyası görmez
- Aynı anda 8 program çalabilir; sesleri sürücünün halkasında toplanır, taşan örnek sınırda kalır. Müzik çalarken sistem sesleri de duyulur
- Program geç kalırsa eski ses yinelenmez, kısa bir sessizlik duyulur
- Sistem sesleri dosya değildir, hesapla üretilir: açılış (`services.cfg` içindeki `sound` satırı; istemiyorsanız `never`), kapanış, hata
- Genel ses düzeyi sürücüde uygulanır, bütün programları etkiler ve `cfg/sound.cfg` içinde saklanır. Değiştirmek `ZX_CAP_SOUND` ister
- `sound` bulunan çıkışları gösterir, `sound 50`, `sound mute`, `sound unmute` düzeyi değiştirir, `sound all` kartın bütün parçalarını döker. Aynı döküm açılışta ve ses çalarken kendiliğinden `var/log/sound.log` dosyasına yazılır; dosya, disk başka bir bilgisayara takılınca oradan okunabilir. `boot.cfg` içinde `sound=0` sesi bütünüyle kapatır

---

### 10.3 Diskteki loglar (`var/log`)

Seri portu izlenmeyen bir makinede her şey diskten okunabilir: disk ya da USB bellek başka bir bilgisayara takılır, `var/log` klasörü alınır.

| Dosya | İçerik |
|---|---|
| `boot.log` | Bu açılışın bütün kernel satırları (ekrana basılmayan DEBUG dahil), kesintisiz; en geç 2 saniyede bir diske iner |
| `boot-1.log` … `boot-9.log` | Önceki açılışlar, en yenisi 1. Bir dosya 1 MB'a varınca da yenisine geçilir |
| `hardware.log` | Açılıştan 20 sn sonra: sürüm, bellek, PCI, USB, diskler, ağ |
| `sound.log` | Ses kartının dökümü: açılışta ve ses çalarken; önceki açılışlarınki de durur (256 KB'a kadar) |
| `test.log`, `test-old.log` | `testall` çıktısı ve bir önceki koşu |

Makine panik verir, donar ya da reset düğmesiyle kapatılırsa diske inmemiş son satırlar (en çok 16 KB, panik raporu dahil) RAM'den kurtarılıp
o oturumun dosyasına eklenir. Bunun için makine **fişi çekilmeden**, reset düğmesiyle yeniden başlatılmalıdır; BIOS belleği siliyorsa satırlar yine kaybolur.

---

## 11. Shell

### 11.1 Mimari

```
shell_core.c      REPL döngüsü (kendi kernel thread'i), geçmiş, ANSI parser
shell_parser.c    shell_tokenize() — cmdline → argc/argv
shell_dispatch.c  Merkezi komut kayıt tablosu + /BIN fallback
commands/cmd_*.c  Komut gövdeleri (sys · task · fs · net)
```

### 11.2 Komut Handler İmzası

```c
typedef int (*cmd_handler_t)(int argc, char **argv, char *out_buf, uint32_t out_max);
```

`out_buf == NULL` → çıktı `serial_printf`'e; doluysa buffer'a yazılır.

> **Bu ikili mod sayesinde aynı komut kodu hem seri terminal, hem GUI terminali, hem de telnet oturumu (`/live/ctl`) tarafından kullanılabilir.**

Limitler: `SHELL_MAX_ARGS 32` · `SHELL_MAX_LINE 256`

### 11.3 Komut Listesi (30 komut)

#### Sistem

| Komut | Kullanım | İşlev |
|---|---|---|
| `help` | `help` | Tüm komutları ve açıklamalarını listeler |
| `clear` | `clear` | Ekranı temizler |
| `echo` | `echo <metin...>` | Argümanları basar |
| `version` | `version` | OS sürümünü yazar |
| `date` | `date` | CMOS/RTC tarih-saati |
| `dmesg` | `dmesg [boot]` | Son log satırları; `boot`: açılışın satırları |
| `reboot` | `reboot` | 8042 üzerinden reset (`outb(0x64, 0xFE)`) |
| `shutdown` | `shutdown` | ACPI: `outw(0x604, 0x2000)` + `outw(0xB004, 0x2000)` |

#### Görev ve Servis

| Komut | Kullanım | İşlev |
|---|---|---|
| `ps` | `ps` | `/live/tasks` procfs düğümünü okur |
| `meminfo` | `meminfo` | `/live/meminfo` — PMM/VMM/heap kullanımı |
| `service` | `service <ad> <eylem>` | `network restart` · `desktop start` · `desktop stop` |

> `ps` ve `meminfo`'nun kernel API'si yerine **procfs dosyalarını okuması** Unix felsefesine sadık bir tercihtir.

#### Dosya Sistemi

| Komut | Kullanım | İşlev |
|---|---|---|
| `pwd` | `pwd` | Mevcut çalışma dizini |
| `cd` | `cd <yol>` | `resolve_path()` ile normalize ederek değiştirir |
| `ls` | `ls [yol]` | VFS `readdir` ile dizin listesi |
| `cat` | `cat <yol>` | Dosya içeriği |
| `mkdir` | `mkdir <dizin>` | FAT32'de dizin, userfs'te RAM düğümü |
| `touch` | `touch <dosya>` | Boş dosya |
| `rm` | `rm <dosya>` | Dosya/dizin siler |
| `edit` | `edit <dosya>` | Terminal içi metin editörü *(interaktif — telnet'te çalışmaz)* |
| `cp` | `cp <kaynak> <hedef>` | Dosya kopyalar (program: `cp.elf`) |
| `mount` | `mount` | Bağlı diskler |
| `umount` | `umount /disk/usb0` | USB belleği güvenle ayırır; açık dosya varsa reddeder |
| `eject` | `eject`, `eject usb0` | Tek takılı belleği ya da adı verileni güvenle çıkarır |
| `lsusb` | `lsusb` | USB aygıtları: denetleyici, port, hız, sürücü |
| `sound` | `sound [all\|0-100\|mute\|unmute]` | Ses düzeyi ve aygıtı: çıkışlar, çalınan süre, gecikmeler |
| `lspci` | `lspci` | PCI cihaz dökümü (`ls-pci` de aynı) |
| `lsblk` | `lsblk` | SATA/IDE diskler, bölümleri ve dosya sistemleri |
| `run` | `run <yol>` | `run /disk/fat0/bin/hello.elf` |

CWD yardımcıları: `path_join()` · `resolve_path()` · `is_fat32_cwd()` · `is_user_cwd()` · `fat32_cwd_cluster()` — shell hem FAT32 hem userfs bağlamını ayırt eder.

#### Ağ

| Komut | Kullanım | İşlev |
|---|---|---|
| `ifconfig` | `ifconfig` | IP, MAC, gateway, netmask |
| `dhcp` | `dhcp` | `dhcp_discover()` tetikler |
| `ping` | `ping <ip\|host> [sayı]` | ICMP echo (varsayılan 4 paket); hostname verilirse DNS çözer, `127.0.0.1` ve kendi adresi loopback ile yanıtlanır |
| `ss` | `ss` | Dinleyen portlar ve bağlantılar: hangi program (pid) ve hangi kullanıcı |
| `who` | `who` | Kim bağlı: bilgisayarın başındaki, telnet ve FTP oturumları, adresleriyle |
| `netstat` | `netstat` | `ss` çıktısı ve ağ sayaçları |
| `host` | `host <ad> [sunucu[:port]]` | DNS çözümlemesi (program: `host.elf`) |
| `wget` | `wget <url> [dosya]` | HTTP indirici (program: `wget.elf`); `-` ekrana yazar, yönlendirme ve chunked destekler |
| `cc` | `cc [-m32 \| -m64] <dosya.c> [-o <dosya.elf>]`, `cc -r <dosya.c>` | Küçük C derleyicisi (program: `cc.elf`); `-r` derleyip çalıştırır. Bkz. 9.12 |
| `tcp` | `tcp <ip> <port>` | Ham TCP bağlantı testi |
| `tcpdump` | `tcpdump` | Son 10 paketi zaman damgası + ilk 16 baytın hex dökümüyle listeler |
| `firewall` | `firewall list \| status \| add <ip[/bit]\|any> [seçenekler] \| del <id> \| flush \| policy allow\|drop` | Argümansız: pencere açılır |

### 11.4 Dispatcher ve `/BIN` Fallback

```c
int shell_dispatch(int argc, char **argv, char *out_buf, uint32_t out_max) {
    /* 1. Kayıtlı komut ara */
    const shell_command_t *cmd = shell_find_command(argv[0]);
    if (cmd) return cmd->handler(argc, argv, out_buf, out_max);

    /* 2. /disk/fat0/bin/<argv0>.elf */
    int pid = elf32_load_and_exec(bin_path, argc, (const char**)argv);
    if (pid > 0) return task_waitpid(pid);     /* senkron bekle */

    /* 3. Bulunamadı */
    cmd_printf(out_buf, out_max,
        "zerux: command not found: '%s' (type 'help' for available commands)\n", argv[0]);
    return -1;
}
```

Komut adı 32 karakterle sınırlıdır (buffer taşması koruması).

### 11.5 REPL Özellikleri

- Kendi kernel thread'i olarak çalışır, başlangıçta 500 ms bekler (boot logları karışmasın)
- **Üç backend modu:** `0 = BOTH` · `1 = UART (varsayılan)` · `2 = GUI`
- **Komut geçmişi:** 10 satırlık halka (`HISTORY_MAX`)
- **ANSI escape parser:** 3 durumlu state machine (`ESC` → `[` → harf). Yukarı ok geçmişte geriye gider; mevcut satır `\b \b` dizisiyle temizlenip geçmiş girdisi yazılır
- Renkli prompt: `zerux:/yol# `
- Girdi yoksa `task_sleep_ms(10)` ile uyur — **busy-wait yapmaz**

---

## 12. Aurora Tarayıcı Motoru

Aurora ayrı bir programdır (`/bin/aurora.elf`, kaynak `user_apps/apps/aurora/`). Kernel'de tarayıcı, HTML ya da HTTP kodu yoktur;
bozuk bir sayfa en kötü durumda yalnızca Aurora'yı kapatır.

| Dosya | İş |
|---|---|
| `main.c` | Pencere, adres çubuğu, geçmiş, resimler, testler |
| `fetch.c` | Göreli adres çözme, indirme alt işlemi |
| `html.c`, `dom.h` | HTML ayrıştırıcı ve belge ağacı |
| `layout.c` | Yerleşim (düz çizim listesi) ve çizim |

### 12.1 Adresler

`example.com/a` · `http://sunucu:8080/a` · `/disk/fat0/index.html` (diskten) · `about:home`. Bağlantılardaki `../`, `?x`, `//sunucu/...`
çözülür. **Ağdan gelen sayfa diskteki bir dosyaya bağlanamaz**; `file:`, `javascript:`, `mailto:` açılmaz.

### 12.2 İndirme

`fetch_start()` Aurora'yı `--fetch` ile alt işlem olarak başlatır; alt işlem `libznet`'in `http_get()` işlevini çağırır (DNS, 5 yönlendirme,
`chunked`) ve sonucu boruya yazar. Pencere bu sırada donmaz; **Durdur** alt işlemi sonlandırır. Sınır: sayfa ya da resim başına 2 MB.

### 12.3 HTML ve belge ağacı

Tek geçişli ayrıştırıcı. Kapatılmamış `<p> <li> <td> <tr> <dt> <dd>` yenisi gelince kapanır; `<script>` ve `<style>` atlanır.
Düğüm ve metin alanı kaynağın uzunluğundan hesaplanır, sayfa kapanınca birden bırakılır (en çok 20 000 düğüm, 40 kat iç içelik).

| Kategori | Etiketler |
|---|---|
| Yapı | `html` `head` `body` `title` `div` `span` `header` `nav` `main` `section` `article` `aside` `footer` `form` `center` `figure` |
| Metin | `h1`-`h6` `p` `br` `hr` `pre` `blockquote` `b`/`strong` `i`/`em` `u`/`ins` `s`/`del`/`strike` `code`/`kbd`/`samp`/`tt` `mark` `small` |
| Bağlantı, resim | `a` `img` (PNG 8 bit, BMP 24/32 bit; sayfa başına 24) |
| Liste, tablo | `ul` `ol` `li` `dl` `dt` `dd` `table` `thead` `tbody` `tfoot` `caption` `tr` `th` `td` |

Öznitelikler: `href` `src` `alt` `width` `height` `color` `bgcolor`. Karakter başvuruları: sayısal ve 37 ad, UTF-8 olarak.

### 12.4 Yerleşim

Ağaç, belge koordinatlarında düz bir listeye çevrilir (metin, dikdörtgen, hücre, resim). Kaydırma yalnızca görünen öğeleri çizer;
liste pencere genişliği ya da bir resim değişince yeniden kurulur. Tablo sütunları eşit genişliktedir. Yazı tipi tektir (8x16):
kalın yazı iki kez çizilir, eğik yazı kalın görünür.

### 12.5 Kullanım

F5 yenile · Ctrl+L adres · Alt+Sol/Sağ geçmiş (32 sayfa, konum korunur) · Esc durdur · ok, PgUp/PgDn, Home/End, boşluk, tekerlek kaydırma.
Gezgin `.HTM` dosyalarını Aurora ile açar. Testler: `aurora test`.

---

## 13. FTP İstemci ve Sunucu

FTP, kernel'de değil **tamamen Ring 3'te** çalışan iki ELF uygulamasıdır. Ortak kod `include/ftp_common.h` içinde `static inline` fonksiyonlardır.

### 13.1 Protokol Tasarımı

```c
#define FTP_CTRL_PORT   2121
#define FTP_DATA_PORT   2122
```

`system` ve yönetici hesapları kendi parolalarıyla girer; parolasız ve standart hesaplar giremez, çünkü `ftpd` bütün diski açar.

**Sabit veri portu:** Veri kanalı her zaman 2122'dir. Standart istemciler (curl, lftp, Python ftplib) `EPSV` ya da `PASV` yollar ve aynı portu yanıtta görür; ZeruX'in kendi `ftp` programı doğrudan bağlanır. Aktif kip (`PORT`) yoktur.

`ftpd` varsayılan olarak kapalıdır: Ayarlar / Uzak bağlantı ya da `config remote.ftp yes` ile açılır.

**Veri kanalı akışı:**

```
Sunucu  : 2121 (kontrol) + 2122 (veri) portlarını önceden bind + listen eder
İstemci : LIST/RETR/STOR gönderir → "150 ..." yanıtını alır
          → hemen 2122'ye connect()   (EPSV/PASV kullanan istemci komuttan önce bağlanır)
Sunucu  : accept(data_listen)
Transfer: 2 KB'lık (XFER_BUF) parçalarla
Sunucu  : veri soketini kapatır → "226 Aktarim tamamlandi"
```

### 13.2 Ortak Yardımcılar

```c
uint16_t ftp_htons(uint16_t);
uint32_t ftp_htonl(uint32_t);
int      ftp_parse_ip(const char *s, uint32_t *out);   /* oktet ≤255, ≤3 hane, 4 parça */
int      ftp_recv_line(int fd, char *buf, int maxlen);  /* CRLF/LF sonlu; -1 = kapandı */
void     ftp_send_line(int fd, const char *s);          /* CRLF ekler */
void     ftp_build_path(char *out, int size, const char *fname);  /* → /disk/fat0/... */
```

### 13.3 Sunucu (`ftpd`)

**Desteklenen komutlar:**

| Komut | Yetki | Yanıt |
|---|:---:|---|
| *(bağlantıda)* | — | `220 ZeruX FTP Sunucusuna Hos Geldiniz` |
| `USER <ad>` | — | `331 Sifre gerekli` |
| `PASS <şifre>` | — | `230 Giris basarili` / `530 Giris basarisiz` |
| `SYST` | — | `215 UNIX Type: L8 (ZeruX)` |
| `TYPE` | ✅ | `200 Tip ayarlandi` *(aktarım her zaman ikilidir)* |
| `PWD` | ✅ | `257 "/" guncel dizin` |
| `CWD /` | ✅ | `250 Dizin degistirildi`; başkası → `550 Alt dizin desteklenmiyor` |
| `NOOP` | — | `200 OK` |
| `EPSV` / `PASV` | ✅ | `229` / `227` + veri portu |
| `LIST` / `NLST` | ✅ | `150` → veri → `226` |
| `SIZE <dosya>` | ✅ | `213 <bayt>` |
| `RETR <dosya>` | ✅ | `150` → veri → `226`; yoksa `550 Dosya bulunamadi` |
| `STOR <dosya>` | ✅ | `150` → veri → `226` |
| `QUIT` | — | `221 Gorusuruz` |
| *(bilinmeyen)* | — | `502 Komut desteklenmiyor` |

Auth yoksa: `530 Once giris yapin (USER/PASS)`. Argüman eksikse: `501 Dosya adi gerekli`. Veri kanalı kurulamazsa: `425 Veri baglantisi kurulamadi`.

**Komut ayrıştırma:** komut adı **yerinde büyük harfe** çevrilir, argüman pointer'ı döndürülür, çoklu boşluk atlanır.

**Path traversal koruması:** `RETR`, `STOR` ve `SIZE` yalnızca kök dizindeki sade adları kabul eder; içinde `/` ya da `..` olan ad `553` alır. Böylece `cfg` ve hesap klasörleri FTP ile okunamaz.

### 13.4 İstemci (`ftp`)

```
Kullanim: ftp <sunucu_ip>
Ornek   : ftp 10.0.2.15
```

| Komut | İşlev |
|---|---|
| `user <ad>` / `pass <şifre>` | Kimlik doğrulama |
| `pwd` / `syst` | Bilgi sorgusu |
| `ls` / `dir` | LIST + veri kanalından okuyup ekrana bas |
| `get <uzak> [yerel]` | RETR — uzaktaki dosyayı `/disk/fat0/` altına indir |
| `put <yerel> [uzak]` | STOR — yereldeki dosyayı sunucuya yükle |
| `quit` / `exit` | QUIT gönder, çık |
| `help` | Komut listesi |

**Yanıt doğrulama:** `if (resp[0] != '1') return;` — ilk hane `1` değilse (hata) veri soketi hiç açılmaz.

### 13.5 FTP'nin Kullandığı Sistem Çağrıları

FTP ikilisi, ZeruX'in Ring 3 yeteneklerinin **en kapsamlı canlı testidir**:

`SYS_WRITE` · `SYS_SLEEP` · `SYS_EXIT` · `SYS_OPEN` · `SYS_READ` · `SYS_CLOSE` · `SYS_READDIR` · `SYS_SOCKET` · `SYS_BIND` · `SYS_LISTEN` · `SYS_ACCEPT` · `SYS_CONNECT` · `SYS_POLL`

> Sunucu çalıştığında TCP durum makinesi, accept kuyruğu, FAT32 yazma, VFS readdir, Ring 3 soket çağrıları ve süreç izolasyonu **aynı anda** test edilmiş olur.

---

## 14. Uzaktan Yönetim (Telnet)

Dışarıya açık **tek** yönetim yolu `telnetd` servisidir (`user_apps/bin/telnetd.c`, port 23). Metin tabanlıdır; dışarıya masaüstü verilmez, web yönetim arayüzü yoktur.

```bash
make run TELNET_LOGIN=system:parolam    # system hesabına parola koyar, telneti açar
telnet 127.0.0.1 2323                   # başka bir terminalde (QEMU 2323 -> 23)
```

Telnet **varsayılan olarak kapalıdır**. ZeruX içinde: Kullanıcılar bölümünde hesaba parola koyun, sonra Ayarlar / Uzak bağlantı'dan açın.
Terminalde aynısı:

```
config user password
config remote.telnet yes
```

Ayrı bir telnet parolası yoktur: herkes kendi hesabının adı ve parolasıyla girer, kendi yetkileriyle çalışır; sistem işleri `sudo` ister. Parolasız hesap uzaktan giremez.
Diskte yalnızca parolanın tuzlu özeti durur. Eski sürümden kalan `cfg/login.cfg` artık okunmaz, silebilirsiniz.

`TELNET_LOGIN` ile üretilen imaj masaüstünü parola sormadan açar (`cfg/giris.cfg`); kapatmak için `config login.auto -`.
İmaj her `make run` ile yeniden oluşturulur. Gerçek makinede ya da `make run-tap` ile doğrudan `telnet <zerux-ip>` kullanılır.

| Özellik | Davranış |
|---|---|
| İstemci | Linux/Windows `telnet`, PuTTY (Telnet kipi) |
| Komutlar | `cd`, `pwd`, `clear`, `run`, `help`, `exit` + PATH'teki programlar + kernel konsol komutları. `program > dosya` ve `>> dosya` çıktıyı dosyaya yazar (Terminal uygulamasında da) |
| Tuşlar | Tab ile tamamlama, geri silme, ↑/↓ geçmiş, Ctrl+U satırı sil, Ctrl+C programı durdur, Ctrl+D girdiyi bitir |
| Sınırlar | 4 eşzamanlı oturum, 3 hatalı denemede kapanma, 15 dakika boşta kalınca kapanma |
| Çalışmayanlar | `edit`, `selftest` (yalnızca yerel konsol), tam ekran programlar |

> **Güvenlik:** Telnet şifreleme yapmaz; parola ve komutlar ağda açık gider. Yalnızca güvendiğiniz yerel
> ağda kullanın, internete açmayın. İşiniz bitince Ayarlar / Uzak bağlantı'dan kapatın.
> SSH yol haritasındadır, aynı bölüme gelecek.

---

## 15. Test ve Doğrulama Altyapısı

Çekirdek, açılışta kademeli olarak **kendini test eder** — seri porta PASS/FAIL raporu basar.

```bash
make check64     # ortak kod 64 bite uygun mu (derlemez, yalnızca denetler; make test bunu da yapar)
make test        # ekransız QEMU; başarısızsa make hata koduyla biter (tam çıktı: build/test.log)
make test TEST_MEM=128M   # başka bir bellek miktarıyla
make test TEST_SMP=1      # tek çekirdekle (varsayılan 4)
make test-mem    # sırayla 128 MB, 256 MB, 1 GB ve 6 GB RAM ile
make test-lan    # ZeruX ile bu bilgisayar aynı yerel ağda: DHCP, HTTP, FTP, telnet, güvenlik duvarı (sudo gerekmez)
make test-konsol # seri konsolun parolası, sıfırlanan makinenin loglarının kurtarılması
make test-testall # "testall" komutu, dağıtılan imajla
make test-ekran  # panik ekranı (iki dilde), klavye ışıkları, PS/2 ve USB fare tekerleği
make test-ahci   # SATA diskler: sistem diskini seçme, veri doğruluğu, bozuk sektör
make test DISK=ahci   # bütün iç testler SATA diskle (make run DISK=ahci de olur)
make test-ses    # ses: kütüphane, bozuk dosyalar, QEMU'dan çıkan sesin ölçümü (hoparlörden ses çıkmaz); başka testlerle aynı anda çalıştırmayın, işlemci yetmezse ses kesilir
make test-video  # Video: kare sırası ve hızı, ses, sarma, tam ekran
make test-usb    # QEMU'da USB 2.0 ve 1.1: bellek, hub, klavye, fare, takma/çıkarma; USB=ehci ya da USB=uhci tek yarısı
python3 tools/test_uzak.py ADRES  # gerçek makinede çalışan ZeruX'u ağdan dener; hesap ve parolayı sorar
make test-net    # bu bilgisayardan ZeruX'a telnet ve FTP ile bağlanır (çıktı: build/test-net.log)
make test-fault  # kernel'e bilerek hata yaptırır (NULL, yığın taşması, kesmede hata...) ve verimi ölçer; FAULT=3 tek senaryo
```

| Test | Doğruladığı şey |
|---|---|
| `selftest` (`kernel/tests/selftest.c`) | Bellek, görevler, oops kurtarma, VFS, pipe, FAT32, ELF, TCP, firewall, DNS, GUI, PNG, HTML + sızıntı ölçümü |
| `threadtest` (`user_apps/bin/threadtest.c`) | Thread, futex, TLS, ortak bellek ve fd yarışları, çok thread'li işlemin bitişi |
| `abitest` (`user_apps/bin/abitest.c`) | Syscall ABI'si: dosya, dizin, fd, exec, ortam, errno |
| `systest` (`user_apps/bin/systest.c`) | malloc, hatalı işaretçiler, işlemler, httpd, ftpd, ftp istemcisi, telnetd + sızıntı ölçümü |
| `testall` (`user_apps/bin/testall.c`) | Çalışan makinede (gerçek donanımda da) hepsini koşar, çıktıyı `var/log/test.log` dosyasına yazar; disk, ağ ve sesi ayrıca dener |
| `sectest` (`user_apps/bin/sectest.c`) | Yetkisiz programın reddedildiği; `systest` başlatır |
| `test-net` (`tools/test_net.py`) | Telnet ve FTP, dışarıdan ve standart istemciyle; web yönetiminin kapalı olduğu |
| `test-lan` (`tools/test_lan.py`) | NAT olmadan aynı Ethernet üzerinde DHCP, ARP, HTTP, FTP, telnet, DNS ve güvenlik duvarı; `dnsmasq`, `curl`, `nmap` ister |
| `test-ahci` (`tools/test_ahci.py`) | SATA: üç disk ve bir CD arasından açılış diskini bulma, ötekilere yazmama, 3 MB veri, okunamayan sektör |
| `test-ses` (`tools/test_ses.py`) | WAV/MP3 çözücü ve 2000 bozuk dosya (ASan, UBSan), ALC662 modeli, QEMU'nun kaydettiği sesin aslıyla karşılaştırılması |
| `test-ekran` (`tools/test_ekran.py`) | Bilerek yaptırılan panikte ekranın siyah ve seçili dilde olması, üç ışığın PS/2 ve USB klavyede yanıp sönmesi, tekerlekle terminalin kayması |
| `test-usb` (`tools/test_usb.py`) | USB bellek (yazma, geri okuma, kopyalama sürerken çekme), hub, eşlikçiye devir, klavye, fare |

İlk üçü çalışan sistemde konsol komutu olarak da kullanılabilir.

---

## Derleme ve Çalıştırma

### Gereksinimler

```bash
# Debian / Ubuntu
sudo apt install gcc-multilib nasm qemu-system-x86 python3 make
```

`gcc` (32-bit destekli), `ld`, `objcopy`, `nasm`, `python3`, `qemu-system-i386` (64 bit için `qemu-system-x86_64`).

### Derleme

```bash
# Temizle
make clean

# Kernel + bootloader + kullanıcı uygulamaları + disk imajı
make all
# → zerux.img
```

64 bit için aynı hedefler `ARCH=x86_64` ile çalışır: `make ARCH=x86_64 run`, `make ARCH=x86_64 test`. Mimari değişince
nesne dosyaları kendiliğinden yeniden derlenir. Mimariye özel kod `kernel/arch/x86/` ve `kernel/arch/x86_64/` klasörlerindedir;
ortak kod onlarla yalnızca `arch.h`, `gdt.h`, `idt.h`, `tss.h` ve `vmm.h` üzerinden konuşur.

**Derleme bayrakları:**

```makefile
CFLAGS  = -ffreestanding -O2 -Wall -Wextra -Wunused-function -m32 -march=i686 -mno-mmx -mno-sse -mno-sse2 -nostdlib \
          -fno-stack-protector -fno-builtin -fno-pic -fno-pie \
          -Iinclude -Ikernel/include
LDFLAGS = -T kernel/linker.ld -m elf_i386 --no-undefined
ASFLAGS = -f bin
```

### Çalıştırma

```bash
# Kullanıcı modu ağ (SLIRP NAT) — en kolay yol
make run              # bellek: make run MEM=128M
make run-usb          # sanal USB bellek (usb.img) takılı açar; içindekiler sonraki açılışta durur
make run-disk         # diski yeniden oluşturmaz: önceki çalışmada değişen dosya ve ayarlar durur

# TAP arayüzü ile (köprülü ağ, root gerektirir)
sudo ip tuntap add dev tap0 mode tap user $USER
sudo ip link set tap0 up
sudo ip addr add 192.168.50.1/24 dev tap0
make run-tap
```

**QEMU parametreleri:**

```
-drive format=raw,file=zerux.img
-m 64M
-device VGA,vgamem_mb=16
-serial stdio              ← konsol ve kernel logları burada
-debugcon file:logs/…      ← aynı çıktı + debug satırları, dosyaya
-netdev user,id=n1 -device rtl8139,netdev=n1
```

**Loglar:** her `make run`, `logs/<tarih_saat>/` klasörü açar; `logs/son` en sonuncuyu gösterir.

| Dosya | İçerik |
|---|---|
| `hatalar.log` | Özet: panic, oops, çöken program, hata ve uyarılar; adresler fonksiyon adına çevrilmiş. QEMU kapanınca yazılır |
| `zerux.log` | Kernel'in bütün çıktısı (debug dahil). Çalışırken izlemek için: `tail -f logs/son/zerux.log` |
| `qemu.log` | CPU sıfırlamaları (triple fault) ve hatalı aygıt erişimleri |

### Gerçek Bilgisayarda USB Bellekten

`zerux.img` belleğin **başına, ham olarak** yazılır (dosya olarak kopyalanmaz) ve bellekteki her şeyi siler. Windows'ta Rufus
"DD Image" kipi ya da balenaEtcher; Linux'ta, `sdX` belleğin kendisi olmak üzere: `sudo dd if=zerux.img of=/dev/sdX bs=4M conv=fsync`.

BIOS'ta açılış sırası "USB-HDD", "Legacy USB" açık, UEFI ve Secure Boot kapalı olmalı. ZeruX açıldığı belleği `/disk/fat0` yapar, ayarlar ve
dosyalar bellekte kalır; bilgisayarın SATA/IDE disklerine hiçbir şey yazmaz. Çalışırken bellek çekilmemelidir.

### Sanal USB Bellek

`make run-usb` 64 MB'lık boş bir FAT32 belleği (`usb.img`) takılı açar; ZeruX onu `/disk/usb0` olarak bağlar. Çalışırken çekip
takmak için QEMU penceresinde *View → compatmonitor0*:

```
device_del bellek
device_add usb-storage,bus=ehci.0,drive=usbdisk,id=bellek
```

QEMU kapalıyken belleğe Kali'den dosya koymak için: `sudo mount -o loop usb.img /mnt`, iş bitince `sudo umount /mnt`.

Ses, bilgisayarda PulseAudio ya da PipeWire varsa hoparlörden duyulur (`make run SOUND=none` kapatır). Müzik denemek için:
`make run MUSIC="sarki.mp3;kayit.wav"` dosyaları Müzik uygulamasının klasörüne koyar.

`make run*` hedefleri `zerux.img`'yi değil kopyasını (`zerux-run.img`) açar: sistem çalışırken yapılan `make` açık diski bozmaz.

### İlk Adımlar

```
# Seri konsolda (stdio):
zerux:/# help
zerux:/# ifconfig
zerux:/# ls /disk/fat0
zerux:/# ls /disk/fat0/bin
zerux:/# hello
zerux:/# ping 8.8.8.8
zerux:/# ps
zerux:/# meminfo

# Grafik masaüstünde:
#   Alttaki dock'tan Dosyalar / Aurora / Metin Düzenleyici / Terminal / Resimler /
#   Güvenlik duvarı / Görev Yöneticisi uygulamalarını aç

# Uzaktan bağlan (başka bir terminalde):
#   telnet 127.0.0.1 2323
```

### Yeni Bir Uygulama Ekleme

```bash
cat > user_apps/bin/selam.c <<'EOF'
#include "stdio.h"
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("Selam, ZeruX!\n");
    return 0;
}
EOF

make all
# Artık shell'de:  zerux:/# selam
```

---

## Proje Ağacı

```
zerux/
├── bootloader/
│   ├── boot.asm                Stage 1 — MBR, 512 bayt
│   └── boot2.asm               Stage 2 — E820, VESA, PMode geçişi
├── kernel/
│   ├── kernel.c                kernel_main — açılış zinciri + idle loop
│   ├── linker.ld               0x100000, .entry ilk
│   ├── arch/                   GDT · TSS · IDT · ISR · PIC · IRQ · syscall · usermode
│   │                           acpi · smp (diğer çekirdekleri bulma ve uyandırma)
│   ├── mm/                     pmm.c · vmm.c · region.c · kheap.c
│   ├── task/                   task.c · thread.c · scheduler.c · elf.c · sync.c · wait.c · object.c
│   ├── fs/                     vfs · rootfs · fat32 · devfs · procfs · userfs · pipe
│   ├── net/                    net · tcp · tcp_timer · udp · dhcp · dns · socket
│   │                           firewall
│   ├── drivers/                vbe · framebuffer · surface · gfx2d · dirty_rect
│   │                           png · inflate · bmp · font
│   │                           blk · disk · ahci · ata · hda · pcm · pci · rtl8139 · rtl8168
│   │                           usb · ehci · uhci · usb_hub · usb_msc · usb_hid
│   │                           keyboard · mouse · timer · rtc · serial · klog
│   ├── gui/                    window · compositor
│   ├── shell/                  shell_core · shell_parser · shell_dispatch
│   ├── commands/               cmd_sys · cmd_task · cmd_fs · cmd_net
│   ├── security/               security.c — program yetkileri
│   ├── tests/                  selftest · selftest_gui · faultinject
│   └── include/                ~70 başlık dosyası
├── user_apps/
│   ├── Makefile
│   ├── linker.ld               ENTRY(_start), . = 0x50000000
│   ├── libc/                   crt0.asm · syscalls.c · stdio.c · string.c
│   │                           resolv.c (DNS) · http.c → libznet.a · files.c → libfiles.a
│   ├── include/                syscall.h · stdio.h · string.h · dirent.h · ftp_common.h
│   ├── api/                    ZXAPI — core · memory · process · ipc · io
│   │                           gui · network · system
│   ├── libsound/               ses kütüphanesi → libsound.a
│   ├── libzui/                 arayüz kütüphanesi → libzui.a
│   ├── apps/                   desktop · explorer · aurora · terminal · taskmgr · firewall ... (çok dosyalı)
│   └── bin/                    hello · ls · cat · echo · clear
│                               cp · testapp · ftp · ftpd · httpd · telnetd · init · wget · host
├── web/                        index.html (Aurora test sayfası) · eski web masaüstü kaynakları (imaja konmaz)
├── config/                     theme.cfg (imajda /CFG)
├── tools/mkfat32.py            FAT32 imaj üretici + otomatik ELF keşfi
├── BURADA/                     Ekran görüntüleri ve PNG varlıkları
├── Notlar/                     Geliştirme planları (FAZ1–FAZ6)
└── Makefile
```

---

## Bilinen Sınırlamalar

Bu bölüm bilinçli olarak dürüst tutulmuştur. Kod okunurken karşılaşılacak eksikler önceden listelenmiştir.

### Mimari

- **PAE yok** → 4 GB fiziksel bellek tavanı
- **Kernel tek çekirdekte** — programlar bütün çekirdeklerde çalışır, sistem çağrıları ilk çekirdekte sıraya girer
- Shadow buffer statik `1024×768` boyutunda (BSS'te 3 MB); daha büyük çözünürlük için yeniden boyutlandırma gerekir

### Bellek ve Süreç

- `sys_virtual_free` sanal haritayı kaldırıyor ama **fiziksel frame'i PMM'e iade etmiyor** (kod içinde yorumla belirtilmiş sızıntı)
- `sys_virtual_protect` her zaman başarı döndürüyor (uygulanmadı)
- ZXAPI `CreateThread` hâlâ "desteklenmiyor" döner; thread için `pthread.h` kullanılır
- `SYS_TIME` tarih sorgusu sabit değer döndürüyor (2026/9/5) — RTC'ye bağlanmamış
- `SYS_ENV` her zaman `-1` döndürüyor
- **`kthread_create` dönüş adresi kurmuyor** — thread'ler `return` yapamaz, manuel ZOMBIE işaretlemesi gerekir

### ZXAPI

- **Syscall numarası uyuşmazlığı:** `libc/include/syscall.h` doğru numaraları kullanıyor, ancak ZXAPI'nin bir kısmı eski numaralandırmada kalmış:

  | Dosya | Sabit | Değer | Kernel'deki gerçek |
  |---|---|---:|---|
  | `api/io/zx_io.c` | `SYS_OPEN` / `SYS_READ` | 6 / 7 | ❌ 6=SPAWN, 7=WAITPID |
  | `api/process/zx_process.c` | `SYS_SPAWN` / `SYS_WAITPID` | 11 / 12 | ❌ 11=READDIR, 12=PIPE |
  | `api/network/.../zx_socket.c` | `SYS_READ` | 7 | ❌ 7=WAITPID |

  Bu nedenle `CreateFile()`, `ReadFile()`, `CreateProcess()`, `SocketRecv()` şu an yanlış handler'a gidiyor.

- **`syscall4()`'ün 4. argümanı (ESI) kernel tarafında okunmuyor** — `syscall_handler_c` yalnızca EBX/ECX/EDX kullanıyor, 4. argüman sessizce yok sayılıyor

### Dosya Sistemi

- FAT32: harf eşleştirme yalnızca ASCII (`Ğ` ile `ğ` ayrı addır), dosya tarihleri 1 Ocak 1980, imaj 1 sektör/cluster
- `userfs` düğüm başına 4 KB, toplam 64 düğüm ile sınırlı
- `SYS_CREAT` yalnızca `/disk/fat0/` kökünde, alt dizinsiz (flat) dosya yaratabiliyor

### Ağ ve Tarayıcı

- **TLS/HTTPS yok** — Aurora `https://` URL'lerini ayrıştırır ama reddeder
- Aurora: sayfa en çok 2 MB, 20 000 düğüm; CSS ve JavaScript yok
- Aurora yalnızca **GET** destekliyor (POST/HEAD yok)

### USB

- Yalnızca QEMU'da sınandı; hızlı hub arkasındaki yavaş aygıtlar (split aktarım) QEMU'da taklit edilemez, gerçek kart ister
- USB 3 (xHCI) yok; bellekte exFAT ve NTFS okunmaz, yalnızca ilk FAT32 bölümü ve ilk yuva (LUN 0), 512 baytlık sektör

### FTP ve Shell

- FTP **tek eşzamanlı oturum** (sequential accept)
- FTP veri portu sabit (2122), alt dizin desteklenmiyor, aynı anda tek istemci
- Telnet ve FTP şifrelenmez: parola ağda açık gider
- Shell komut adları 32 karakterle sınırlı
- `/BIN` fallback senkron (`task_waitpid` ile bloklar) — arka plan `&` operatörü yok

### Web Arayüzü

- `web/index.html` **Aurora layout motoru test sayfasıdır**. `desktop.js` ve `style.css` eski web masaüstünün kaynaklarıdır; disk imajına konmaz

---

## Yol Haritası

- [ ] ZXAPI syscall numarası uyuşmazlığının düzeltilmesi
- [x] Kullanıcı thread'leri: `pthread.h`, futex, thread'e özel veri
- [ ] `sys_virtual_free` fiziksel frame iadesi
- [x] FAT32 uzun dosya adı (LFN) desteği
- [x] Aurora: chunked transfer-encoding çözücü
- [ ] TLS/HTTPS katmanı (`ZX_SOCKET_TLS` zaten rezerve)
- [ ] `ZX_PROTOCOL` çerçevesi üzerine MQTT/SMTP eklentileri
- [ ] Shell: arka plan işleri (`&`), boru hattı (`|`) operatörleri
- [x] USB: çoklu cihaz, hub, bellek, klavye
- [ ] USB 3 (xHCI)
- [ ] APIC/IOAPIC (8259A yerine)
- [ ] SSH (telnet yerine)

---

## Katkıda Bulunma

Sorun bildirimi ve pull request'ler açıktır. Katkı yaparken:

- Mevcut kod stilini koruyun — yoğun yorum, alt sistem başına ASCII başlık bloğu
- Yeni bir alt sistem eklerken bir `*_run_test_suite()` fonksiyonu da yazın ve `kernel_main` içinden çağırın
- Seri porta anlamlı log basın (`serial_printf("[ALTSISTEM] ...")`)
- Yeni kullanıcı uygulamaları için sadece `user_apps/bin/*.c` yeterlidir — build sistemi gerisini halleder

---

## Lisans

*(Lisans dosyanızı ekleyin — MIT, GPLv2 veya tercih ettiğiniz lisans.)*

---

<div align="center">

**ZeruX OS** — BIOS'tan web sayfasına, her satır burada.

</div>
