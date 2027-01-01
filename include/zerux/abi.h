/* =============================================================================
 * ZeruX OS — Kernel <-> Userland ABI (TEK KAYNAK)
 * File: include/zerux/abi.h
 * =============================================================================
 * Bu dosya hem kernel (-Iinclude) hem de kullanıcı alanı (user_apps,
 * -I../include) tarafından kullanılır. Syscall numaraları, hata kodları,
 * open() bayrakları ve paylaşılan struct düzenleri YALNIZCA burada tanımlanır.
 *
 * Kural (Linux'taki "userspace'i bozma" ilkesi):
 *   - Mevcut bir numaranın anlamı ASLA değiştirilmez, yeni çağrılar sona eklenir.
 *   - Struct düzenleri değiştirilmez; gerekirse yeni struct + yeni syscall.
 *
 * Çağrı kuralı (i386, Linux ile aynı):
 *   int 0x80, EAX = numara, EBX/ECX/EDX = argüman 1/2/3, dönüş EAX.
 *   Hata durumunda dönüş değeri -ZX_Exxx (negatif errno). libc bunu
 *   errno'ya yazar ve -1 döndürür.
 *
 * Ayrıntılı açıklama: docs/ABI.md
 * =============================================================================
 */

#ifndef ZERUX_ABI_H
#define ZERUX_ABI_H

#include <stdint.h>

/* ── Syscall numaraları ─────────────────────────────────────────────────── */
#define ZX_SYS_WRITE         1   /* (fd, buf, len)              -> bayt | -errno */
#define ZX_SYS_GETPID        2   /* ()                          -> pid           */
#define ZX_SYS_YIELD         3   /* ()                          -> 0             */
#define ZX_SYS_SLEEP         4   /* (ms)                        -> 0             */
#define ZX_SYS_EXIT          5   /* (status)                    -> dönmez        */
#define ZX_SYS_SPAWN         6   /* (path, argv)                -> pid | -errno  (ortamı miras alır) */
#define ZX_SYS_WAITPID       7   /* (pid)                       -> çıkış kodu | -errno */
#define ZX_SYS_OPEN          8   /* (path, flags)               -> fd | -errno   */
#define ZX_SYS_READ          9   /* (fd, buf, len)              -> bayt | -errno (0 = EOF) */
#define ZX_SYS_CLOSE        10   /* (fd)                        -> 0 | -errno    */
#define ZX_SYS_READDIR      11   /* (fd, index, struct zx_dirent*) -> 1 | 0 (son) | -errno */
#define ZX_SYS_PIPE         12   /* (int fds[2])                -> 0 | -errno    */
#define ZX_SYS_SBRK         13   /* (increment)                 -> eski brk | -1 */
#define ZX_SYS_SOCKET       14   /* (domain, type, proto)       -> fd            */
#define ZX_SYS_BIND         15   /* (fd, addr, len)                              */
#define ZX_SYS_LISTEN       16   /* (fd, backlog)                                */
#define ZX_SYS_ACCEPT       17   /* (fd, addr, lenp)            -> fd            */
#define ZX_SYS_CONNECT      18   /* (fd, addr, len)                              */
#define ZX_SYS_CREAT_LEGACY 19   /* (path) -> 0 | -errno  ESKİ: yeni kod open(O_CREAT) kullanmalı */
#define ZX_SYS_CLOSE_HANDLE 20   /* (handle) ZXAPI nesne handle'ı; fd verilirse close() gibi davranır */
/* 21..32: ZXAPI (Win32 tarzı) nesne çağrıları — bkz. user_apps/api */
#define ZX_SYS_GUI          29
#define ZX_SYS_TIME         30   /* (0) -> 10 ms'lik vuruş sayısı; (1, uint16_t[7]) -> takvim; (ZX_TIME_NS, uint64_t*) */
#define ZX_TIME_NS          2    /* açılıştan beri geçen ns: 0 | -errno. Geri gitmez, 10 ms'lik vuruşlarla hep uyumludur */
#define ZX_SYS_INFO         31
#define ZX_SYS_ENV          32   /* Kullanılmıyor: ortam değişkenleri libc'de (environ) yönetilir */

/* Aşama 1 — POSIX çekirdeği */
#define ZX_SYS_SPAWNVE      33   /* (path, argv, envp)          -> pid | -errno  */
#define ZX_SYS_EXECVE       34   /* (path, argv, envp)          -> başarıda dönmez | -errno */
#define ZX_SYS_STAT         35   /* (path, struct zx_stat*)     -> 0 | -errno    */
#define ZX_SYS_FSTAT        36   /* (fd, struct zx_stat*)       -> 0 | -errno    */
#define ZX_SYS_LSEEK        37   /* (fd, offset, whence)        -> yeni ofset | -errno */
#define ZX_SYS_DUP          38   /* (fd)                        -> yeni fd | -errno */
#define ZX_SYS_DUP2         39   /* (oldfd, newfd)              -> newfd | -errno */
#define ZX_SYS_CHDIR        40   /* (path)                      -> 0 | -errno    */
#define ZX_SYS_GETCWD       41   /* (buf, size)                 -> uzunluk | -errno */
#define ZX_SYS_MKDIR        42   /* (path)                      -> 0 | -errno    */
#define ZX_SYS_UNLINK       43   /* (path)                      -> 0 | -errno    */
#define ZX_SYS_RMDIR        44   /* (path)                      -> 0 | -errno    */
#define ZX_SYS_GETPPID      45   /* ()                          -> ppid          */

/* Aşama B — servisler (init, telnetd) için */
#define ZX_SYS_POLL         46   /* (struct zx_pollfd*, nfds, timeout_ms) -> hazır fd sayısı | -errno */
#define ZX_SYS_WAIT         47   /* (pid, int *status, options) -> toplanan pid | 0 (WNOHANG) | -ECHILD */
#define ZX_WNOHANG          1

/* UDP (SOCK_DGRAM) soketleri: her çağrı bir paket taşır */
#define ZX_SYS_SENDTO       48   /* (fd, const struct zx_msg*)  -> bayt | -errno */
#define ZX_SYS_RECVFROM     49   /* (fd, struct zx_msg*)        -> bayt | -errno (gönderen adres doldurulur) */
#define ZX_MSG_DONTWAIT     1    /* recvfrom: paket yoksa bekleme, -EAGAIN */
#define ZX_UDP_MAX          1472 /* tek Ethernet paketine sığan en büyük UDP yükü */

/* Masaüstü / pencere sistemi API'si (50..56) */
#define ZX_SYS_WIN_CREATE   50   /* (const struct zx_win_create*) -> win_id | -errno */
#define ZX_SYS_WIN_DESTROY  51   /* (win_id)                      -> 0 | -errno */
#define ZX_SYS_WIN_MAP      52   /* (win_id, struct zx_win_surface*) -> 0 | -errno */
#define ZX_SYS_WIN_DAMAGE   53   /* (win_id, const struct zx_rect*)  -> 0 | -errno (NULL = tam yüzey) */
#define ZX_SYS_WIN_EVENT    54   /* (win_id, struct zx_event*, timeout_ms) -> 1 | 0 | -errno */
#define ZX_SYS_WIN_SET      55   /* (win_id, cmd, arg)            -> 0 | -errno */
#define ZX_SYS_WIN_GET      56   /* (win_id, cmd, arg)            -> değer | -errno */

/* Dosya ya da dizini yeniden adlandırır / aynı diskte taşır. POSIX'ten farkı:
 * hedef varsa üzerine yazmaz, -EEXIST döner (yanlışlıkla veri kaybolmasın). */
#define ZX_SYS_RENAME       57   /* (oldpath, newpath)            -> 0 | -errno */

/* Bir kullanıcı programını sonlandırır (çıkış kodu -1). Kendi çocukları serbesttir;
 * başkasının programı için ZX_CAP_PROCESS gerekir. */
#define ZX_SYS_KILL         58   /* (pid)                         -> 0 | -errno */

/* Program yetkileri. Kernel verir, program yalnızca bırakabilir. */
#define ZX_SYS_SEC          59   /* (ZX_SEC_*, arg)               -> kalan yetkiler | -errno */
#define ZX_SEC_GET          0    /* kendi yetki maskesi */
#define ZX_SEC_DROP         1    /* arg'daki yetkileri bırak; geri alınamaz */
#define ZX_SEC_DATA_DIR     2    /* (buf, size): programın kendi veri klasörünün yolu -> uzunluk */
#define ZX_SEC_LOGIN        3    /* (ad, kalacak yetkiler): bu işlem ve sonraki çocukları o kullanıcınındır.
                                  * ZX_CAP_USERS ister; "system" kimliğine yalnızca system ve SUID program geçer */
#define ZX_SEC_USER         4    /* (buf, size): işlemin kullanıcısı -> uzunluk */
#define ZX_SEC_ATTEMPT      5    /* (ad, tamam): parola denemesi. 0: denenebilir (sayılır), >0: beklenecek ms; tamam=1 sayacı siler. ZX_CAP_USERS */
#define ZX_SEC_OWNER        6    /* (yol, char ad[ZX_USER_MAX]): dosyanın sahibi -> 0 */
#define ZX_SEC_CLIENT       7    /* (ad): servis şu an bu kullanıcıya hizmet ediyor ("" = kimseye); yalnızca "who" gösterir. ZX_CAP_USERS */
#define ZX_USER_MAX         16   /* a-z 0-9 _ - ; sondaki '\0' dahil */

#define ZX_CAP_CONTROL      0x01 /* /live/ctl: her kernel komutu (kill, reboot, rm...) */
#define ZX_CAP_NETWORK      0x02 /* /live/ctl: ağ ayarı komutları; cfg/net.cfg */
#define ZX_CAP_PROCESS      0x04 /* başkasının programını sonlandırma */
#define ZX_CAP_SECRETS      0x08 /* /disk/fat0/cfg/login.cfg (eski sürümün düz parolası) */
#define ZX_CAP_SYSFILES     0x10 /* /disk/fat0/bin ve /disk/fat0/cfg içine yazma */
#define ZX_CAP_MONITOR      0x20 /* /wire/kbd, /live/pcap: tuşları ve ağı izleme */
#define ZX_CAP_UI_SYSTEM    0x40 /* görev çubuğu ve masaüstü katmanı; kapatma */
#define ZX_CAP_FILES        0x80 /* bütün disklerde her yere yazma, başka programların veri klasörü */
#define ZX_CAP_SOUND        0x100 /* /live/sound: genel ses düzeyi */
#define ZX_CAP_ACCOUNT      0x200 /* parola dosyaları (ZX_CAP_USERS ile); /live/ctl: yalnızca bilgi veren komutlar */
#define ZX_CAP_USERS        0x400 /* yönetici: başka kullanıcının dosyası, hesabı, programı; diskin ortak yerleri */
#define ZX_CAP_ALL          0x7FF

/* ── Diskler ────────────────────────────────────────────────────────────── */
#define ZX_SYS_UMOUNT       60   /* (yol)  USB belleği güvenle ayır; ZX_CAP_FILES -> 0 | -EBUSY: açık dosya var */
#define ZX_SYS_PCM_OPEN     61   /* ()     48 kHz 16 bit stereo ses çıkışı; açanlar karıştırılır -> fd | -ENOENT: aygıt yok | -EBUSY: 8 program açık */
#define ZX_SYS_EVENT_OPEN   62   /* (gecmis) kernel olayları: satır satır metin, bkz. docs/ABI.md -> fd | -EBUSY: 16 dinleyici var */

/* ── Bellek bölgeleri (sıfırlı, işleme özel; sayfalar ilk dokunuşta ayrılır) ─ */
struct zx_mmap {
    uint64_t addr;                       /* 0 ya da öneri; ZX_MAP_FIXED ile tam adres (4096'nın katı) */
    uint64_t len;                        /* sayfaya yuvarlanır */
    uint32_t prot, flags;                /* ZX_PROT_*, ZX_MAP_* */
    int32_t  fd;                         /* ANONYMOUS ile kullanılmaz; yoksa okunabilen bir dosya */
    uint32_t reserved;
    uint64_t offset;                     /* dosyadaki yeri, 4096'nın katı */
};
#define ZX_SYS_MMAP         63   /* (const struct zx_mmap*)   -> adres | -errno */
#define ZX_SYS_MUNMAP       64   /* (addr, len)               -> 0 | -errno; boş yerler de verilebilir */
#define ZX_SYS_MPROTECT     65   /* (addr, len, ZX_PROT_*)    -> 0 | -ENOMEM: tamamı mmap ile ayrılmamış ya da bellek yok */
#define ZX_SYS_MADVISE      69   /* (addr, len, ZX_MADV_*)    -> 0 | -ENOMEM: tamamı ayrılmamış | -EINVAL: bilinmeyen öneri */
#define ZX_MADV_NORMAL      0    /* DONTNEED ve FREE dışındakiler kabul edilir ama etkisizdir (değerler Linux'taki gibi) */
#define ZX_MADV_RANDOM      1
#define ZX_MADV_SEQUENTIAL  2
#define ZX_MADV_WILLNEED    3
#define ZX_MADV_DONTNEED    4    /* RAM'i geri ver, izinler kalsın; sonra sıfır okunur. Dosyadan ya da ortak bellekte içerik kalır */
#define ZX_MADV_FREE        8    /* DONTNEED ile aynı */
#define ZX_MADV_HUGEPAGE    14
#define ZX_MADV_NOHUGEPAGE  15
#define ZX_MADV_DONTDUMP    16
#define ZX_MADV_DODUMP      17
#define ZX_PROT_NONE        0    /* yalnızca adres ayrılır: RAM'e sayılmaz */
#define ZX_PROT_READ        1
#define ZX_PROT_WRITE       2
#define ZX_PROT_EXEC        4
#define ZX_PROT_ALL         7
#define ZX_MAP_SHARED       0x01       /* fd: ZX_SHM_CREATE'ten; diskteki dosya henüz olmaz (-EOPNOTSUPP) */
#define ZX_MAP_PRIVATE      0x02
#define ZX_MAP_FIXED        0x10       /* tam o adres; oradaki eski bölgenin yerine geçer */
#define ZX_MAP_ANONYMOUS    0x20
#define ZX_MAP_NORESERVE    0x4000     /* kabul edilir, etkisizdir: büyük boş alan için ZX_PROT_NONE */
#define ZX_MAP_FIXED_NOREPLACE 0x100000 /* tam o adres; doluysa -EEXIST */

/* ── Thread'ler ─────────────────────────────────────────────────────────────
 * Bir işlemin thread'leri bellek, fd'ler, çalışma dizini, pencereler ve yetkileri paylaşır.
 * getpid hepsinde aynıdır; exit ve programı düşüren hata hepsini bitirir. */
struct zx_thread {
    uint64_t entry, sp;                  /* yazmaçlar sıfır başlar: parametre yığına konur */
    uint64_t tls;                        /* FS (64 bit) ya da GS (32 bit) tabanı */
    uint64_t tid_addr;                   /* 0 değilse: buraya numarası yazılır; biterken sıfırlanıp futex ile uyandırılır */
};
#define ZX_SYS_THREAD       66   /* (ZX_THREAD_*, a, b) */
#define ZX_THREAD_CREATE    0    /* (const struct zx_thread*)   -> thread numarası | -EAGAIN: sınır */
#define ZX_THREAD_EXIT      1    /* (yığın, boy)                -> dönmez; boy 0 değilse o mmap bölgesi bırakılır */
#define ZX_THREAD_SELF      2    /* ()                          -> thread numarası (ilk thread'de pid) */
#define ZX_THREAD_TLS       3    /* (taban)                     -> 0 | -errno */
#define ZX_THREADS_MAX      256  /* bir işlemde */

/* Bekleme sözcüğü: değer hâlâ val ise uyur. Sahte uyanma olabilir, çağıran koşulu yeniden sınar */
struct zx_futex {
    uint64_t addr;                       /* 4'ün katı */
    uint32_t op;                         /* ZX_FUTEX_* */
    uint32_t val;                        /* WAIT: beklenen değer; WAKE: en çok kaç thread */
    int32_t  timeout_ms;                 /* WAIT: <0 süresiz */
    uint32_t bits;                       /* WAKE, bitleri kesişen bekleyenleri uyandırır; her zamanki değer: hepsi 1 */
};
#define ZX_SYS_FUTEX        67   /* (const struct zx_futex*)  -> 0 / uyanan sayısı | -EAGAIN: değer başka | -ETIMEDOUT */
#define ZX_FUTEX_WAIT       0
#define ZX_FUTEX_WAKE       1

/* Paylaşılan bellek: sayfaları RAM'de duran adsız dosya. fd çocuklara geçer, ZX_MAP_SHARED ile eşlenir */
#define ZX_SYS_SHM          68   /* (işlem) */
#define ZX_SHM_CREATE       0    /* -> fd (boş, okunur ve yazılır; boyu ZX_SYS_FTRUNCATE verir) | -errno */
#define ZX_SHM_MAX          0x40000000u      /* bir dosyada en çok 1 GB */

/* Anahtar üretmeye uygun rastgele baytlar. Açılışta yeterli belirsizlik toplanana dek bekler */
#define ZX_SYS_RANDOM       70   /* (void*, boy <= 256, ZX_RANDOM_*) -> boy | -EINVAL: çok büyük | -EAGAIN */
#define ZX_RANDOM_NONBLOCK  1    /* hazır değilse beklemez: -EAGAIN */

/* Dosyanın verilen yerinden oku/yaz; fd'nin yeri değişmez. Boru ve soket: -ESPIPE */
#define ZX_SYS_PREAD        71   /* (fd, struct zx_pio*) -> bayt | -errno */
#define ZX_SYS_PWRITE       72
#define ZX_SYS_FTRUNCATE    73   /* (fd, boy) -> 0 | -errno; büyüyen yer sıfırdır. Diskteki dosya, RAM dosyası ve memfd */
#define ZX_FILE_MAX         0x7FFFFFFFu          /* konum ve boy sınırı */
struct zx_pio { uint64_t buf, len, off; };

/* epoll ve eventfd (kernel/fs/epoll.c). Sayılar Linux'taki gibi */
#define ZX_SYS_FD_NEW       74   /* (ZX_FD_*, sayaç, bayrak) -> fd | -errno */
#define ZX_FD_EPOLL         0
#define ZX_FD_EVENTFD       1
#define ZX_EFD_SEMAPHORE    1    /* okuyan 1 alır, sayaç 1 azalır */
#define ZX_EFD_NONBLOCK     0x4000                /* ZX_O_NONBLOCK: beklemek yerine -EAGAIN */
#define ZX_SYS_EPOLL_CTL    75   /* (epfd, ZX_EPOLL_CTL_*, struct zx_epoll_ctl*) -> 0 | -errno */
#define ZX_SYS_EPOLL_WAIT   76   /* (epfd, struct zx_epoll_wait*) -> hazır sayısı | 0: süre doldu | -errno */
#define ZX_EPOLL_CTL_ADD    1
#define ZX_EPOLL_CTL_DEL    2
#define ZX_EPOLL_CTL_MOD    3
#define ZX_EPOLLIN          0x001
#define ZX_EPOLLPRI         0x002
#define ZX_EPOLLOUT         0x004
#define ZX_EPOLLERR         0x008                 /* ERR ve HUP istenmese de bildirilir */
#define ZX_EPOLLHUP         0x010
#define ZX_EPOLLRDHUP       0x2000
#define ZX_EPOLLONESHOT     0x40000000u           /* bir kez bildirilir, MOD yeniden açar */
#define ZX_EPOLLET          0x80000000u           /* yalnızca yeni bir şey olunca */
struct zx_epoll_event { uint32_t events; uint64_t data; } __attribute__((packed));
struct zx_epoll_ctl   { int32_t fd; uint32_t events; uint64_t data; };
struct zx_epoll_wait  { uint64_t events; int32_t max, timeout_ms; };       /* timeout_ms < 0: süresiz */

/* fd bayrakları (kernel/arch/syscall.c). Komut sayıları Linux'taki gibi */
#define ZX_SYS_FCNTL        77   /* (fd, ZX_F_*, değer) -> değer | -errno */
#define ZX_F_DUPFD          0    /* değerden küçük olmayan en küçük boş fd'ye kopyalar */
#define ZX_F_GETFD          1
#define ZX_F_SETFD          2
#define ZX_F_GETFL          3
#define ZX_F_SETFL          4    /* yalnızca O_NONBLOCK ve O_APPEND değişir */
#define ZX_F_DUPFD_CLOEXEC  1030
#define ZX_FD_CLOEXEC       1    /* fd'nindir, kopyasına geçmez: başlatılan programa ve execve'den sonrasına kalmaz */
#define ZX_SYS_SOCK_ERROR   78   /* (fd) -> bekleyen hata (errno) ve sıfırlar | 0 | -errno: SO_ERROR */

#define ZX_SYS_MAX          80

/* ── Hata kodları (Linux errno değerleriyle birebir) ───────────────────── */
#define ZX_EPERM         1
#define ZX_ENOENT        2
#define ZX_ESRCH         3
#define ZX_EINTR         4
#define ZX_EIO           5
#define ZX_ENXIO         6
#define ZX_E2BIG         7
#define ZX_ENOEXEC       8
#define ZX_EBADF         9
#define ZX_ECHILD       10
#define ZX_EAGAIN       11
#define ZX_ENOMEM       12
#define ZX_EACCES       13
#define ZX_EFAULT       14
#define ZX_EBUSY        16
#define ZX_EEXIST       17
#define ZX_EXDEV        18
#define ZX_ENODEV       19
#define ZX_ENOTDIR      20
#define ZX_EISDIR       21
#define ZX_EINVAL       22
#define ZX_ENFILE       23
#define ZX_EMFILE       24
#define ZX_EFBIG        27
#define ZX_ENOSPC       28
#define ZX_ESPIPE       29
#define ZX_EROFS        30
#define ZX_EMLINK       31
#define ZX_EPIPE        32
#define ZX_ERANGE       34
#define ZX_ENAMETOOLONG 36
#define ZX_ENOLCK       37
#define ZX_ENOSYS       38
#define ZX_ENOTEMPTY    39
#define ZX_ELOOP        40
#define ZX_EPROTO       71
#define ZX_EOVERFLOW    75
#define ZX_EMSGSIZE     90
#define ZX_EPROTOTYPE   91
#define ZX_EPROTONOSUPPORT 93
#define ZX_EOPNOTSUPP   95
#define ZX_EADDRINUSE   98
#define ZX_ENOPROTOOPT  92
#define ZX_ECONNRESET   104
#define ZX_EISCONN      106
#define ZX_ENOTCONN     107
#define ZX_ETIMEDOUT    110
#define ZX_ECONNREFUSED 111
#define ZX_EALREADY     114
#define ZX_EINPROGRESS  115

/* ── open() bayrakları (kernel/include/fcntl.h ile aynı değerler) ──────── */
#define ZX_O_RDONLY    0x0000
#define ZX_O_WRONLY    0x0001
#define ZX_O_RDWR      0x0002
#define ZX_O_ACCMODE   0x0003
#define ZX_O_CREAT     0x0100
#define ZX_O_EXCL      0x0200
#define ZX_O_TRUNC     0x1000
#define ZX_O_APPEND    0x2000
#define ZX_O_NONBLOCK  0x4000    /* socket() türüne de eklenir */
#define ZX_O_CLOEXEC   0x8000

/* ── lseek() whence ─────────────────────────────────────────────────────── */
#define ZX_SEEK_SET 0
#define ZX_SEEK_CUR 1
#define ZX_SEEK_END 2

/* ── st_mode dosya tipleri (POSIX değerleri) ────────────────────────────── */
#define ZX_S_IFMT    0170000
#define ZX_S_IFSOCK  0140000
#define ZX_S_IFLNK   0120000
#define ZX_S_IFREG   0100000
#define ZX_S_IFBLK   0060000
#define ZX_S_IFDIR   0040000
#define ZX_S_IFCHR   0020000
#define ZX_S_IFIFO   0010000
/* stat(): kernel'in kurallarından hesaplanır (FAT32'de yeri yok), chmod yoktur. fstat() yalnızca türü bildirir.
 * 0700 sahibi, 0070 ve 0007 öteki hesaplar */
#define ZX_S_ISUID   0004000 /* başlatanın yetkisiyle sınırlanmaz: bin/sudo.elf */

/* ── Limitler ───────────────────────────────────────────────────────────── */
#define ZX_PATH_MAX      256    /* Sonlandırıcı dahil */
#define ZX_NAME_MAX      128
#define ZX_ARG_MAX       8192   /* argv + envp toplamı (dizeler + işaretçiler) */
#define ZX_ARGV_MAX      64     /* En fazla argüman sayısı */
#define ZX_ENVP_MAX      64     /* En fazla ortam değişkeni sayısı */
#define ZX_OPEN_MAX      1024   /* İşlem başına fd sayısı */

/* ── Paylaşılan yapılar ─────────────────────────────────────────────────── */
struct zx_stat {
    uint32_t st_ino;
    uint32_t st_mode;    /* ZX_S_IF* */
    uint32_t st_size;    /* Bayt */
    uint32_t st_nlink;
};

struct zx_dirent {
    char     d_name[ZX_NAME_MAX];
    uint32_t d_ino;
};

/* sendto()/recvfrom() parametreleri; port ve addr ağ bayt sırasındadır.
 * sendto'da ikisi de 0 ise connect() ile seçilen adrese gider. */
struct zx_msg {
    uintptr_t buf;
    uint32_t len;
    uint32_t flags;      /* ZX_MSG_* */
    uint32_t addr;
    uint16_t port;
    uint16_t reserved;   /* 0 */
};

/* poll() — kernel/include/poll.h ile aynı değerler */
#define ZX_POLLIN    0x001
#define ZX_POLLOUT   0x004
#define ZX_POLLERR   0x008
#define ZX_POLLHUP   0x010
#define ZX_POLLNVAL  0x020
#define ZX_POLL_MAX  ZX_OPEN_MAX

struct zx_pollfd {
    int32_t fd;
    int16_t events;
    int16_t revents;
};

/* ── Masaüstü / Pencere Sistemi API sabitleri ve yapıları ──────────────── */
#define ZX_WIN_MAX            24
#define ZX_WIN_TITLE_MAX      64
#define ZX_WIN_MAX_DIM        2048

/* zx_win_create.x / .y: konumu pencere yöneticisi seçsin */
#define ZX_WIN_POS_AUTO       (-32768)

/* Pencere katmanları */
#define ZX_WIN_LAYER_DESKTOP  0   /* en altta (duvar kağıdı, simgeler) */
#define ZX_WIN_LAYER_NORMAL   1   /* normal uygulama penceresi */
#define ZX_WIN_LAYER_TASKBAR  2   /* en üstte (görev çubuğu / panel). Çerçevesiz ve ekranın üst ya da alt
                                   * kenarına bitişikse yerini ayırır: büyütülen pencere altına girmez */

/* Pencere bayrakları */
#define ZX_WIN_FLAG_NO_CHROME  0x01  /* başlık çubuğu ve kenarlık yok */
#define ZX_WIN_FLAG_NO_RESIZE  0x02  /* boyutlandırma kapalı */
#define ZX_WIN_FLAG_HIDDEN     0x04  /* gizli oluştur */
#define ZX_WIN_FLAG_NO_FOCUS   0x08  /* odak almaz (ör. masaüstü / çubuk) */
#define ZX_WIN_FLAG_FULLSCREEN 0x10  /* bütün ekran, çerçevesiz (yer ve boyut yok sayılır). Odaktayken görev çubuğunun da
                                      * önündedir, odak gidince normal katmana iner; yetki istemez. Program Esc'i okumuyorsa
                                      * ikinci Esc'te kernel arkaya alır */

/* Pencere durumları */
#define ZX_WIN_STATE_NORMAL    0
#define ZX_WIN_STATE_MINIMIZED 1
#define ZX_WIN_STATE_MAXIMIZED 2

/* ZX_SYS_WIN_SET komutları */
#define ZX_WIN_SET_TITLE       1   /* arg = const char * */
#define ZX_WIN_SET_POS         2   /* arg = const struct zx_rect * (x, y) */
#define ZX_WIN_SET_SIZE        3   /* arg = const struct zx_rect * (w, h — içerik) */
#define ZX_WIN_SET_MIN_SIZE    4   /* arg = const struct zx_rect * (w, h) */
#define ZX_WIN_SET_STATE       5   /* arg = ZX_WIN_STATE_* */
#define ZX_WIN_SET_FOCUS       6   /* arg = 0 (öne getir ve odakla) */
#define ZX_WIN_SET_VISIBLE     7   /* arg = 0 / 1 */
#define ZX_WIN_SET_LAYER       8   /* arg = ZX_WIN_LAYER_* */
#define ZX_WIN_SET_RAISE       9   /* arg = 0 (öne getir) */
#define ZX_WIN_SET_MINIMIZE   10   /* arg = 0 (küçült) / 1 (geri getir) */
#define ZX_WIN_SET_CLOSE      11   /* arg = 0: programa ZX_EV_CLOSE gönderir (X düğmesi gibi) */

/* ZX_SYS_WIN_GET komutları */
#define ZX_WIN_GET_INFO        1   /* arg = struct zx_win_info * */
#define ZX_WIN_GET_SCREEN      2   /* win_id = -1, arg = struct zx_screen_info * */
#define ZX_WIN_GET_LIST        3   /* win_id = max_count, arg = struct zx_win_info * -> sayı */
#define ZX_WIN_GET_MOUSE       4   /* win_id = -1, arg = struct zx_mouse_state * */
#define ZX_WIN_GET_FOCUSED     5   /* win_id = -1, arg = 0 -> odaktaki id veya -1 */
#define ZX_WIN_GET_PIXELS      6   /* win_id = -1, arg = const struct zx_grab * : ekranın kopyası. ZX_CAP_UI_SYSTEM */

/* Olay türleri */
#define ZX_EV_NONE             0
#define ZX_EV_KEY_DOWN         1   /* a = ZX_KEY_* veya ASCII (ASCII dışı harfte 0), b = Unicode karakter, mods */
#define ZX_EV_KEY_UP           2
#define ZX_EV_MOUSE_MOVE       3   /* x, y = içerik koordinatı, buttons */
#define ZX_EV_MOUSE_DOWN       4   /* x, y, button = ZX_BTN_* */
#define ZX_EV_MOUSE_UP         5   /* x, y, button = ZX_BTN_* */
#define ZX_EV_MOUSE_WHEEL      6   /* x, y, delta = tekerlek (+ yukarı / - aşağı) */
#define ZX_EV_RESIZE           7   /* x, y = yeni içerik boyutu (en, boy); ardından WIN_MAP çağrılır */
#define ZX_EV_FOCUS            8   /* a = 1 (odak kazandı) / 0 (kaybetti) */
#define ZX_EV_CLOSE            9   /* kapatma isteği (X düğmesi); 3 sn okunmazsa ikinci tık programı sonlandırır */

/* Tuş değiştiricileri */
#define ZX_MOD_SHIFT           0x01
#define ZX_MOD_CTRL            0x02
#define ZX_MOD_CAPS            0x04
#define ZX_MOD_ALT             0x08

/* Fare düğmeleri */
#define ZX_BTN_LEFT            0x01
#define ZX_BTN_RIGHT           0x02
#define ZX_BTN_MIDDLE          0x04

/* Özel tuş kodları (ASCII 0..127 dışındadır) */
#define ZX_KEY_NONE            0
#define ZX_KEY_BACKSPACE       8
#define ZX_KEY_TAB             9
#define ZX_KEY_ENTER           10
#define ZX_KEY_ESC             27
#define ZX_KEY_UP              0x101
#define ZX_KEY_DOWN            0x102
#define ZX_KEY_LEFT            0x103
#define ZX_KEY_RIGHT           0x104
#define ZX_KEY_HOME            0x105
#define ZX_KEY_END             0x106
#define ZX_KEY_PGUP            0x107
#define ZX_KEY_PGDN            0x108
#define ZX_KEY_INSERT          0x109
#define ZX_KEY_DELETE          0x10A
#define ZX_KEY_PRTSC           0x10B   /* yalnızca masaüstü penceresine gider */
#define ZX_KEY_F1              0x111
#define ZX_KEY_F2              0x112
#define ZX_KEY_F3              0x113
#define ZX_KEY_F4              0x114
#define ZX_KEY_F5              0x115
#define ZX_KEY_F6              0x116
#define ZX_KEY_F7              0x117
#define ZX_KEY_F8              0x118
#define ZX_KEY_F9              0x119
#define ZX_KEY_F10             0x11A
#define ZX_KEY_F11             0x11B
#define ZX_KEY_F12             0x11C

/* Paylaşılan GUI yapıları */
struct zx_rect {
    int32_t x, y, w, h;
};

struct zx_win_create {
    int32_t  x, y;
    int32_t  w, h;                 /* içerik alanı genişlik x yükseklik */
    uint32_t flags;                /* ZX_WIN_FLAG_* */
    uint32_t layer;                /* ZX_WIN_LAYER_* */
    char     title[ZX_WIN_TITLE_MAX];
};

struct zx_win_surface {
    uintptr_t pixels;              /* kullanıcı sanal adresi (32bpp 0xAARRGGBB/0x00RRGGBB) */
    uint32_t width;
    uint32_t height;
    uint32_t pitch;                /* satır başına piksel */
    uint32_t byte_size;            /* haritalanan toplam bayt (sayfa katı) */
};

struct zx_event {
    uint32_t type;                 /* ZX_EV_* */
    int32_t  win_id;
    int32_t  x, y;                 /* fare konumu veya resize (w, h) */
    int32_t  a;                    /* key: code, mouse: button, wheel: delta, focus: gained */
    int32_t  b;                    /* key: Unicode karakter (yoksa 0), mouse: buttons mask */
    uint32_t mods;                 /* ZX_MOD_* */
};

struct zx_win_info {
    int32_t  id;
    int32_t  owner_pid;
    int32_t  x, y, w, h;           /* bütün pencere (çerçeve dahil) */
    int32_t  content_w, content_h;
    uint32_t flags;
    uint32_t layer;
    uint32_t state;                /* ZX_WIN_STATE_* */
    uint32_t visible;
    uint32_t focused;
    char     title[ZX_WIN_TITLE_MAX];
};

struct zx_screen_info {
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t titlebar_h;
    uint32_t taskbar_h;            /* üst kenarda ayrılmış yükseklik */
};

struct zx_grab {
    struct zx_rect rect;           /* ekranın içinde olmalı */
    uintptr_t pixels;              /* w * h piksel yazılacak adres (0x00RRGGBB) */
};

struct zx_mouse_state {
    int32_t  x, y;
    uint32_t buttons;              /* ZX_BTN_* */
};

/* ── İşlem başlangıç yığını (crt0'ın gördüğü) ───────────────────────────
 *   [esp+0] = argc
 *   [esp+4] = char **argv   (NULL ile biter)
 *   [esp+8] = char **envp   ("AD=DEĞER", NULL ile biter)
 */

/* /live/tasks metni en çok bu kadardır (yaklaşık 300 görev); okuyan tampon bu boyda olmalı */
#define ZX_TASKS_TEXT 32768

#endif /* ZERUX_ABI_H */
