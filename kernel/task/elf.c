/* =============================================================================
 * ZeruX OS — ELF Parser and Loader Implementation
 * File: kernel/task/elf.c
 * =============================================================================
 */

#include "fpu.h"
#include "window.h"
#include "cpu.h"
#include "klog.h"
#include "elf.h"
#include "linux.h"
#include "serial.h"

/* =============================================================================
 * elf_check_header() — Validate ELF Header
 * =============================================================================
 * Returns: 1 if valid, 0 if invalid
 */
int elf_check_header(const elf_ehdr_t *ehdr) {
    if (!ehdr) return 0;

    /* Check Magic (0x7F 'E' 'L' 'F') */
    if (*(uint32_t*)ehdr->e_ident != ELF_MAGIC) {
        kerr("elf", "Invalid Magic Number");
        return 0;
    }

    /* Check Class */
    if (ehdr->e_ident[EI_CLASS] != ELF_CLASS) {
        kerr("elf", "Not a %s ELF", ARCH_NAME);
        return 0;
    }

    /* Check Endianness (Little Endian) */
    if (ehdr->e_ident[EI_DATA] != ELFDATA2LSB) {
        kerr("elf", "Not Little Endian");
        return 0;
    }

    /* Check Machine */
    if (ehdr->e_machine != ARCH_ELF_MACHINE) {
        kerr("elf", "Not compiled for %s", ARCH_NAME);
        return 0;
    }

    /* Check Type (Executable) */
    if (ehdr->e_type != ET_EXEC && !(ARCH_LINUX && ehdr->e_type == ET_DYN)) {
        kerr("elf", "Not an Executable (ET_EXEC)");
        return 0;
    }

    return 1;
}

/* =============================================================================
 * ELF yükleme — Aşama 1 (spawn / execve ortak çekirdeği)
 * =============================================================================
 */
#include "vfs.h"
#include "kheap.h"
#include "vmm.h"
#include "pmm.h"
#include "task.h"
#include "security.h"
#include "zerux/abi.h"

/* Yolu çağıran görevin cwd'sine göre mutlak yola çevirir */
static int elf_resolve_path(const char *path, char *out, uint32_t out_sz) {
    task_t *cur = task_get_current();
    const char *cwd = (cur && cur->proc->cwd[0] == '/') ? cur->proc->cwd : "/";
    return vfs_path_normalize(cwd, path, out, out_sz);
}

static const char *elf_basename(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++) if (*p == '/') b = p + 1;
    return *b ? b : path;
}

/* 'virt' bu süreçte zaten map'li bir kullanıcı sayfası mı? Fiziksel adres | 0 */
static uintptr_t elf_user_page(page_directory_t *pdir, uintptr_t virt) {
    uint32_t flags;
    uintptr_t phys = vmm_page(pdir, virt, &flags);
    return (flags & VMM_FLAG_USER) ? phys : 0;
}

#define ELF_CHUNK      65536u                  /* dosya bu boyda parçalarla okunur: programın boyu sınırsızdır */
#define ELF_PHNUM_MAX  64u
#define INTERP_SPAN    0x1000000u              /* Linux programının tabanı: altındaki 16 MB dinamik yükleyicinindir */

typedef struct {
    int      fd;
    uint32_t size, at, have;                   /* bellekteki parça: [at, at + have) */
    uint8_t *buf;
} elf_file_t;

typedef struct {
    elf_ehdr_t eh;
    elf_phdr_t ph[ELF_PHNUM_MAX];
    uintptr_t  bias, entry, phdr, end;
    char       interp[ZX_PATH_MAX];            /* PT_INTERP; boşsa yok */
} elf_image_t;

/* Dosyanın off'tan başlayan bellekteki baytları; *n: kaç tane. NULL: okunamadı */
static const uint8_t *elf_bytes(elf_file_t *f, uint32_t off, uint32_t *n) {
    if (off < f->at || off - f->at >= f->have) {
        f->at = off - off % ELF_CHUNK;
        f->have = 0;
        while (f->have < ELF_CHUNK && f->at + f->have < f->size) {
            int r = vfs_pread(f->fd, f->buf + f->have, ELF_CHUNK - f->have, f->at + f->have);
            if (r <= 0) break;
            f->have += (uint32_t)r;
        }
        if (off - f->at >= f->have) return NULL;
    }
    *n = f->have - (off - f->at);
    return f->buf + (off - f->at);
}

static int elf_read(elf_file_t *f, uint32_t off, void *to, uint32_t len) {
    for (uint32_t done = 0; done < len; ) {
        uint32_t n;
        const uint8_t *b = elf_bytes(f, off + done, &n);
        if (!b) return -ZX_EIO;
        for (uint32_t i = 0; i < n && done < len; i++) ((uint8_t *)to)[done++] = b[i];
    }
    return 0;
}

/* Sayfanın izni, ona değen bölümlerin izinlerinin toplamıdır: yazılabilir ve çalıştırılabilir olması ayrı ayrı istenir */
static uint32_t segment_flags(const elf_image_t *m, uintptr_t page) {
    uint32_t p = 0;
    for (uint32_t i = 0; i < m->eh.e_phnum; i++) {
        const elf_phdr_t *ph = &m->ph[i];
        if (ph->p_type == PT_LOAD && (uint64_t)ph->p_vaddr + m->bias + ph->p_memsz > page && ph->p_vaddr + m->bias < page + 4096)
            p |= ph->p_flags;
    }
    return VMM_FLAG_PRESENT | VMM_FLAG_USER | (p & PF_W ? VMM_FLAG_WRITABLE : 0) | (p & PF_X ? 0 : VMM_FLAG_NOEXEC);
}

/* Başlıkları okur ve denetler. loader: dosya bir dinamik yükleyicidir */
static int elf_headers(elf_file_t *f, const char *path, int loader, elf_image_t *m) {
    if (f->size < sizeof(m->eh) || elf_read(f, 0, &m->eh, sizeof(m->eh)) < 0 || !elf_check_header(&m->eh)) {
        kdbg("elf", "Invalid ELF format in '%s'", path);
        return -ZX_ENOEXEC;
    }
    uint32_t bytes = m->eh.e_phnum * (uint32_t)sizeof(elf_phdr_t);
    if (m->eh.e_phentsize != sizeof(elf_phdr_t) || m->eh.e_phnum > ELF_PHNUM_MAX || m->eh.e_phoff > f->size || bytes > f->size - m->eh.e_phoff) {
        kwarn("elf", "REJECTED: Program Headers exceed file size in '%s'", path);
        return -ZX_ENOEXEC;
    }
    if (elf_read(f, (uint32_t)m->eh.e_phoff, m->ph, bytes) < 0) return -ZX_EIO;
    if (loader && m->eh.e_type != ET_DYN) return -ZX_ENOEXEC;

    /* Taşan toplam tabanın altında kalır ve reddedilir */
    m->bias  = m->eh.e_type != ET_DYN ? 0 : loader ? VMM_USER_BASE : VMM_USER_BASE + INTERP_SPAN;
    m->entry = m->eh.e_entry + m->bias;
    m->phdr  = m->end = 0;
    m->interp[0] = '\0';
    uintptr_t limit = loader ? VMM_USER_BASE + INTERP_SPAN : USER_HEAP_LIMIT;
    if (m->entry < VMM_USER_BASE || m->entry >= limit) {
        if (m->eh.e_type == ET_EXEC) kwarn("elf", "'%s' is built for fixed address %p; only position independent (PIE) Linux programs run", path, (void *)m->entry);
        return -ZX_ENOEXEC;
    }

    for (uint32_t i = 0; i < m->eh.e_phnum; i++) {
        const elf_phdr_t *ph = &m->ph[i];
        uintptr_t vaddr = ph->p_vaddr + m->bias;
        if (ph->p_type == PT_INTERP && m->eh.e_type == ET_DYN && !loader) {
            uint32_t len = (uint32_t)ph->p_filesz;
            if (ph->p_filesz < 2 || ph->p_filesz > sizeof(m->interp) || ph->p_offset > f->size || len > f->size - ph->p_offset ||
                elf_read(f, (uint32_t)ph->p_offset, m->interp, len) < 0 || m->interp[0] != '/' || m->interp[len - 1]) return -ZX_ENOEXEC;
        }
        if (ph->p_type != PT_LOAD) continue;
        /* Segmentler kullanıcı bölgesinde kalmalı (kernel/stack'e taşmamalı) */
        if (vaddr < VMM_USER_BASE || vaddr > limit || ph->p_memsz > limit - vaddr) {
            kwarn("elf", "REJECTED: p_vaddr (%p) points to kernel/invalid memory!", (void *)vaddr);
            return -ZX_ENOEXEC;
        }
        /* Segment verisi dosya sınırları içinde olmalı (OOB okuma koruması) */
        if (ph->p_filesz > ph->p_memsz || ph->p_offset > f->size || ph->p_filesz > f->size - ph->p_offset) {
            kwarn("elf", "REJECTED: segment data (off %p, size %p) exceeds file bounds!", (void *)ph->p_offset, (void *)ph->p_filesz);
            return -ZX_ENOEXEC;
        }
        if (vaddr + ph->p_memsz > m->end) m->end = vaddr + ph->p_memsz;
        if (ph->p_offset <= m->eh.e_phoff && m->eh.e_phoff - ph->p_offset < ph->p_filesz) m->phdr = vaddr + (m->eh.e_phoff - ph->p_offset);
    }
    return 0;
}

/* Bir bölümü yükler. Sayfa sınırında başlamayabilir ve önceki bölümle aynı sayfayı paylaşabilir:
 * sayfa sayfa ilerlenir, map'li sayfa yeniden kullanılır. */
static int elf_segment(elf_file_t *f, page_directory_t *pdir, const elf_image_t *m, const elf_phdr_t *ph) {
    uintptr_t vaddr = ph->p_vaddr + m->bias, data = vaddr + ph->p_filesz;
    for (uintptr_t page = vaddr & ~(uintptr_t)0xFFF; ph->p_memsz && page < vaddr + ph->p_memsz; page += 4096) {
        uint8_t *dest = (uint8_t *)elf_user_page(pdir, page);
        if (!dest && page >= data) {                                               /* yalnızca sıfır: ilk dokunuşta gelir */
            uint32_t flags;
            vmm_page(pdir, page, &flags);
            if (flags & VMM_FLAG_LAZY) continue;
            if (!vmm_has_room(1) || vmm_reserve_page(pdir, page, segment_flags(m, page)) != 0) return -ZX_ENOMEM;
            continue;
        }
        if (!dest) {
            dest = vmm_new_user_frame();
            if (!dest) return -ZX_ENOMEM;
            if (vmm_map_page(pdir, page, (uintptr_t)dest, segment_flags(m, page)) < 0) {
                pmm_free_block(dest);
                return -ZX_ENOMEM;
            }
        }
        uintptr_t from = page > vaddr ? page : vaddr, to = page + 4096 < data ? page + 4096 : data;      /* dosyadan gelen baytlar */
        if (from < to && elf_read(f, (uint32_t)(ph->p_offset + (from - vaddr)), dest + (from - page), (uint32_t)(to - from)) < 0) return -ZX_EIO;
    }
    return 0;
}

static int elf_load_file(const char *path, page_directory_t *pdir, int loader, elf_image_t *m) {
    kdbg("elf", "Loading '%s'", path);
    int r = sec_check_visit(path);                 /* başka programın klasöründen çalıştırılamaz */
    if (r == 0) r = sec_check_exec(path);
    if (r < 0) return r;
    vfs_node_t *node = vfs_lookup(path);
    if (!node) return vfs_lookup_error();
    if (vfs_node_type(node) == VFS_DIRECTORY) return -ZX_EACCES;
    if (vfs_node_type(node) != VFS_FILE) return -ZX_ENOEXEC;

    elf_file_t f = { .size = node->length, .fd = vfs_open(path, 0) };
    if (f.fd < 0) return -ZX_ENOENT;
    f.buf = kmalloc(ELF_CHUNK);
    r = f.buf ? elf_headers(&f, path, loader, m) : -ZX_ENOMEM;
    for (uint32_t i = 0; r == 0 && i < m->eh.e_phnum; i++)
        if (m->ph[i].p_type == PT_LOAD) r = elf_segment(&f, pdir, m, &m->ph[i]);
    kfree(f.buf);
    vfs_close(f.fd);
    return r;
}

/* Programı yeni bir sayfa dizinine yükler. 0 | -errno. Başarıda img->pdir'in sahipliği çağırana geçer.
 * ZeruX programları sabit adrese bağlanır (ET_EXEC); yeri değişebilen program (ET_DYN) Linux içindir.
 * Dinamik Linux programında önce yükleyicisi (ld.so) çalışır, kitaplıkları o eşler. */
static int elf_load_image(const char *abs_path, program_t *img) {
    page_directory_t *pdir = vmm_create_user_dir();
    elf_image_t *m = kmalloc(sizeof(*m));
    int r = pdir && m ? elf_load_file(abs_path, pdir, 0, m) : -ZX_ENOMEM;
    if (r == 0) {
        *img = (program_t){ .pdir = pdir, .entry = m->entry, .start = m->entry, .brk = (m->end + 0xFFF) & ~(uintptr_t)0xFFF,
                            .phdr = m->phdr, .phnum = m->eh.e_phnum, .linux_abi = m->eh.e_type == ET_DYN };
        if (m->interp[0]) {
            char path[ZX_PATH_MAX];
            uint32_t n = sizeof(LINUX_ROOT) - 1;
            for (uint32_t i = 0; i < n; i++) path[i] = LINUX_ROOT[i];
            r = vfs_path_normalize("/", m->interp, path + n, sizeof(path) - n);
            if (r >= 0) r = elf_load_file(path, pdir, 1, m);
            if (r < 0) kwarn("elf", "'%s' needs %s (errno %d)", abs_path, path, -r);
            img->start = m->entry;
            img->base  = VMM_USER_BASE;
        }
    }
    kfree(m);
    if (r < 0 && pdir) vmm_free_dir(pdir);
    return r < 0 ? r : 0;
}

/* "#!" ile başlayan Linux betiği: programı ilk satırı söyler, betiğin yolu ona argüman olur.
 * 1: abs ve args yorumlayıcınınkiyle değişti, 0: betik değil */
static int elf_script(char abs[ZX_PATH_MAX], task_args_t *args) {
    enum { LINE = 256, ROOT = sizeof(LINUX_ROOT) - 1 };
    for (uint32_t i = 0; i < ROOT; i++) if (abs[i] != LINUX_ROOT[i]) return 0;
    if (abs[ROOT] != '/') return 0;
    int32_t fd = vfs_open(abs, 0);
    if (fd < 0) return 0;
    char line[LINE], path[ZX_PATH_MAX];
    int32_t n = vfs_read(fd, line, LINE - 1);
    vfs_close(fd);
    if (n < 3 || line[0] != '#' || line[1] != '!') return 0;
    int32_t end = 2;
    while (end < n && line[end] != '\n') end++;
    if (end == n && n == LINE - 1) return 0;               /* satır sığmadı: yarım yolla çalıştırılmaz */
    while (end > 2 && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
    line[end] = '\0';

    char *name = line + 2, *arg;
    while (*name == ' ' || *name == '\t') name++;
    for (arg = name; *arg && *arg != ' ' && *arg != '\t'; ) arg++;
    if (*arg) for (*arg++ = '\0'; *arg == ' ' || *arg == '\t'; ) arg++;
    if (*name != '/') return 0;

    const char **argv = kzalloc(((uint32_t)args->argc + 4) * sizeof(*argv));
    if (!argv) return -ZX_ENOMEM;
    uint32_t c = 0;
    argv[c++] = name;
    if (*arg) argv[c++] = arg;
    argv[c++] = abs + ROOT;
    for (int i = 1; i < args->argc; i++) argv[c++] = args->argv[i];
    task_args_t now;
    int r = task_args_pack(&now, argv, (const char *const *)args->envp, 0);
    kfree(argv);
    for (uint32_t i = 0; i < ROOT; i++) path[i] = LINUX_ROOT[i];
    if (r >= 0 && (r = vfs_path_normalize("/", name, path + ROOT, sizeof(path) - ROOT)) < 0) task_args_free(&now);
    if (r < 0) return r;
    task_args_free(args);
    *args = now;
    for (uint32_t i = 0; i < ZX_PATH_MAX; i++) if (!(abs[i] = path[i])) break;
    return 1;
}

/* Programı ya da betiğin yorumlayıcısını yükler. Betiğin yorumlayıcısı da betik olabilir: en çok 4 kat */
static int starts(const char *s, const char *with) {
    while (*with && *s == *with) { s++; with++; }
    return !*with;
}

/* ZeruX'un ortamındaki yollar /linux'un içinde yoktur: PATH, HOME, TMPDIR gibi /disk'i ya da /user'ı gösterenler
 * ayıklanır, PATH ve HOME Linux'un alıştığı yerleri gösterir */
static int linux_env(task_args_t *args) {
    static const char *const BAD[] = { "/disk/", "/user/" };
    int path = 0, home = 0, n = 0;
    const char **env = kzalloc(((uint32_t)args->envc + 3) * sizeof(*env));
    if (!env) return -ZX_ENOMEM;
    for (int i = 0; i < args->envc; i++) {
        const char *e = args->envp[i], *v = e;
        while (*v && *v != '=') v++;
        if (*v) v++;
        int bad = 0;
        for (uint32_t k = 0; k < 2; k++) bad |= starts(v, BAD[k]);
        if (bad) continue;
        path |= starts(e, "PATH=");
        home |= starts(e, "HOME=");
        env[n++] = e;
    }
    if (!path) env[n++] = "PATH=/usr/local/bin:/usr/bin:/bin";
    if (!home) env[n++] = "HOME=/home/user";
    task_args_t now;
    int r = task_args_pack(&now, (const char *const *)args->argv, env, 0);
    kfree(env);
    if (r < 0) return r;
    task_args_free(args);
    *args = now;
    return 0;
}

static int elf_load_program(char abs[ZX_PATH_MAX], task_args_t *args, program_t *img) {
    int r = -ZX_ENOEXEC;
    for (int depth = 0; ARCH_LINUX && depth < 5; depth++) {
        if ((r = elf_load_image(abs, img)) == 0 && img->linux_abi && !task_get_current()->proc->linux_abi && (r = linux_env(args)) < 0) vmm_free_dir(img->pdir);
        if (r != -ZX_ENOEXEC) return r;
        int s = elf_script(abs, args);
        if (s <= 0) return s < 0 ? s : r;
    }
    return ARCH_LINUX ? r : elf_load_image(abs, img);
}

/* =============================================================================
 * elf_spawn() — Yeni işlem (posix_spawn benzeri). pid | -errno
 * =============================================================================
 * envp == NULL: ortam miras alınır. user_src: argv/envp Ring 3 belleğinde mi.
 */
int elf_spawn(const char *path, const char *const *argv, const char *const *envp, int user_src) {
    char abs[ZX_PATH_MAX];
    int r = elf_resolve_path(path, abs, sizeof(abs));
    if (r < 0) return r;

    /* argv'yi ELF'i yüklemeden ÖNCE kopyala/doğrula (EFAULT erken dönsün) */
    task_args_t args;
    r = task_args_pack(&args, argv, envp, user_src);
    if (r < 0) return r;

    program_t img;
    r = elf_load_program(abs, &args, &img);
    if (r < 0) { task_args_free(&args); return r; }

    int pid = user_process_create(&img, abs, &args);
    task_args_free(&args);
    if (pid < 0) vmm_free_dir(img.pdir);
    else kdbg("elf", "'%s' scheduled as PID %d", abs, pid);
    return pid;
}

/* =============================================================================
 * elf_spawn_detached() — Başlatıp beklemeyen kernel thread'leri için
 * =============================================================================
 * İşlem PID 1'e (reaper) devredilir; bitince zombi kalmaz. argv kernel belleğidir.
 */
int elf_spawn_detached(const char *path, const char *const *argv) {
    int pid = elf_spawn(path, argv, NULL, 0);
    if (pid < 0) return pid;
    uint32_t fl = irq_save();
    task_t *head = task_get_list_head(), *t = head;
    do {
        if (t->pid == (uint32_t)pid) { t->parent_pid = 1; break; }
        t = t->next;
    } while (t != head);
    irq_restore(fl);
    return pid;
}

/* =============================================================================
 * elf_execve() — Çağıran işlemin görüntüsünü değiştirir
 * =============================================================================
 * Başarıda: yeni sayfa dizini etkin, eskisi serbest; *out_entry / *out_esp
 * syscall dönüş çerçevesine yazılmalıdır. Hata durumunda eski görüntü
 * dokunulmadan kalır (Linux'taki "point of no return" öncesi hata).
 * Açık fd'ler, cwd, pid ve ebeveyn korunur.
 */
int elf_execve(const char *path, const char *const *argv, const char *const *envp, int user_src,
                 uintptr_t *out_entry, uintptr_t *out_esp) {
    task_t *t = task_get_current();
    if (!t || !t->is_user || t != t->proc->leader) return -ZX_EPERM;    /* işlem numarası ilk thread'indir */

    char abs[ZX_PATH_MAX];
    int r = elf_resolve_path(path, abs, sizeof(abs));
    if (r < 0) return r;

    /* Eski adres alanı yok edilmeden önce argv/envp kernel'e kopyalanır */
    task_args_t args;
    r = task_args_pack(&args, argv, envp, user_src);
    if (r < 0) return r;

    program_t img;
    uintptr_t esp = 0;
    r = elf_load_program(abs, &args, &img);
    if (r < 0) { task_args_free(&args); return r; }

    if (t->proc->linux_abi && !img.linux_abi) r = -ZX_ENOEXEC;          /* Linux kapısından ZeruX programına geçilmez */
    if (r == 0 && img.linux_abi && !t->proc->sig) r = linux_signals_new(t->proc, NULL);
    if (r == 0) r = task_build_user_stack(&img, &args, abs, &esp);
    if (r == 0) r = task_set_env(t, &args);
    task_args_free(&args);
    if (r < 0) { vmm_free_dir(img.pdir); return r; }

    /* Point of no return: yeni görüntüye geç. Eski görüntünün pencereleri, eşlemeleri
     * eski sayfa dizininde olduğu için onunla birlikte gider. */
    wm_release_owner_windows((int32_t)t->proc->pid);
    page_directory_t *old = t->page_directory;
    task_kill_siblings(img.pdir);
    t->tls = t->gs = t->tid_addr = 0;
    arch_set_tls(0);
    arch_set_gs(0);
    vmm_switch_page_directory(img.pdir);
    vmm_free_dir(old);
    uint32_t fl = irq_save();
    task_vfork_done(t->proc);
    irq_restore(fl);

    proc_exec_fds(t->proc);
    fpu_reset(t);
    t->proc->heap_start = img.brk;
    t->proc->heap_end   = img.brk;
    vmm_regions_free(&t->proc->regions);
    const char *bn = elf_basename(abs);
    uint32_t i = 0;
    for (; bn[i] && i < TASK_NAME_MAX_LEN - 1; i++) t->name[i] = bn[i];
    t->name[i] = '\0';
    sec_set_identity(t, abs, t);
    if (!t->proc->linux_abi) t->proc->linux_umask = 022;
    t->proc->linux_abi = img.linux_abi;
    if (img.linux_abi) {
        t->proc->caps = 0;
        linux_signals_exec(t);
    }

    kdbg("elf", "PID %u execve -> '%s'", t->pid, abs);
    *out_entry = img.start;
    *out_esp   = esp;
    return 0;
}
