/* =============================================================================
 * ZeruX OS — System Call (int 0x80) Dispatcher & Core Handlers
 * File: kernel/arch/syscall.c
 * =============================================================================
 *
 * Ring 3 (User Mode) uygulamalarından gelen `int 0x80` kesmelerini karşılayan
 * ve EAX yazmacındaki sistem çağrı numarasına göre ilgili çekirdek fonksiyonuna
 * dallanan ana C dispatcher.
 * =============================================================================
 */

#include "klog.h"
#include "syscall.h"
#include "gdt.h"
#include "idt.h"
#include "serial.h"
#include "vga.h"
#include "security.h"
#include "framebuffer.h"
#include "task.h"
#include "events.h"
#include "scheduler.h"
#include "pcm.h"
#include "shm.h"
#include "epoll.h"
#include "random.h"
#include "smp.h"
#include "vfs.h"
#include "fat32.h"
#include "pipe.h"
#include "keyboard.h"
#include "socket.h"
#include "net.h"
#include "serial.h"
#include "pmm.h"
#include "vmm.h"
#include "timer.h"
#include "sync.h"
#include "window.h"
#include "rtc.h"
#include "version.h"
#include "cpu.h"
#include "filemap.h"

extern void syscall_stub(void);

typedef intptr_t (*syscall_func_t)(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);
static intptr_t sys_close_handle_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);
static syscall_func_t syscall_table[MAX_SYSCALLS];

/* =============================================================================
 * Security Validation Primitives (Ring 3 Pointer Checks)
 * =============================================================================
 */
/* Kernel bu aralığı OKUYACAK */
static int user_readable(task_t *t, uintptr_t addr, uintptr_t len) {
    return vmm_user_range_ok(t->page_directory, addr, len, 0);
}

/* Kernel bu aralığa YAZACAK */
static int user_writable(task_t *t, uintptr_t addr, uintptr_t len) {
    return vmm_user_range_ok(t->page_directory, addr, len, 1);
}

static int strnlen_user(task_t *t, const char *str, uint32_t max_len) {
    if (!str) return -1;
    uint32_t len = 0;
    while (len < max_len) {
        if (len == 0 || (((uintptr_t)str + len) & 0xFFF) == 0) {
            if (!user_readable(t, (uintptr_t)(str + len), 1)) return -1;
        }
        if (str[len] == '\0') return len;
        len++;
    }
    return -1;
}

/* =============================================================================
 * Core Syscall Implementations
 * =============================================================================
 */

/* SYS_WRITE (1): fd, buf, len */
/* SYS_GETPID (2): Return Current Task PID */
static intptr_t sys_getpid_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg1; (void)arg2; (void)arg3;
    task_t *curr = task_get_current();
    return curr ? (int32_t)curr->proc->pid : -1;
}

/* SYS_YIELD (3): Voluntarily Relinquish CPU to Next Task */
static intptr_t sys_yield_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg1; (void)arg2; (void)arg3;
    schedule();
    return 0;
}

/* SYS_SLEEP (4): Non-Blocking Task Sleep Queue */
static intptr_t sys_sleep_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_sleep_ms((uint32_t)arg1);
    return 0;
}

/* SYS_EXIT (5): Task Termination & Zombie Status */
static intptr_t sys_exit_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_exit((int32_t)arg1);
    return 0;
}

/* =============================================================================
 * Aşama 1 — POSIX fd modeli yardımcıları
 * =============================================================================
 * Her işlemin fds[] tablosu task-fd -> global VFS fd eşlemesidir (Linux'taki
 * fdtable -> struct file). Dosya, dizin, pipe ve soketlerin HEPSİ bu tablodan
 * geçer; ZXAPI handle'ları (ZX_HANDLE_BASE+) yalnızca pencere/mutex gibi
 * dosya olmayan nesneler içindir.
 */
#include "zerux/abi.h"

static int fd_slot_alloc(task_t *t, int from) {
    process_t *p = t->proc;
    uint32_t i = from < 0 ? 0 : (uint32_t)from;
    while (i < p->fd_cap && p->fds[i] != TASK_FD_FREE) i++;
    int r = proc_fd_grow(p, i + 1);
    return r < 0 ? r : (int)i;
}

/* Açılmış kernel fd'sini tabloya koyar. Yer açarken değil şimdi aranır: açma uyuyabilir ve
 * başka bir thread boş görünen yeri kapabilir. Yer kalmadıysa kapatılır. */
static int fd_install(task_t *t, int32_t kfd) {
    int slot = fd_slot_alloc(t, 0);
    if (slot < 0) { vfs_close(kfd); return slot; }
    t->proc->fds[slot] = kfd;
    proc_set_cloexec(t->proc, (uint32_t)slot, 0);        /* numaranın eski sahibinden kalmasın */
    return slot;
}

static int fd_install_flags(task_t *t, int32_t kfd, uint32_t flags) {
    int slot = fd_install(t, kfd);
    if (slot >= 0 && (flags & ZX_O_CLOEXEC)) proc_set_cloexec(t->proc, (uint32_t)slot, 1);
    return slot;
}

int syscall_fd_give(int32_t kfd, uint32_t flags) { return fd_install_flags(task_get_current(), kfd, flags); }

/* Kullanıcı yol dizesini doğrular ve cwd'ye göre normalize eder */
static int user_path_resolve(task_t *t, const char *upath, char *out) {
    if (strnlen_user(t, upath, ZX_PATH_MAX) < 0) return -ZX_EFAULT;
    return vfs_path_normalize(t->proc->cwd[0] == '/' ? t->proc->cwd : "/", upath, out, ZX_PATH_MAX);
}

static void console_put(char c) {
    serial_putchar(c);
    vga_putchar(c);
}

/* Program ESC[8m (gizli yazı) gönderdiyse okuduğu tuşlar hatta '*' olarak yankılanır: terminal bu kodu
 * bilmese de, çıktı dosyaya kaydedilse de parola görünmez. ESC[28m ya da programın bitmesi kaldırır. */
static uint32_t g_hidden_pid;

/* Bu iki kod hatta gönderilmez: terminal yıldızları da gizlerdi */
static void console_write(const char *buf, uint32_t n, uint32_t pid) {
    for (uint32_t i = 0; i < n; i++) {
        if (buf[i] == 27 && i + 4 <= n && buf[i + 1] == '[') {
            if (buf[i + 2] == '8' && buf[i + 3] == 'm') { g_hidden_pid = pid; i += 3; continue; }
            if (i + 5 <= n && buf[i + 2] == '2' && buf[i + 3] == '8' && buf[i + 4] == 'm') {
                if (g_hidden_pid == pid) g_hidden_pid = 0;
                i += 4;
                continue;
            }
        }
        console_put(buf[i]);
    }
}

/* Masaüstü açıkken tuşlar odaktaki pencerenindir: konsol girdisi okuyan arka plandaki
 * bir program başka pencereye yazılanı (ör. parolayı) alamaz. */
static int console_has_key(void) { return !fb_is_ready() && keyboard_has_char(); }

/* Konsol stdin'i: basit satır disiplini (yankı + backspace), '\n' veya
 * len dolunca döner. Tam tty katmanı Aşama 2'de (kullanıcı shell'i ile) gelecek. */
static int32_t console_read(char *buf, uint32_t len) {
    uint32_t n = 0;
    int hidden = g_hidden_pid && g_hidden_pid == task_get_current()->proc->pid;
    while (n < len) {
        char c;
        if (console_has_key())       c = keyboard_getchar();
        else if (serial_has_char())  c = serial_getchar();   /* UART konsolundan başlatılan programlar */
        else if (task_sleep_signal(10) < 0) return n ? (int32_t)n : -ZX_EINTR;
        else continue;
        if (c == '\r') c = '\n';
        if (c == '\b' || c == 127) {
            if (n > 0) { n--; console_put('\b'); console_put(' '); console_put('\b'); }
            continue;
        }
        buf[n++] = c;
        console_put(hidden && c != '\n' ? '*' : c);
        if (c == '\n') break;
    }
    return (int32_t)n;
}

int syscall_open(const char *path, uint32_t flags) {
    task_t *curr = task_get_current();
    uint32_t acc = flags & ZX_O_ACCMODE;
    int r = sec_check_path(path, acc != ZX_O_RDONLY || (flags & (ZX_O_CREAT | ZX_O_TRUNC)));
    if (r < 0) return r;

    int slot = fd_slot_alloc(curr, 0);
    if (slot < 0) return slot;

    vfs_node_t *node = vfs_lookup(path);
    if (node && (flags & ZX_O_CREAT) && (flags & ZX_O_EXCL)) return -ZX_EEXIST;

    if (!node) {
        r = vfs_lookup_error();
        if (!(flags & ZX_O_CREAT) || r != -ZX_ENOENT) return r;
        r = vfs_create(path);
        if (r < 0) return r;
        node = vfs_lookup(path);
        if (!node) return -ZX_EIO;
    }

    if (vfs_node_type(node) == VFS_DIRECTORY && acc != ZX_O_RDONLY) return -ZX_EISDIR;

    int32_t kfd = vfs_open(path, flags);
    if (kfd < 0) return -ZX_ENFILE;
    /* Dosya yerinde sıfırlanır: aynı dosyayı açık tutan diğer fd'ler geçerli kalır */
    if ((flags & ZX_O_TRUNC) && acc != ZX_O_RDONLY && (r = vfs_truncate(kfd, 0)) < 0) {
        vfs_close(kfd);
        return r;
    }
    return fd_install_flags(curr, kfd, flags);
}

/* SYS_OPEN (8): (path, flags) -> fd | -errno */
static intptr_t sys_open_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    char path[ZX_PATH_MAX];
    int r = user_path_resolve(curr, (const char *)arg1, path);
    return r < 0 ? r : syscall_open(path, (uint32_t)arg2);
}

/* Açık dosyadan oku (write = 0) ya da yaz. at < 0: fd'nin kendi yerinden, yer ilerler */
static intptr_t file_rw(task_t *t, int32_t kfd, uintptr_t buf, uintptr_t len, int write, int64_t at) {
    if (kfd < 0) return -ZX_EBADF;
    vfs_node_t *node = vfs_get_node(kfd);
    uint32_t type = vfs_node_type(node);
    if (type == VFS_DIRECTORY) return -ZX_EISDIR;
    int is_file = type == VFS_FILE;
    if (is_file && (vfs_fd_flags(kfd) & ZX_O_ACCMODE) == (write ? ZX_O_RDONLY : ZX_O_WRONLY)) return -ZX_EBADF;
    if (at >= 0 && !is_file) return -ZX_ESPIPE;
    if (write && at < 0 && (vfs_fd_flags(kfd) & ZX_O_APPEND)) vfs_seek_end(kfd);
    if (len > ZX_FILE_MAX) len = ZX_FILE_MAX;

    /* Syscall kapısı kesmeleri kapatır; uzun disk okuması sırasında zamanlayıcı,
     * ağ ve fare durmasın. Tampon kullanıcınındır, FAT32'nin kendi kilidi var. */
    if (is_file) {
        mm_pin();
        if (!(write ? user_readable(t, buf, len) : user_writable(t, buf, len))) return -ZX_EFAULT;
        cpu_sti();
    }
    int32_t r = write ? at < 0 ? vfs_write(kfd, (const void *)buf, (uint32_t)len) : vfs_pwrite(kfd, (const void *)buf, (uint32_t)len, (uint32_t)at)
                      : at < 0 ? vfs_read(kfd, (void *)buf, (uint32_t)len) : vfs_pread(kfd, (void *)buf, (uint32_t)len, (uint32_t)at);
    if (is_file) cpu_cli();
    if (!write) return r == -1 ? -ZX_EIO : r;
    if (r == -1) return type == VFS_PIPE ? -ZX_EPIPE : -ZX_EIO;
    return r;   /* bayt sayısı ya da sürücünün verdiği -errno (ör. ENOSPC) */
}

/* SYS_READ (9): (fd, buf, len) -> bayt | 0 (EOF) | -errno */
static intptr_t sys_read_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (arg3 == 0) return 0;
    if (!user_writable(curr, arg2, arg3)) return -ZX_EFAULT;
    int32_t kfd = proc_fd(curr->proc, arg1);
    if (kfd == TASK_FD_CONSOLE_IN) return console_read((char *)arg2, (uint32_t)arg3);
    return file_rw(curr, kfd, arg2, arg3, 0, -1);
}

/* SYS_WRITE (1): (fd, buf, len) -> bayt | -errno */
static intptr_t sys_write_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (arg3 == 0) return 0;
    if (!user_readable(curr, arg2, arg3)) return -ZX_EFAULT;
    int32_t kfd = proc_fd(curr->proc, arg1);
    if (kfd == TASK_FD_CONSOLE_OUT || kfd == TASK_FD_CONSOLE_ERR) {
        console_write((const char *)arg2, (uint32_t)arg3, curr->proc->pid);
        return (int32_t)arg3;
    }
    return file_rw(curr, kfd, arg2, arg3, 1, -1);
}

/* SYS_PREAD (71) / SYS_PWRITE (72): (fd, struct zx_pio*) */
static intptr_t do_pio(task_t *t, uintptr_t fd, struct zx_pio p, int write) {
    int32_t kfd = proc_fd(t->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    if (kfd < 0) return -ZX_ESPIPE;                      /* konsol */
    if (p.off > ZX_FILE_MAX || (uintptr_t)p.len != p.len) return -ZX_EINVAL;
    if (!p.len) return 0;
    if ((uintptr_t)p.buf != p.buf) return -ZX_EFAULT;
    if (!(write ? user_readable(t, (uintptr_t)p.buf, (uintptr_t)p.len) : user_writable(t, (uintptr_t)p.buf, (uintptr_t)p.len))) return -ZX_EFAULT;
    return file_rw(t, kfd, (uintptr_t)p.buf, (uintptr_t)p.len, write, (int64_t)p.off);
}
static intptr_t pio(uintptr_t fd, uintptr_t arg, int write) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (!user_readable(t, arg, sizeof(struct zx_pio))) return -ZX_EFAULT;
    return do_pio(t, fd, *(const struct zx_pio *)arg, write);      /* kopyası: denetlenen ile kullanılan aynı olsun */
}
static intptr_t sys_pread_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3)  { (void)a3; return pio(a1, a2, 0); }
static intptr_t sys_pwrite_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) { (void)a3; return pio(a1, a2, 1); }

/* SYS_FTRUNCATE (73): (fd, boy) */
static intptr_t sys_ftruncate_handler(uintptr_t fd, uintptr_t size, uintptr_t arg3) {
    (void)arg3;
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    int32_t kfd = proc_fd(t->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    vfs_node_t *node = kfd < 0 ? NULL : vfs_get_node(kfd);
    if (vfs_node_type(node) != VFS_FILE || !node->ops || !node->ops->truncate || size > ZX_FILE_MAX ||
        (vfs_fd_flags(kfd) & ZX_O_ACCMODE) == ZX_O_RDONLY) return -ZX_EINVAL;
    cpu_sti();                                           /* büyütmek diske sıfır yazar: uzun sürebilir */
    int r = vfs_truncate(kfd, (uint32_t)size);
    cpu_cli();
    return r;
}

/* SYS_CLOSE (10): (fd) -> 0 | -errno. 0/1/2 de kapatılabilir (POSIX). */
static intptr_t sys_close_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (proc_fd(curr->proc, arg1) == TASK_FD_FREE) return -ZX_EBADF;
    int kfd = curr->proc->fds[arg1], r = 0;
    curr->proc->fds[arg1] = TASK_FD_FREE;                /* önce: iki thread aynı fd'yi iki kez kapatmasın */
    if (kfd >= 0 && (vfs_fd_flags(kfd) & ZX_O_ACCMODE) != ZX_O_RDONLY) r = vfs_sync(kfd);
    proc_close_kfd(curr->proc, kfd);
    return r;                      /* hata olsa da fd kapanmıştır */
}

/* SYS_PIPE (9): fds[2] */
static intptr_t sys_pipe_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    int *fds = (int*)arg1;
    if (!fds) return -1;
    
    task_t *curr = task_get_current();
    if (!curr) return -1;
    
    if (!user_writable(curr, (uintptr_t)fds, 2 * sizeof(int))) return -1; // -EFAULT
    
    int kfd_read, kfd_write;
    if (pipe_create(&kfd_read, &kfd_write) < 0) return -1;
    int tfd0 = fd_install(curr, kfd_read);
    if (tfd0 < 0) { vfs_close(kfd_write); return -1; }
    int tfd1 = fd_install(curr, kfd_write);
    if (tfd1 < 0) { curr->proc->fds[tfd0] = TASK_FD_FREE; vfs_close(kfd_read); return -1; }

    fds[0] = tfd0;
    fds[1] = tfd1;
    
    return 0;
}

/* =============================================================================
 * Socket Syscalls (Phase 2 Networking)
 * =============================================================================
 */
static intptr_t sys_socket_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr || fd_slot_alloc(curr, 0) < 0) return -1;
    int kfd = socket((int)arg1, (int)arg2 & ~ZX_O_CLOEXEC, (int)arg3);
    return kfd < 0 || (kfd = fd_install_flags(curr, kfd, (uint32_t)arg2)) < 0 ? -1 : kfd;
}

static intptr_t sys_bind_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr || proc_fd(curr->proc, arg1) < 0) return -1;
    struct sockaddr_in a;
    if (arg3 < sizeof(a)) return -ZX_EINVAL;
    if (!user_readable(curr, arg2, sizeof(a))) return -1;
    a = *(const struct sockaddr_in *)arg2;               /* denetlenen ile kullanılan aynı olsun */
    int r = sec_check_port(ntohs(a.sin_port));
    return r < 0 ? r : bind(curr->proc->fds[arg1], (const struct sockaddr *)&a, sizeof(a));
}

static intptr_t sys_listen_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr || proc_fd(curr->proc, arg1) < 0) return -1;
    return listen(curr->proc->fds[arg1], (int)arg2);
}

static intptr_t sys_accept_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr || proc_fd(curr->proc, arg1) < 0) return -1;
    
    /* Uzunluk alanı okunur ve yazılır; adres istenmişse ikisi de zorunlu */
    if (arg3 && !user_writable(curr, arg3, sizeof(uint32_t))) return -ZX_EFAULT;
    if (arg2 && (!arg3 || !user_writable(curr, arg2, sizeof(struct sockaddr_in)))) return -ZX_EFAULT;
    
    if (fd_slot_alloc(curr, 0) < 0) return -1;

    int kfd = accept(curr->proc->fds[arg1], (struct sockaddr *)arg2, (uint32_t *)arg3);
    return kfd < 0 ? kfd : fd_install(curr, kfd);
}

static intptr_t sys_connect_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr || proc_fd(curr->proc, arg1) < 0) return -1;
    if (!user_readable(curr, arg2, arg3)) return -1;
    return connect(curr->proc->fds[arg1], (const struct sockaddr *)arg2, (uint32_t)arg3);
}

/* SYS_SENDTO (48) / SYS_RECVFROM (49): (fd, struct zx_msg*) — UDP paketleri */
static intptr_t sys_sendto_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (proc_fd(curr->proc, arg1) < 0) return -ZX_EBADF;
    if (!user_readable(curr, arg2, sizeof(struct zx_msg))) return -ZX_EFAULT;
    struct zx_msg m = *(const struct zx_msg *)arg2;
    if (m.len && !user_readable(curr, m.buf, m.len)) return -ZX_EFAULT;
    return sendto(curr->proc->fds[arg1], (const void *)m.buf, m.len, ntohl(m.addr), ntohs(m.port));
}

static intptr_t sys_recvfrom_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (proc_fd(curr->proc, arg1) < 0) return -ZX_EBADF;
    if (!user_writable(curr, arg2, sizeof(struct zx_msg))) return -ZX_EFAULT;
    struct zx_msg *m = (struct zx_msg *)arg2;
    uintptr_t buf = m->buf;
    uint32_t len = m->len, ip = 0;
    uint16_t port = 0;
    if (len && !user_writable(curr, buf, len)) return -ZX_EFAULT;
    int r = recvfrom(curr->proc->fds[arg1], (void *)buf, len, &ip, &port, !(m->flags & ZX_MSG_DONTWAIT));
    if (r < 0) return r;
    m->addr = htonl(ip);
    m->port = htons(port);
    return r;
}

/* SYS_SPAWN (6): (path, argv) — ortam ebeveynden miras alınır. pid | -errno */
#include "elf.h"
/* Yol önce kernel'e kopyalanır: başlatma sırasında kesmeler açılır, başka bir thread değiştirebilirdi */
static int copy_path(task_t *t, uintptr_t upath, char *out) {
    int n = strnlen_user(t, (const char *)upath, ZX_PATH_MAX);
    if (n < 0) return -ZX_EFAULT;
    kmemcpy(out, (const char *)upath, (uint32_t)n + 1);
    return 0;
}

static intptr_t spawn(uintptr_t upath, uintptr_t argv, uintptr_t envp) {
    task_t *curr = task_get_current();
    char path[ZX_PATH_MAX];
    int32_t r = curr ? copy_path(curr, upath, path) : -ZX_ESRCH;
    if (r < 0) return r;
    cpu_sti();
    r = elf_spawn(path, (const char *const *)argv, (const char *const *)envp, 1);
    cpu_cli();
    return r;
}

static intptr_t sys_spawn_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    return spawn(arg1, arg2, 0);
}

/* SYS_SPAWNVE (33): (path, argv, envp) — envp NULL ise miras. pid | -errno */
static intptr_t sys_spawnve_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    return spawn(arg1, arg2, arg3);
}

/* SYS_READDIR (11): (fd, index, struct zx_dirent *out) -> 1 | 0 (son) | -errno */
static intptr_t sys_readdir_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;

    struct zx_dirent *out = (struct zx_dirent *)arg3;
    if (!user_writable(curr, arg3, sizeof(struct zx_dirent))) return -ZX_EFAULT;
    if (proc_fd(curr->proc, arg1) < 0) return -ZX_EBADF;

    int32_t kfd = proc_fd(curr->proc, arg1);
    vfs_node_t *node = vfs_get_node(kfd);
    if (!node || vfs_node_type(node) != VFS_DIRECTORY) return -ZX_ENOTDIR;

    struct dirent *d = vfs_readdir(kfd, (uint32_t)arg2);
    if (!d) return 0;

    uint32_t i = 0;
    for (; i < ZX_NAME_MAX - 1 && d->name[i]; i++) out->d_name[i] = d->name[i];
    out->d_name[i] = '\0';
    out->d_ino = d->ino;
    return 1;
}

/* SYS_WAITPID (7): (pid) -> çocuğun çıkış kodu | -1 (beklenecek çocuk yok) */
static intptr_t sys_waitpid_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    return task_waitpid((int32_t)arg1);
}

/* =============================================================================
 * Kullanıcı heap'i: sbrk + VirtualAlloc / VirtualFree
 * =============================================================================
 * İkisi de yalnızca [heap_start, USER_HEAP_LIMIT) bölgesinde çalışır. heap_end
 * bu bölgede kullanılan en üst adrestir; üstünde haritalı sayfa bulunmaz.
 */
static uintptr_t page_up(uintptr_t a) { return (a + 0xFFFu) & ~(uintptr_t)0xFFFu; }

#define USER_RW (VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_NOEXEC)

/* SYS_VIRTUAL_ALLOC (21): (addr, size, bayraklar) -> adres | -ZXE_*
 * addr 0 ise heap'in sonundan verilir; değilse aralığın tamamı heap bölgesinde
 * ve boş olmalıdır (var olan bir sayfanın üzerine asla yazılmaz). */
static intptr_t sys_virtual_alloc_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;                          /* her zaman ayrılmış + okunur/yazılır */
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZXE_NOT_SUPPORTED;

    uintptr_t heap_cap = (USER_GUI_BASE < USER_HEAP_LIMIT) ? USER_GUI_BASE : USER_HEAP_LIMIT;
    uintptr_t start = arg1 ? (arg1 & ~(uintptr_t)0xFFFu) : page_up(curr->proc->heap_end);
    if (arg2 == 0 || start < page_up(curr->proc->heap_start) || start >= heap_cap) return -ZXE_INVALID_PARAMETER;
    uintptr_t lead = arg1 & 0xFFFu;       /* sayfa içinden başlayan istek son sayfayı da kapsasın */
    if (arg2 > heap_cap - start - lead) return arg1 ? -ZXE_INVALID_PARAMETER : -ZXE_NO_MEMORY;
    uintptr_t end = page_up(start + lead + arg2);

    /* Heap'in sonu bir mmap bölgesinin üstüne geçemez */
    if (vmm_regions_hit(&curr->proc->regions, start < curr->proc->heap_end ? start : curr->proc->heap_end, end)) return arg1 ? -ZXE_INVALID_PARAMETER : -ZXE_NO_MEMORY;
    for (uintptr_t va = start; va < end; va += VMM_PAGE_SIZE) {
        if (vmm_user_range_ok(curr->page_directory, va, 1, 0)) return -ZXE_INVALID_PARAMETER;
    }
    if (vmm_user_map(curr->page_directory, start, end, USER_RW) < 0) return -ZXE_NO_MEMORY;
    if (end > curr->proc->heap_end) curr->proc->heap_end = end;
    return (intptr_t)start;
}

/* SYS_VIRTUAL_FREE (22): (addr, size, tür) -> 0 | -ZXE_*
 * Aralığın her sayfası bu işlemin heap'inde ve ayrılmış olmalı; değilse
 * hiçbirine dokunulmaz. */
static intptr_t sys_virtual_free_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZXE_NOT_SUPPORTED;

    uintptr_t limit = page_up(curr->proc->heap_end);
    if (arg2 == 0 || arg1 < page_up(curr->proc->heap_start) || arg1 >= limit || arg2 > limit - arg1 ||
        !user_writable(curr, arg1, arg2)) return -ZXE_INVALID_PARAMETER;
    vmm_user_unmap(curr->page_directory, arg1 & ~(uintptr_t)0xFFFu, page_up(arg1 + arg2));
    return 0;
}

/* Nesneyi işlemin tablosuna koyar; nesnenin sahipliği tabloya geçer.
 * Tablo doluysa nesne yok edilir. handle | -ZXE_NO_MEMORY */
static int32_t handle_give(task_t *t, zx_kernel_object_t *obj) {
    if (!obj) return -ZXE_NO_MEMORY;
    uint32_t h = zx_handle_alloc(&t->proc->handle_table, obj);
    zx_obj_deref(obj);
    return h == 0xFFFFFFFFu ? -ZXE_NO_MEMORY : (int32_t)h;
}

/* SYS_SYNC (26): mutex / semafor / bekleme */
static intptr_t sys_sync_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZXE_NOT_SUPPORTED;

    switch (arg1) {
        case 0:   /* CREATE_MUTEX: (initial_owner, ad — kullanılmıyor) */
            return handle_give(curr, k_mutex_create(arg2 != 0));
        case 1:   /* RELEASE_MUTEX: (handle) */
            return k_mutex_unlock(zx_handle_get(&curr->proc->handle_table, (uint32_t)arg2, ZX_OBJ_MUTEX));
        case 2: { /* CREATE_SEMAPHORE: (initial, max); max 0 = sınırsız */
            int32_t initial = (int32_t)arg2, max = (int32_t)arg3;
            if (initial < 0 || max < 0 || (max > 0 && initial > max)) return -ZXE_INVALID_PARAMETER;
            return handle_give(curr, k_sem_create(initial, max));
        }
        case 3:   /* RELEASE_SEMAPHORE: (handle, adet) */
            return k_sem_release(zx_handle_get(&curr->proc->handle_table, (uint32_t)arg2, ZX_OBJ_SEMAPHORE), (int32_t)arg3, NULL);
        case 4: { /* WAIT_SINGLE_OBJECT: (handle, ms) */
            zx_kernel_object_t *obj = zx_handle_get(&curr->proc->handle_table, (uint32_t)arg2, ZX_OBJ_UNKNOWN);
            if (!obj) return -ZXE_INVALID_HANDLE;
            zx_obj_ref(obj);                 /* beklerken başka bir thread handle'ı kapatabilir */
            curr->held_obj = obj;
            switch (obj->type) {
                case ZX_OBJ_MUTEX:     return k_mutex_lock(obj, (uint32_t)arg3);
                case ZX_OBJ_SEMAPHORE: return k_sem_wait(obj, (uint32_t)arg3);
                case ZX_OBJ_EVENT:     return k_event_wait(obj, (uint32_t)arg3);
                default:               return -ZXE_INVALID_HANDLE;   /* beklenebilir bir nesne değil */
            }
        }
        default: return -ZXE_NOT_SUPPORTED;
    }
}

/* SYS_IPC (27): yalnızca olay (event) nesneleri. Paylaşılan bellek ve adlandırılmış
 * pipe henüz yok; sahte handle vermek yerine "desteklenmiyor" döner. */
static intptr_t sys_ipc_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZXE_NOT_SUPPORTED;
    switch (arg1) {
        case 7:  return handle_give(curr, k_event_create(arg2 != 0, arg3 != 0));
        case 8:  return k_event_set(zx_handle_get(&curr->proc->handle_table, (uint32_t)arg2, ZX_OBJ_EVENT));
        case 9:  return k_event_reset(zx_handle_get(&curr->proc->handle_table, (uint32_t)arg2, ZX_OBJ_EVENT));
        default: return -ZXE_NOT_SUPPORTED;
    }
}

/* VirtualProtect (23), Thread (25), DeviceIoControl (28): ZXAPI karşılıkları yazılmadı (thread için: 66).
 * Başarı döndürmek programı var olmayan bir korumaya/thread'e inandırırdı. */
static intptr_t sys_not_supported_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg1; (void)arg2; (void)arg3;
    return -ZXE_NOT_SUPPORTED;
}

/* Heap'in sonunu taşır: 0 | -1 (sınır dışı ya da bellek yok; heap değişmedi) */
static int heap_resize(task_t *curr, uintptr_t new_end) {
    uintptr_t heap_cap = (USER_GUI_BASE < USER_HEAP_LIMIT) ? USER_GUI_BASE : USER_HEAP_LIMIT;
    uintptr_t old_end = curr->proc->heap_end;
    if (new_end < curr->proc->heap_start || (new_end > old_end && new_end > heap_cap)) return -1;

    if (new_end > old_end) {
        if (vmm_regions_hit(&curr->proc->regions, old_end, page_up(new_end))) return -1;
        if (vmm_user_map(curr->page_directory, page_up(old_end), page_up(new_end), USER_RW) < 0) return -1;
    } else {
        vmm_user_unmap(curr->page_directory, page_up(new_end), page_up(old_end));
    }
    curr->proc->heap_end = new_end;
    return 0;
}

/* SYS_SBRK (13): (artış) -> eski heap sonu | -1 */
static intptr_t sys_sbrk_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    int32_t increment = (int32_t)arg1;
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -1;
    uintptr_t old_end = curr->proc->heap_end, new_end = old_end + (uintptr_t)(intptr_t)increment;
    if (increment > 0 ? new_end < old_end : new_end > old_end) return -1;        /* adres taştı */
    return heap_resize(curr, new_end) < 0 ? -1 : (intptr_t)old_end;
}

/* =============================================================================
 * mmap / munmap / mprotect (kernel/mm/region.c)
 * =============================================================================
 */
/* Bölgelerin konabileceği yer: 64 bitte ayrı alan, 32 bitte heap'in sonu ile pencereler arası */
static uintptr_t mmap_lo(const task_t *t) { return VMM_MMAP_BASE == VMM_USER_BASE ? page_up(t->proc->heap_end) : VMM_MMAP_BASE; }
static uintptr_t mmap_hi(void)            { return VMM_MMAP_BASE == VMM_USER_BASE ? USER_GUI_BASE : VMM_MMAP_END; }

/* Silinen dosyanın içeriğini saklayan dosya sisteminde (ext2) sayfalar dokunuldukça gelir ve paylaşılır */
static intptr_t mmap_pages(task_t *t, const struct zx_mmap *m, vfs_node_t *node) {
    filemap_t *file = filemap_open(node);
    if (!file) return -ZX_ENOMEM;
    intptr_t r = vmm_mmap_file(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), (uintptr_t)m->addr, (uintptr_t)m->len, m->prot, m->flags, file, m->offset);
    filemap_drop(file);                          /* payı artık bölgede */
    return r;
}

/* Dosyadan özel eşleme: içerik bir kez okunur, sonrası programın kendi belleğidir. Dosyanın sonundan ötesi sıfırdır */
static intptr_t mmap_file(task_t *t, const struct zx_mmap *m, int32_t kfd) {
    vfs_node_t *node = kfd < 0 ? NULL : vfs_get_node(kfd);
    if (!node || vfs_node_type(node) != VFS_FILE) return -ZX_ENODEV;
    if ((vfs_fd_flags(kfd) & ZX_O_ACCMODE) == ZX_O_WRONLY) return -ZX_EACCES;
    if ((m->offset & 0xFFFu) || (m->prot & ~(uint32_t)ZX_PROT_ALL)) return -ZX_EINVAL;
    if (ARCH_LINUX && (node->flags & VFS_KEEPS)) return mmap_pages(t, m, node);
    if (m->flags & ZX_MAP_SHARED) return -ZX_EOPNOTSUPP;

    intptr_t at = vmm_mmap(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), (uintptr_t)m->addr, (uintptr_t)m->len,
                           ZX_PROT_READ | ZX_PROT_WRITE, m->flags);
    if (at <= 0) return at;
    uintptr_t len = page_up((uintptr_t)m->len), done = 0;
    int32_t r = 1;
    cpu_sti();                                   /* bkz. sys_read_handler */
    while (r > 0 && done < len && m->offset + done <= 0xFFFFFFFFu) {
        uint32_t part = len - done < 65536u ? (uint32_t)(len - done) : 65536u;
        r = vfs_pread(kfd, (void *)((uintptr_t)at + done), part, (uint32_t)(m->offset + done));
        if (r > 0) done += (uint32_t)r;
    }
    cpu_cli();
    if (r >= 0 && m->prot != (ZX_PROT_READ | ZX_PROT_WRITE)) r = vmm_mprotect(t->page_directory, &t->proc->regions, (uintptr_t)at, len, m->prot);
    if (r >= 0) return at;
    vmm_munmap(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), (uintptr_t)at, len);
    return -ZX_EIO;
}

static intptr_t do_mmap(task_t *t, struct zx_mmap m) {
    uint32_t kind = m.flags & ~(uint32_t)(ZX_MAP_FIXED | ZX_MAP_FIXED_NOREPLACE | ZX_MAP_NORESERVE | ZX_MAP_ANONYMOUS);
    if (kind != ZX_MAP_PRIVATE && kind != ZX_MAP_SHARED) return -ZX_EINVAL;
    /* Bellek sözünü hesaba yazmamak Linux programlarına özgüdür. Dosyayı kernel okur: orada bellek bitemez */
    if (!t->proc->linux_abi || !(m.flags & ZX_MAP_ANONYMOUS)) m.flags &= ~(uint32_t)ZX_MAP_NORESERVE;
    if ((uintptr_t)m.addr != m.addr) return -ZX_EINVAL;
    if ((uintptr_t)m.len != m.len) return -ZX_ENOMEM;
    if (!(m.flags & ZX_MAP_ANONYMOUS)) {
        if (m.fd < 0 || proc_fd(t->proc, (uint32_t)m.fd) == TASK_FD_FREE) return -ZX_EBADF;
        int32_t kfd = t->proc->fds[m.fd];
        if (kfd >= 0 && t->proc->threads > 1 && vfs_fd_ref(kfd) >= 0) t->held_fd = kfd + 1;      /* bkz. uses_fd */
        if (kind == ZX_MAP_PRIVATE) return mmap_file(t, &m, kfd);
        vfs_node_t *file = kfd < 0 ? NULL : vfs_get_node(kfd);
        if (!shm_is(file)) return file && (file->flags & VFS_KEEPS) && vfs_node_type(file) == VFS_FILE ? mmap_file(t, &m, kfd) : -ZX_EOPNOTSUPP;
        t->proc->shares = 1;
        return vmm_mmap_shared(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), (uintptr_t)m.addr, (uintptr_t)m.len, m.prot, m.flags, file, m.offset);
    }
    if (kind == ZX_MAP_SHARED && t->proc->linux_abi) {           /* fork'tan sonra da ortak: adı olmayan bir memfd */
        vfs_node_t *file = shm_new();
        intptr_t r = !file ? -ZX_ENOMEM : m.len > ZX_SHM_MAX ? -ZX_ENOMEM : shm_resize(file, (uint32_t)m.len);
        t->proc->shares = 1;
        if (r == 0) r = vmm_mmap_shared(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), (uintptr_t)m.addr, (uintptr_t)m.len, m.prot, m.flags & ~(uint32_t)ZX_MAP_ANONYMOUS, file, 0);
        if (file) file->ops->close(file);                         /* çerçeveler eşlemede yaşar */
        return r;
    }
    /* ZeruX programının çocuğu belleğini almaz (fork yok): adsız ortak bellek özel bellekten farksızdır */
    return vmm_mmap(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), (uintptr_t)m.addr, (uintptr_t)m.len, m.prot, m.flags);
}

static intptr_t sys_mmap_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (!user_readable(t, arg1, sizeof(struct zx_mmap))) return -ZX_EFAULT;
    return do_mmap(t, *(const struct zx_mmap *)arg1);
}

static intptr_t sys_munmap_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    return vmm_munmap(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), arg1, arg2);
}

static intptr_t sys_mprotect_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (arg3 & ~(uintptr_t)ZX_PROT_ALL) return -ZX_EINVAL;
    return vmm_mprotect(t->page_directory, &t->proc->regions, arg1, arg2, (uint32_t)arg3);
}

static intptr_t sys_madvise_handler(uintptr_t addr, uintptr_t len, uintptr_t advice) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    return vmm_madvise(t->page_directory, &t->proc->regions, addr, len, advice > 0xFFFFu ? 0xFFFFu : (uint32_t)advice);
}

static intptr_t sys_random_handler(uintptr_t buf, uintptr_t len, uintptr_t flags) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (len > 256 || (flags & ~(uintptr_t)ZX_RANDOM_NONBLOCK)) return -ZX_EINVAL;
    if (!random_ready() && flags) return -ZX_EAGAIN;
    random_wait();                                   /* adres bundan sonra sınanır: uyurken kaldırılabilir */
    if (!len) return 0;
    if (!user_writable(t, buf, len)) return -ZX_EFAULT;
    random_bytes((void *)buf, (uint32_t)len);
    return (intptr_t)len;
}

/* SYS_THREAD (66): (ZX_THREAD_*, a, b) */
static intptr_t sys_thread_handler(uintptr_t op, uintptr_t a, uintptr_t b) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    switch (op) {
        case ZX_THREAD_CREATE: {
            if (!user_readable(t, a, sizeof(struct zx_thread))) return -ZX_EFAULT;
            struct zx_thread arg = *(const struct zx_thread *)a;
            return user_thread_create(&arg);
        }
        case ZX_THREAD_EXIT:                 /* bağımsız thread'in yığınını bekleyen yok: burada bırakılır */
            if (b) vmm_munmap(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), a, b);
            task_exit_thread();
            return 0;
        case ZX_THREAD_SELF: return (int32_t)t->pid;
        case ZX_THREAD_TLS:
            if (a && !user_writable(t, a, sizeof(uintptr_t))) return -ZX_EFAULT;
            t->tls = a;
            arch_set_tls(a);
            return 0;
        default: return -ZX_EINVAL;
    }
}

/* SYS_FUTEX (67): (const struct zx_futex*) */
static intptr_t sys_futex_handler(uintptr_t a, uintptr_t b, uintptr_t c) {
    (void)b; (void)c;
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (!user_readable(t, a, sizeof(struct zx_futex))) return -ZX_EFAULT;
    struct zx_futex f = *(const struct zx_futex *)a;
    return futex_op(&f);
}

/* SYS_CREAT_LEGACY (19): ESKİ arayüz — dosyayı (yoksa) oluşturur, 0 | -errno döner.
 * Yeni kod open(path, O_CREAT|O_WRONLY|O_TRUNC) kullanmalı. Artık yalnızca
 * /disk/fat0 kökü değil, cwd'ye göre herhangi bir yazılabilir dizin desteklenir. */

/* SYS_CLOSE_HANDLE (20): ZXAPI nesne handle'ı. Handle'lar ZX_HANDLE_BASE'den
 * başlar; daha küçük bir değer POSIX fd kabul edilir ve close() gibi kapanır. */
static intptr_t sys_close_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);

static intptr_t sys_close_handle_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    uint32_t handle = (uint32_t)arg1;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;

    if (handle < ZX_HANDLE_BASE) {
        return sys_close_handler(handle, 0, 0);
    }

    extern int zx_handle_close(zx_handle_table_t *table, uint32_t handle);
    int res = zx_handle_close(&curr->proc->handle_table, handle);
    if (res < 0) {
        return -6; /* -ZX_ERROR_INVALID_HANDLE (ZXAPI hata alanı) */
    }
    return 0; /* ZX_SUCCESS */
}

static intptr_t sys_creat_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;

    char path[ZX_PATH_MAX];
    int r = user_path_resolve(curr, (const char *)arg1, path);
    if (r == 0) r = sec_check_path(path, 1);
    if (r < 0) return r;

    vfs_node_t *node = vfs_lookup(path);
    if (node) return (vfs_node_type(node) == VFS_DIRECTORY) ? -ZX_EISDIR : 0;  /* idempotent */
    return vfs_create(path);
}

/* SYS_GUI (29): pencere. Handle'ın ptr alanı penceredir; pencere X ile
 * kapatılırsa on_destroy ptr'yi boşaltır, böylece sarkan işaretçi kalmaz. */
static void gui_window_closed(window_t *win) {
    zx_kernel_object_t *obj = win->app_data;
    if (obj) obj->ptr = NULL;
}

/* Handle kapandı ya da işlem bitti: pencereyi masaüstü thread'i yok eder
 * (o anda çiziyor olabilir). */
static void gui_window_release(void *ptr) {
    window_t *win = ptr;
    win->on_destroy = NULL;
    win->app_data = NULL;
    win->close_requested = true;
}

static int32_t gui_create_window(task_t *curr, uintptr_t ucs) {
    /* ZX_CREATE_STRUCT: [2] başlık, [4..7] x, y, genişlik, yükseklik */
    if (!user_readable(curr, ucs, 8 * sizeof(uint32_t))) return -ZXE_INVALID_PARAMETER;
    const uint32_t *cs = (const uint32_t *)ucs;
    int32_t w = (int32_t)cs[6], h = (int32_t)cs[7];
    if (w < 1 || h <= WM_TITLEBAR_H || w > 2048 || h > 2048) return -ZXE_INVALID_PARAMETER;

    char title[WM_TITLE_MAXLEN] = "Window";
    if (cs[2]) {
        const char *ut = (const char *)(uintptr_t)cs[2];
        if (strnlen_user(curr, ut, ZX_PATH_MAX) < 0) return -ZXE_INVALID_PARAMETER;
        uint32_t i = 0;
        for (; ut[i] && i < sizeof(title) - 1; i++) title[i] = ut[i];
        title[i] = '\0';
    }

    int32_t id = wm_create_window(title, (int32_t)cs[4], (int32_t)cs[5], w, h);
    if (id < 0) return -ZXE_NO_MEMORY;
    /* Bundan sonraki her hata yolunda nesnenin yıkıcısı pencereyi de kapatır */
    zx_kernel_object_t *obj = zx_obj_create(ZX_OBJ_WINDOW, wm_get_window(id), gui_window_release);
    if (obj) {
        wm_set_app_data(id, obj);
        wm_set_destroy_handler(id, gui_window_closed);
    }
    return handle_give(curr, obj);
}

static intptr_t sys_gui_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZXE_NOT_SUPPORTED;
    if (arg1 == 0) return gui_create_window(curr, arg2);
    if (arg1 == 3) return 0;             /* GetMessage: mesaj kuyruğu yok -> "QUIT" */
    return -ZXE_NOT_SUPPORTED;
}

/* SYS_TIME (30): 0 = açılıştan beri geçen tick (10 ms), 1 = RTC -> SYSTEMTIME (7 x uint16) */
static intptr_t sys_time_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (arg1 == 0) return (int32_t)timer_get_ticks();
    if (arg1 == ZX_TIME_NS) {
        if (!curr || !user_writable(curr, arg2, sizeof(uint64_t))) return -ZX_EFAULT;
        *(uint64_t *)arg2 = timer_get_ns();
        return 0;
    }
    if (arg1 != 1 || !curr) return -ZXE_NOT_SUPPORTED;
    if (!user_writable(curr, arg2, 7 * sizeof(uint16_t))) return -ZXE_INVALID_PARAMETER;

    rtc_time_t now;
    rtc_read_time(&now);
    uint16_t *t = (uint16_t *)arg2;
    t[0] = now.year; t[1] = now.month;  t[2] = now.day;
    t[3] = now.hour; t[4] = now.minute; t[5] = now.second;
    t[6] = 0;                            /* RTC milisaniye vermez */
    return 0;
}

/* SYS_INFO (31): sürüm (32 bayt), toplam bayt, boş bayt, çalışma süresi (sn) */
static intptr_t sys_info_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (arg1 != 0 || !curr) return -ZXE_NOT_SUPPORTED;
    if (!user_writable(curr, arg2, 44)) return -ZXE_INVALID_PARAMETER;

    static const char ver[32] = "ZeruX " ZERUX_VERSION;
    char *out = (char *)arg2;
    for (uint32_t i = 0; i < sizeof(ver); i++) out[i] = ver[i];
    uint32_t *info = (uint32_t *)arg2;
    /* Alanlar 32 bit bayt sayısıdır: 4 GB ve üstü en büyük değer olarak görünür (tamı: /live/meminfo) */
    uint32_t total = pmm_get_total_blocks(), left = vmm_pages_available() + filemap_pages();
    info[8]  = total >= 0x100000u ? 0xFFFFF000u : total * PMM_PAGE_SIZE;
    info[9]  = left  >= 0x100000u ? 0xFFFFF000u : left * PMM_PAGE_SIZE;
    info[10] = timer_get_uptime_ms() / 1000;
    return 0;
}

/* SYS_ENV (32): Kullanılmıyor — ortam değişkenleri libc'de (environ) tutulur;
 * kernel yalnızca spawnve/execve ile verilen envp'yi yeni işleme aktarır. */
static intptr_t sys_env_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg1; (void)arg2; (void)arg3;
    return -ZX_ENOSYS;
}

/* =============================================================================
 * Aşama 1 — Yeni POSIX çağrıları (33..45)
 * =============================================================================
 */
static void fill_stat(vfs_node_t *node, struct zx_stat *st) {
    st->st_ino   = node ? node->inode : 0;
    st->st_size  = node ? node->length : 0;
    st->st_nlink = 1;
    switch (vfs_node_type(node)) {
        case VFS_DIRECTORY:   st->st_mode = ZX_S_IFDIR; st->st_size = 0; break;
        case VFS_CHARDEVICE:  st->st_mode = ZX_S_IFCHR; break;
        case VFS_BLOCKDEVICE: st->st_mode = ZX_S_IFBLK; break;
        case VFS_PIPE:        st->st_mode = ZX_S_IFIFO; break;
        default:              st->st_mode = ZX_S_IFREG; break;
    }
}

int syscall_stat(const char *path, struct zx_stat *st) {
    int r = sec_check_visit(path);
    if (r < 0) return r;
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return vfs_lookup_error();
    char owner[ZX_USER_MAX];
    fill_stat(node, st);
    st->st_mode |= sec_mode(path, st->st_mode == ZX_S_IFDIR, owner);
    return 0;
}

int syscall_fstat(uintptr_t fd, struct zx_stat *st) {
    int32_t kfd = proc_fd(task_get_current()->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    if (kfd < 0) {   /* konsol */
        st->st_ino = 0; st->st_size = 0; st->st_nlink = 1; st->st_mode = ZX_S_IFCHR;
        return 0;
    }
    vfs_node_t *node = vfs_get_node(kfd);
    if (!node) return -ZX_EBADF;
    fill_stat(node, st);
    return 0;
}

/* SYS_STAT (35): (path, struct zx_stat*) */
static intptr_t sys_stat_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (!user_writable(curr, arg2, sizeof(struct zx_stat))) return -ZX_EFAULT;

    char path[ZX_PATH_MAX];
    int r = user_path_resolve(curr, (const char *)arg1, path);
    return r < 0 ? r : syscall_stat(path, (struct zx_stat *)arg2);
}

/* SYS_FSTAT (36): (fd, struct zx_stat*) */
static intptr_t sys_fstat_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (!user_writable(curr, arg2, sizeof(struct zx_stat))) return -ZX_EFAULT;
    return syscall_fstat(arg1, (struct zx_stat *)arg2);
}

/* SYS_LSEEK (37): (fd, offset, whence) -> yeni ofset | -errno */
static intptr_t sys_lseek_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (proc_fd(curr->proc, arg1) == TASK_FD_FREE) return -ZX_EBADF;
    int32_t kfd = proc_fd(curr->proc, arg1);
    if (kfd < 0) return -ZX_ESPIPE;   /* konsol */
    return vfs_lseek(kfd, (int32_t)arg2, (int)arg3);
}

static int fd_dup(task_t *t, uintptr_t fd, int from, int cloexec) {
    if (proc_fd(t->proc, fd) == TASK_FD_FREE) return -ZX_EBADF;
    int slot = fd_slot_alloc(t, from);
    if (slot < 0) return slot;
    int32_t kfd = proc_fd(t->proc, fd);
    if (kfd >= 0 && vfs_fd_ref(kfd) < 0) return -ZX_EBADF;
    t->proc->fds[slot] = kfd;
    proc_set_cloexec(t->proc, (uint32_t)slot, cloexec);
    return slot;
}

/* SYS_DUP (38): (fd) -> en küçük boş fd */
static intptr_t sys_dup_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *curr = task_get_current();
    return curr ? fd_dup(curr, arg1, 0, 0) : -ZX_ESRCH;
}

/* SYS_FCNTL (77): (fd, ZX_F_*, değer) */
static intptr_t sys_fcntl_handler(uintptr_t fd, uintptr_t cmd, uintptr_t arg) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    int32_t kfd = proc_fd(t->proc, fd);
    if (kfd == TASK_FD_FREE) return -ZX_EBADF;
    switch (cmd) {
        case ZX_F_DUPFD: case ZX_F_DUPFD_CLOEXEC:
            return arg >= TASK_MAX_FDS ? -ZX_EINVAL : fd_dup(t, fd, (int)arg, cmd == ZX_F_DUPFD_CLOEXEC);
        case ZX_F_GETFD: return proc_cloexec(t->proc, (uint32_t)fd) ? ZX_FD_CLOEXEC : 0;
        case ZX_F_SETFD: proc_set_cloexec(t->proc, (uint32_t)fd, (arg & ZX_FD_CLOEXEC) != 0); return 0;
        case ZX_F_GETFL:
            if (kfd < 0) return kfd == TASK_FD_CONSOLE_IN ? ZX_O_RDONLY : ZX_O_WRONLY;
            return (intptr_t)(vfs_fd_flags(kfd) & (ZX_O_ACCMODE | ZX_O_APPEND | ZX_O_NONBLOCK));
        case ZX_F_SETFL:
            if (kfd < 0) return arg & ZX_O_NONBLOCK ? -ZX_EINVAL : 0;       /* konsol okuması hep bekler */
            vfs_fd_set_flags(kfd, (uint32_t)arg);
            return 0;
        default: return -ZX_EINVAL;
    }
}

/* SYS_SOCK_ERROR (78): (fd) */
static intptr_t sys_sock_error_handler(uintptr_t fd, uintptr_t a2, uintptr_t a3) {
    (void)a2; (void)a3;
    task_t *t = task_get_current();
    int32_t kfd = t ? proc_fd(t->proc, fd) : TASK_FD_FREE;
    return kfd == TASK_FD_FREE ? -ZX_EBADF : socket_error(kfd);
}

/* SYS_DUP2 (39): (oldfd, newfd) -> newfd. newfd açıksa önce kapatılır. */
static intptr_t sys_dup2_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (proc_fd(curr->proc, arg1) == TASK_FD_FREE) return -ZX_EBADF;
    if (arg2 >= TASK_MAX_FDS) return -ZX_EBADF;
    if (arg1 == arg2) return (int32_t)arg2;
    int r = proc_fd_grow(curr->proc, (uint32_t)arg2 + 1);
    if (r < 0) return r;

    int32_t kfd = proc_fd(curr->proc, arg1);
    if (kfd >= 0 && vfs_fd_ref(kfd) < 0) return -ZX_EBADF;
    int32_t old = curr->proc->fds[arg2];
    curr->proc->fds[arg2] = kfd;
    if (old != TASK_FD_FREE) proc_close_kfd(curr->proc, old);
    proc_set_cloexec(curr->proc, (uint32_t)arg2, 0);
    return (int32_t)arg2;
}

/* SYS_CHDIR (40): (path) */
static intptr_t sys_chdir_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    char path[ZX_PATH_MAX];
    int r = user_path_resolve(curr, (const char *)arg1, path);
    return r < 0 ? r : syscall_chdir(path);
}

int syscall_chdir(const char *path) {
    task_t *curr = task_get_current();
    int r = sec_check_path(path, 0);                     /* içi listelenemeyen klasöre girilmez */
    if (r < 0) return r;
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return vfs_lookup_error();
    if (vfs_node_type(node) != VFS_DIRECTORY) return -ZX_ENOTDIR;
    uint32_t i = 0;
    for (; path[i] && i < TASK_CWD_MAX - 1; i++) curr->proc->cwd[i] = path[i];
    curr->proc->cwd[i] = '\0';
    return 0;
}

/* SYS_GETCWD (41): (buf, size) -> uzunluk (sonlandırıcı hariç) | -ERANGE */
static intptr_t sys_getcwd_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (arg2 == 0) return -ZX_EINVAL;
    if (!user_writable(curr, arg1, arg2)) return -ZX_EFAULT;
    const char *cwd = curr->proc->cwd[0] == '/' ? curr->proc->cwd : "/";
    uint32_t len = 0;
    while (cwd[len]) len++;
    if (len + 1 > arg2) return -ZX_ERANGE;
    char *out = (char *)arg1;
    for (uint32_t i = 0; i <= len; i++) out[i] = cwd[i];
    return (int32_t)len;
}

/* SYS_MKDIR (42) / SYS_UNLINK (43) / SYS_RMDIR (44): (path) */
int syscall_path_op(const char *path, int which) {
    int r = sec_check_path(path, 1);
    if (r < 0) return r;
    if (path[1] == '\0') return -ZX_EBUSY;   /* kök */
    switch (which) {
        case 0:  return vfs_mkdir(path);
        case 1:  return vfs_unlink(path);
        default: return vfs_rmdir(path);
    }
}

static int32_t sys_path_op(uintptr_t upath, int which) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    char path[ZX_PATH_MAX];
    int r = user_path_resolve(curr, (const char *)upath, path);
    return r < 0 ? r : syscall_path_op(path, which);
}
static intptr_t sys_mkdir_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3)  { (void)a2; (void)a3; return sys_path_op(a1, 0); }
static intptr_t sys_unlink_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) { (void)a2; (void)a3; return sys_path_op(a1, 1); }
static intptr_t sys_rmdir_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3)  { (void)a2; (void)a3; return sys_path_op(a1, 2); }

/* SYS_UMOUNT (60): (yol) */
static intptr_t sys_umount_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    (void)a2; (void)a3;
    char path[ZX_PATH_MAX];
    int r = user_path_resolve(task_get_current(), (const char *)a1, path);
    if (r == 0) r = sec_check(ZX_CAP_FILES, path);
    return r < 0 ? r : fat32_unmount(path);
}

/* SYS_PCM_OPEN (61): () -> fd */
static intptr_t sys_pcm_open_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    (void)a1; (void)a2; (void)a3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    int slot = fd_slot_alloc(curr, 0);
    if (slot < 0) return slot;
    int32_t kfd = pcm_open();
    return kfd < 0 ? kfd : fd_install(curr, kfd);
}

/* SYS_FD_NEW (74): (ZX_FD_*, sayaç, bayrak) */
static intptr_t sys_fd_new_handler(uintptr_t kind, uintptr_t count, uintptr_t flags) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    int slot = fd_slot_alloc(t, 0);
    if (slot < 0) return slot;
    uint32_t own = (uint32_t)flags & ~(uint32_t)ZX_O_CLOEXEC;
    int32_t kfd = kind == ZX_FD_EPOLL && !own ? epoll_open() : kind == ZX_FD_EVENTFD ? eventfd_open(count, own) : -ZX_EINVAL;
    return kfd < 0 ? kfd : fd_install_flags(t, kfd, (uint32_t)flags);
}

static vfs_node_t *epoll_node(const task_t *t, uintptr_t fd) {
    int32_t kfd = proc_fd(t->proc, fd);
    return kfd < 0 ? NULL : vfs_get_node(kfd);
}

/* SYS_EPOLL_CTL (75): (epfd, ZX_EPOLL_CTL_*, struct zx_epoll_ctl*) */
static intptr_t do_epoll_ctl(task_t *t, uintptr_t epfd, uintptr_t op, struct zx_epoll_ctl c) {
    int32_t kfd = c.fd < 0 ? TASK_FD_FREE : proc_fd(t->proc, (uint32_t)c.fd);
    if (proc_fd(t->proc, epfd) == TASK_FD_FREE || kfd == TASK_FD_FREE) return -ZX_EBADF;
    vfs_node_t *ep = epoll_node(t, epfd);
    if (!epoll_is(ep) || op < ZX_EPOLL_CTL_ADD || op > ZX_EPOLL_CTL_MOD) return -ZX_EINVAL;
    if (kfd < 0) return -ZX_EPERM;                        /* konsol */
    return epoll_ctl(ep, (int)op, c.fd, kfd, c.events, c.data);
}

static intptr_t sys_epoll_ctl_handler(uintptr_t epfd, uintptr_t op, uintptr_t arg) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (!user_readable(t, arg, sizeof(struct zx_epoll_ctl))) return -ZX_EFAULT;
    return do_epoll_ctl(t, epfd, op, *(const struct zx_epoll_ctl *)arg);
}

/* SYS_EPOLL_WAIT (76): (epfd, struct zx_epoll_wait*) */
static intptr_t do_epoll_wait(task_t *t, uintptr_t epfd, struct zx_epoll_wait w) {
    if (proc_fd(t->proc, epfd) == TASK_FD_FREE) return -ZX_EBADF;
    vfs_node_t *ep = epoll_node(t, epfd);                 /* fd bu çağrı boyunca tutulur, bkz. uses_fd */
    if (!epoll_is(ep) || w.max <= 0) return -ZX_EINVAL;
    if (w.max > ZX_OPEN_MAX) w.max = ZX_OPEN_MAX;
    if ((uintptr_t)w.events != w.events) return -ZX_EFAULT;
    uint64_t start = timer_get_ns();
    for (;;) {
        /* Uyurken başka bir thread belleği kaldırmış olabilir */
        if (!user_writable(t, (uintptr_t)w.events, (uint32_t)w.max * sizeof(struct zx_epoll_event))) return -ZX_EFAULT;
        int n = epoll_collect(ep, (struct zx_epoll_event *)(uintptr_t)w.events, (uint32_t)w.max);
        uint32_t left = w.timeout_ms < 0 ? POLL_RECHECK_MS : timer_left_ms(start, (uint32_t)w.timeout_ms);
        if (n || !left) return n;
        if (poll_wait(left < POLL_RECHECK_MS ? left : POLL_RECHECK_MS) < 0) return -ZX_EINTR;
    }
}

static intptr_t sys_epoll_wait_handler(uintptr_t epfd, uintptr_t arg, uintptr_t arg3) {
    (void)arg3;
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (!user_readable(t, arg, sizeof(struct zx_epoll_wait))) return -ZX_EFAULT;
    return do_epoll_wait(t, epfd, *(const struct zx_epoll_wait *)arg);
}

/* SYS_SHM (68): (ZX_SHM_*) */
static intptr_t sys_shm_handler(uintptr_t op, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;
    if (op == ZX_SHM_CREATE) {
        int slot = fd_slot_alloc(t, 0);
        if (slot < 0) return slot;
        int32_t kfd = shm_create();
        return kfd < 0 ? kfd : fd_install(t, kfd);
    }
    return -ZX_EINVAL;
}

/* SYS_EVENT_OPEN (62): (gecmis) */
static intptr_t sys_event_open_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    (void)a2; (void)a3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    int slot = fd_slot_alloc(curr, 0);
    if (slot < 0) return slot;
    int32_t kfd = event_open(a1 != 0);
    return kfd < 0 ? kfd : fd_install(curr, kfd);
}

/* SYS_RENAME (57): (oldpath, newpath) */
static intptr_t sys_rename_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    (void)a3;
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    char from[ZX_PATH_MAX], to[ZX_PATH_MAX];
    int r = user_path_resolve(curr, (const char *)a1, from);
    if (r == 0) r = user_path_resolve(curr, (const char *)a2, to);
    return r < 0 ? r : syscall_rename(from, to);
}

int syscall_rename(const char *from, const char *to) {
    int r = sec_check_path(from, 1);
    if (r == 0) r = sec_check_path(to, 1);
    if (r < 0) return r;
    if (from[1] == '\0' || to[1] == '\0') return -ZX_EBUSY;   /* kök */
    return vfs_rename(from, to);
}

/* SYS_KILL (58): (pid) */
static intptr_t sys_kill_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    (void)a2; (void)a3;
    task_t *curr = task_get_current();
    return curr ? task_kill_user((uint32_t)a1, curr) : -ZX_ESRCH;
}

/* SYS_SEC (59): (ZX_SEC_*, arg, arg2) -> kalan yetkiler. Yetki eklemenin yolu bilerek yoktur. */
static intptr_t sys_sec_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (a1 == ZX_SEC_DATA_DIR) {
        if (!a3 || !user_writable(curr, a2, a3)) return -ZX_EFAULT;
        return sec_data_dir(curr->proc->user, curr->proc->app, (char *)a2, (uint32_t)a3);
    }
    if (a1 == ZX_SEC_USER) {
        uint32_t n = (uint32_t)kstrlen(curr->proc->user) + 1;
        if (a3 < n) return -ZX_ERANGE;
        if (!user_writable(curr, a2, n)) return -ZX_EFAULT;
        kmemcpy((void *)a2, curr->proc->user, n);
        return (int32_t)n - 1;
    }
    if (a1 == ZX_SEC_LOGIN) {
        if (strnlen_user(curr, (const char *)a2, ZX_USER_MAX) < 0) return -ZX_EFAULT;
        return sec_login(curr, (const char *)a2, (uint32_t)a3);
    }
    if (a1 == ZX_SEC_ATTEMPT) {
        if (strnlen_user(curr, (const char *)a2, ZX_USER_MAX) < 0) return -ZX_EFAULT;
        int r = sec_check(ZX_CAP_USERS, "password attempt");
        return r < 0 ? r : sec_attempt((const char *)a2, a3 == 1, timer_get_uptime_ms());
    }
    if (a1 == ZX_SEC_CLIENT) {
        int32_t n = strnlen_user(curr, (const char *)a2, ZX_USER_MAX);
        if (n < 0) return -ZX_EFAULT;
        int r = sec_check(ZX_CAP_USERS, "client name");
        if (r < 0) return r;
        kmemcpy(curr->proc->client, (const char *)a2, (uint32_t)n);
        curr->proc->client[n] = '\0';
        return 0;
    }
    if (a1 == ZX_SEC_OWNER) {
        char path[ZX_PATH_MAX], owner[ZX_USER_MAX];
        if (!user_writable(curr, a3, ZX_USER_MAX)) return -ZX_EFAULT;
        int r = user_path_resolve(curr, (const char *)a2, path);
        if (r < 0) return r;
        sec_mode(path, 0, owner);
        kmemcpy((void *)a3, owner, ZX_USER_MAX);
        return 0;
    }
    if (a1 > ZX_SEC_DROP) return -ZX_EINVAL;
    if (a1 == ZX_SEC_DROP) curr->proc->caps &= ~a2;
    return (int32_t)curr->proc->caps;
}

/* SYS_GETPPID (45) */
static intptr_t sys_getppid_handler(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    (void)a1; (void)a2; (void)a3;
    task_t *curr = task_get_current();
    return curr ? (int32_t)curr->proc->leader->parent_pid : -ZX_ESRCH;
}

/* SYS_POLL (46): (struct zx_pollfd *fds, nfds, timeout_ms)
 * timeout_ms: 0 = hemen dön, <0 = süresiz bekle. Dönüş: revents != 0 olan fd sayısı. */
static int16_t poll_one(task_t *t, int32_t fd, int16_t events) {
    if (fd < 0) return 0;                                   /* POSIX: negatif fd yok sayılır */
    if (proc_fd(t->proc, (uint32_t)fd) == TASK_FD_FREE) return ZX_POLLNVAL;
    int32_t kfd = t->proc->fds[fd];
    if (kfd == TASK_FD_CONSOLE_IN) {
        return (console_has_key() || serial_has_char()) ? (int16_t)(events & ZX_POLLIN) : 0;
    }
    if (kfd == TASK_FD_CONSOLE_OUT || kfd == TASK_FD_CONSOLE_ERR) return (int16_t)(events & ZX_POLLOUT);
    vfs_node_t *node = vfs_get_node(kfd);
    if (!node) return ZX_POLLNVAL;
    if (node->ops && node->ops->poll) return (int16_t)node->ops->poll(node, events);
    return (int16_t)(events & (ZX_POLLIN | ZX_POLLOUT));    /* normal dosyalar her zaman hazır */
}

static intptr_t sys_poll_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    uint32_t nfds = (uint32_t)arg2;
    int32_t timeout = (int32_t)arg3;
    if (nfds > ZX_POLL_MAX) return -ZX_EINVAL;
    if (nfds > 0 && !user_writable(curr, arg1, nfds * sizeof(struct zx_pollfd))) return -ZX_EFAULT;
    struct zx_pollfd *fds = (struct zx_pollfd *)arg1;
    uint64_t start = timer_get_ns();
    uint32_t step = POLL_RECHECK_MS;
    for (uint32_t i = 0; i < nfds; i++)                     /* konsolun bekleme kuyruğu yok */
        if (fds[i].fd >= 0 && proc_fd(curr->proc, (uint32_t)fds[i].fd) == TASK_FD_CONSOLE_IN) step = 10;
    for (;;) {
        int32_t count = 0;
        /* Uyurken başka bir thread belleği kaldırmış olabilir */
        if (nfds > 0 && !user_writable(curr, arg1, nfds * sizeof(struct zx_pollfd))) return -ZX_EFAULT;
        for (uint32_t i = 0; i < nfds; i++) {
            int16_t ev = fds[i].events;
            int16_t re = (int16_t)(poll_one(curr, fds[i].fd, ev) & (ev | ZX_POLLERR | ZX_POLLHUP | ZX_POLLNVAL));
            fds[i].revents = re;
            if (re) count++;
        }
        uint32_t left = timeout < 0 ? step : timer_left_ms(start, (uint32_t)timeout);
        if (count > 0 || !left) return count;
        if (poll_wait(left < step ? left : step) < 0) return -ZX_EINTR;
    }
}

/* SYS_WAIT (47): (pid, int *status, options) — pid=-1 herhangi bir çocuk.
 * options & ZX_WNOHANG: bitmiş çocuk yoksa 0 döner.
 * Dönüş: toplanan çocuğun pid'i; çocuk yoksa -ECHILD. */
static intptr_t sys_wait_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr) return -ZX_ESRCH;
    if (arg2 && !user_writable(curr, arg2, sizeof(int32_t))) return -ZX_EFAULT;
    int32_t status = 0;
    int32_t pid = task_wait((int32_t)arg1, &status, (arg3 & ZX_WNOHANG) ? 1 : 0);
    if (pid < 0) return -ZX_ECHILD;
    if (arg2 && pid > 0) *(int32_t *)arg2 = status;
    return pid;
}

/* SYS_EXECVE (34): dönüş çerçevesini değiştirmesi gerektiğinden
 * syscall_handler_c içinde özel olarak işlenir; tablo girdisi yer tutucudur. */
static intptr_t sys_execve_placeholder(uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    (void)a1; (void)a2; (void)a3;
    return -ZX_ENOSYS;
}

/* path: kernel belleğinde, eski adres alanı yok edilecek */
static int32_t exec_regs(registers_t *regs, const char *path, uintptr_t argv, uintptr_t envp) {
    uintptr_t entry = 0, esp = 0;
    cpu_sti();
    int r = elf_execve(path, (const char *const *)argv, (const char *const *)envp, 1, &entry, &esp);
    cpu_cli();
    if (r < 0) return r;

    regs_start_program(regs, entry, esp);
    return 0;
}

static int32_t sys_execve_regs(registers_t *regs) {
    char path[ZX_PATH_MAX];
    int32_t c = copy_path(task_get_current(), regs_arg1(regs), path);
    return c < 0 ? c : exec_regs(regs, path, regs_arg2(regs), regs_arg3(regs));
}

/* =============================================================================
 * syscall_init() — IDT 0x80 Kapısını DPL=3 Olarak Kaydet ve Tabloyu Doldur
 * =============================================================================
 */
void syscall_init(void) {
    for (int i = 0; i < MAX_SYSCALLS; i++) {
        syscall_table[i] = NULL;
    }

    /* Syscall handler'larını kaydet */
    syscall_table[SYS_WRITE]  = sys_write_handler;
    syscall_table[SYS_GETPID] = sys_getpid_handler;
    syscall_table[SYS_YIELD]  = sys_yield_handler;
    syscall_table[SYS_SLEEP]  = sys_sleep_handler;
    syscall_table[SYS_EXIT]   = sys_exit_handler;
    syscall_table[SYS_SPAWN]  = sys_spawn_handler;
    syscall_table[SYS_WAITPID]= sys_waitpid_handler;
    syscall_table[SYS_OPEN]   = sys_open_handler;
    syscall_table[SYS_READ]   = sys_read_handler;
    syscall_table[SYS_CLOSE]  = sys_close_handler;
    syscall_table[SYS_READDIR]= sys_readdir_handler;
    syscall_table[SYS_PIPE]   = sys_pipe_handler;
    syscall_table[SYS_SBRK]   = sys_sbrk_handler;
    
    // Move sockets up by 2 indices (14 to 18)
    syscall_table[14]         = sys_socket_handler;
    syscall_table[15]         = sys_bind_handler;
    syscall_table[16]         = sys_listen_handler;
    syscall_table[17]         = sys_accept_handler;
    syscall_table[18]         = sys_connect_handler;
    syscall_table[19]         = sys_creat_handler;
    syscall_table[20]         = sys_close_handle_handler;
    syscall_table[21]         = sys_virtual_alloc_handler;
    syscall_table[22]         = sys_virtual_free_handler;
    syscall_table[23]         = sys_not_supported_handler;
    syscall_table[25]         = sys_not_supported_handler;
    syscall_table[26]         = sys_sync_handler;
    syscall_table[27]         = sys_ipc_handler;
    syscall_table[28]         = sys_not_supported_handler;
    syscall_table[29]         = sys_gui_handler;
    syscall_table[30]         = sys_time_handler;
    syscall_table[31]         = sys_info_handler;
    syscall_table[32]         = sys_env_handler;

    /* Aşama 1 — POSIX çekirdeği (numaralar: include/zerux/abi.h) */
    syscall_table[ZX_SYS_SPAWNVE] = sys_spawnve_handler;
    syscall_table[ZX_SYS_EXECVE]  = sys_execve_placeholder;
    syscall_table[ZX_SYS_STAT]    = sys_stat_handler;
    syscall_table[ZX_SYS_FSTAT]   = sys_fstat_handler;
    syscall_table[ZX_SYS_LSEEK]   = sys_lseek_handler;
    syscall_table[ZX_SYS_DUP]     = sys_dup_handler;
    syscall_table[ZX_SYS_DUP2]    = sys_dup2_handler;
    syscall_table[ZX_SYS_CHDIR]   = sys_chdir_handler;
    syscall_table[ZX_SYS_GETCWD]  = sys_getcwd_handler;
    syscall_table[ZX_SYS_MKDIR]   = sys_mkdir_handler;
    syscall_table[ZX_SYS_UNLINK]  = sys_unlink_handler;
    syscall_table[ZX_SYS_RMDIR]   = sys_rmdir_handler;
    syscall_table[ZX_SYS_RENAME]  = sys_rename_handler;
    syscall_table[ZX_SYS_UMOUNT]  = sys_umount_handler;
    syscall_table[ZX_SYS_PCM_OPEN] = sys_pcm_open_handler;
    syscall_table[ZX_SYS_EVENT_OPEN] = sys_event_open_handler;
    syscall_table[ZX_SYS_MMAP]     = sys_mmap_handler;
    syscall_table[ZX_SYS_MUNMAP]   = sys_munmap_handler;
    syscall_table[ZX_SYS_MPROTECT] = sys_mprotect_handler;
    syscall_table[ZX_SYS_MADVISE]  = sys_madvise_handler;
    syscall_table[ZX_SYS_RANDOM]   = sys_random_handler;
    syscall_table[ZX_SYS_PREAD]    = sys_pread_handler;
    syscall_table[ZX_SYS_PWRITE]   = sys_pwrite_handler;
    syscall_table[ZX_SYS_FTRUNCATE] = sys_ftruncate_handler;
    syscall_table[ZX_SYS_FD_NEW]   = sys_fd_new_handler;
    syscall_table[ZX_SYS_FCNTL]    = sys_fcntl_handler;
    syscall_table[ZX_SYS_SOCK_ERROR] = sys_sock_error_handler;
    syscall_table[ZX_SYS_EPOLL_CTL]  = sys_epoll_ctl_handler;
    syscall_table[ZX_SYS_EPOLL_WAIT] = sys_epoll_wait_handler;
    syscall_table[ZX_SYS_THREAD]   = sys_thread_handler;
    syscall_table[ZX_SYS_FUTEX]    = sys_futex_handler;
    syscall_table[ZX_SYS_SHM]      = sys_shm_handler;
    syscall_table[ZX_SYS_KILL]    = sys_kill_handler;
    syscall_table[ZX_SYS_SEC]     = sys_sec_handler;
    syscall_table[ZX_SYS_GETPPID] = sys_getppid_handler;
    syscall_table[ZX_SYS_POLL]    = sys_poll_handler;
    syscall_table[ZX_SYS_WAIT]    = sys_wait_handler;
    syscall_table[ZX_SYS_SENDTO]   = sys_sendto_handler;
    syscall_table[ZX_SYS_RECVFROM] = sys_recvfrom_handler;

    /* Masaüstü / pencere sistemi API'si (50..56, kernel/gui/gui_syscall.c) */
    extern intptr_t sys_win_create_handler(uintptr_t, uintptr_t, uintptr_t);
    extern intptr_t sys_win_destroy_handler(uintptr_t, uintptr_t, uintptr_t);
    extern intptr_t sys_win_map_handler(uintptr_t, uintptr_t, uintptr_t);
    extern intptr_t sys_win_damage_handler(uintptr_t, uintptr_t, uintptr_t);
    extern intptr_t sys_win_event_handler(uintptr_t, uintptr_t, uintptr_t);
    extern intptr_t sys_win_set_handler(uintptr_t, uintptr_t, uintptr_t);
    extern intptr_t sys_win_get_handler(uintptr_t, uintptr_t, uintptr_t);
    syscall_table[ZX_SYS_WIN_CREATE]  = sys_win_create_handler;
    syscall_table[ZX_SYS_WIN_DESTROY] = sys_win_destroy_handler;
    syscall_table[ZX_SYS_WIN_MAP]     = sys_win_map_handler;
    syscall_table[ZX_SYS_WIN_DAMAGE]  = sys_win_damage_handler;
    syscall_table[ZX_SYS_WIN_EVENT]   = sys_win_event_handler;
    syscall_table[ZX_SYS_WIN_SET]     = sys_win_set_handler;
    syscall_table[ZX_SYS_WIN_GET]     = sys_win_get_handler;

    /* IDT Gate 128 (0x80) yükle — KRİTİK: DPL=3 (IDT_FLAGS_USER_INT = 0xEE) */
    idt_set_gate(0x80, (uintptr_t)syscall_stub, GDT_KERNEL_CODE_SEL, IDT_FLAGS_USER_INT);

    int n = 0;
    for (int i = 0; i < MAX_SYSCALLS; i++) if (syscall_table[i]) n++;
    kdbg("cpu", "int 0x80 gate ready: %d system calls (ABI: include/zerux/abi.h)", n);
}

/* Olmayan çağrıları durmadan deneyen program logu dolduramasın: saniyede en çok 10 satır */
static void log_unknown(uint32_t num) {
    static uint32_t since, shown, hidden;
    uint32_t now = timer_get_uptime_ms(), more = hidden;
    if (now - since >= 1000) {
        since = now;
        shown = hidden = 0;
        if (more) kwarn("sys", "%u more unknown syscalls not shown", more);
    }
    if (shown++ < 10) kwarn("sys", "pid %d: unknown syscall %u -> ENOSYS", sys_getpid_handler(0,0,0), num);
    else hidden++;
}

/* İlk parametresi fd olan ve uyuyabilen çağrılar: fd çağrı bitene dek açık tutulur */
static int uses_fd(uint32_t n) {
    switch (n) {
        case SYS_READ: case SYS_WRITE: case SYS_READDIR: case ZX_SYS_BIND: case ZX_SYS_LISTEN: case ZX_SYS_ACCEPT: case ZX_SYS_CONNECT:
        case ZX_SYS_FSTAT: case ZX_SYS_LSEEK: case ZX_SYS_SENDTO: case ZX_SYS_RECVFROM:
        case ZX_SYS_PREAD: case ZX_SYS_PWRITE: case ZX_SYS_FTRUNCATE: case ZX_SYS_EPOLL_CTL: case ZX_SYS_EPOLL_WAIT: return 1;
        default: return 0;
    }
}

/* Bellek haritasını değiştirenler: işlemde teker teker */
static int changes_map(uint32_t n, uintptr_t arg1) {
    switch (n) {
        case SYS_SBRK: case 21: case 22: case ZX_SYS_MMAP: case ZX_SYS_MUNMAP: case ZX_SYS_MPROTECT: case ZX_SYS_MADVISE: case ZX_SYS_WIN_MAP: return 1;
        case ZX_SYS_THREAD: return arg1 == ZX_THREAD_EXIT;
        default: return 0;
    }
}

/* Program belleğini bir kez okuyan ya da yalnızca veri taşıyan sık çağrılar. Ötekiler başlarken bu belleğe
 * başka çekirdekten yazabilecek herkes geri alınır: sınanan yol ya da yapı, okunurken değişmesin */
static int safe_beside(uint32_t n) {
    switch (n) {
        case SYS_READ: case SYS_WRITE: case ZX_SYS_PREAD: case ZX_SYS_PWRITE: case ZX_SYS_FUTEX: case ZX_SYS_THREAD: case SYS_GETPID: case ZX_SYS_TIME: case SYS_YIELD: case SYS_SLEEP: return 1;
        default: return 0;
    }
}

/* =============================================================================
 * syscall_handler_c() — Assembly Stub Tarafından Çağrılan Ana C Dispatcher
 * =============================================================================
 */
static const process_t *volatile g_freezer;      /* bilgisayarı kapatan işlem; NULL = kapanmıyor */

void syscall_freeze(int on) { g_freezer = on ? task_get_current()->proc : NULL; }

void syscall_enter(void) {
    if (smp_cpu_index() != 0) smp_go_home(0);
    task_get_current()->lookup_mark = 0;
    for (task_t *me = task_get_current(); g_freezer && me->proc != g_freezer && !me->proc->exiting;) task_sleep_ms(50);
}

/* Çağrının tutacakları: fd'si, bellek haritası, öteki çekirdeklerdeki ortakları. Bırakan: call_end() */
static task_t *call_begin(uint32_t n, uintptr_t arg1) {
    task_t *t = task_get_current();
    int32_t kfd = uses_fd(n) ? proc_fd(t->proc, arg1) : -1;
    if (kfd >= 0 && t->proc->threads > 1 && vfs_fd_ref(kfd) >= 0) t->held_fd = kfd + 1;
    if (changes_map(n, arg1)) mm_lock();
    if ((t->proc->threads > 1 || t->proc->shares) && !safe_beside(n)) smp_recall_partners(t);
    return t;
}

static intptr_t call_end(task_t *t, intptr_t ret) {
    if (t->held_fd || t->held_obj || t->mm_state) task_drop_held(t);
    if (t->is_user && t->proc->exiting) task_exit(-1);   /* işlem bitiyor: programa dönülmez */
    return ret;
}

void syscall_handler_c(registers_t *regs) {
    if (!regs) return;
    syscall_enter();

    uint32_t n = regs_sys_no(regs);
    if (n == 0 || n >= MAX_SYSCALLS || syscall_table[n] == NULL || task_get_current()->proc->linux_abi) {
        log_unknown(n);
        regs_set_result(regs, -ZX_ENOSYS);
        return;
    }
    task_t *t = call_begin(n, regs_arg1(regs));
    /* execve başarıda regs'i yeni programın başına çevirir */
    intptr_t ret = n == ZX_SYS_EXECVE ? sys_execve_regs(regs) : syscall_table[n](regs_arg1(regs), regs_arg2(regs), regs_arg3(regs));
    regs_set_result(regs, call_end(t, ret));
    t->lookup_mark = 0;
}

/* ── Linux kapısı için (syscall.h) ──────────────────────────────────────── */

intptr_t syscall_native(uint32_t n, uintptr_t a, uintptr_t b, uintptr_t c) {
    task_t *t = call_begin(n, a);                /* ayrı satırda: argümanların sırası belirsizdir, kilit çağrıdan önce alınmalı */
    return call_end(t, syscall_table[n](a, b, c));
}

intptr_t syscall_execve(registers_t *regs, const char *path, uintptr_t argv, uintptr_t envp) {
    task_t *t = call_begin(ZX_SYS_EXECVE, 0);
    return call_end(t, exec_regs(regs, path, argv, envp));
}

intptr_t syscall_mmap(const struct zx_mmap *m) {
    task_t *t = call_begin(ZX_SYS_MMAP, 0);
    return call_end(t, do_mmap(t, *m));
}

intptr_t syscall_mremap(uintptr_t addr, uintptr_t old, uintptr_t len, int may_move) {
    task_t *t = call_begin(ZX_SYS_MMAP, 0);
    return call_end(t, vmm_mremap(t->page_directory, &t->proc->regions, mmap_lo(t), mmap_hi(), addr, old, len, may_move));
}

intptr_t syscall_pio(uintptr_t fd, const struct zx_pio *p, int write) {
    task_t *t = call_begin(ZX_SYS_PREAD, fd);
    return call_end(t, do_pio(t, fd, *p, write));
}

intptr_t syscall_epoll_ctl(uintptr_t epfd, uintptr_t op, const struct zx_epoll_ctl *c) {
    task_t *t = call_begin(ZX_SYS_EPOLL_CTL, epfd);
    return call_end(t, do_epoll_ctl(t, epfd, op, *c));
}

intptr_t syscall_epoll_wait(uintptr_t epfd, const struct zx_epoll_wait *w) {
    task_t *t = call_begin(ZX_SYS_EPOLL_WAIT, epfd);
    return call_end(t, do_epoll_wait(t, epfd, *w));
}

int syscall_poll_one(int32_t fd, int events) { return poll_one(task_get_current(), fd, (int16_t)events); }

intptr_t syscall_brk(uintptr_t end) {
    task_t *t = call_begin(SYS_SBRK, 0);
    heap_resize(t, end);
    return call_end(t, (intptr_t)t->proc->heap_end);
}

/* Programın dosyasından gelen ve heap'teki sayfalar: mmap bölgesi değildir, hepsi haritada olmalı */
int syscall_mprotect_image(uintptr_t addr, uintptr_t len, uint32_t prot) {
    task_t *t = call_begin(ZX_SYS_MPROTECT, addr);
    int ok = !(addr & 0xFFFu) && addr >= VMM_USER_BASE && addr < t->proc->heap_end && len <= page_up(t->proc->heap_end) - addr && user_readable(t, addr, len);
    return (int)call_end(t, ok ? vmm_set_access(t->page_directory, addr, page_up(addr + len), prot) : -ZX_ENOMEM);
}

int syscall_user_path(uintptr_t upath, const char *cwd, char *out) {
    if (strnlen_user(task_get_current(), (const char *)upath, ZX_PATH_MAX) < 0) return -ZX_EFAULT;
    return vfs_path_normalize(cwd, (const char *)upath, out, ZX_PATH_MAX);
}

int syscall_user_ok(uintptr_t addr, uintptr_t len, int write) { return vmm_user_range_ok(task_get_current()->page_directory, addr, len, write); }
