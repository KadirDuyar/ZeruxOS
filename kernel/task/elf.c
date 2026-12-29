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
    if (ehdr->e_type != ET_EXEC) {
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

#define ELF_MAX_FILE_SIZE (4u * 1024u * 1024u)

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

/* Sayfanın izni, ona değen bölümlerin izinlerinin toplamıdır: yazılabilir ve çalıştırılabilir olması ayrı ayrı istenir */
static uint32_t segment_flags(const uint8_t *file, const elf_ehdr_t *eh, uintptr_t page) {
    uint32_t p = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        const elf_phdr_t *ph = (const elf_phdr_t *)(file + eh->e_phoff + (uint32_t)i * eh->e_phentsize);
        if (ph->p_type == PT_LOAD && (uint64_t)ph->p_vaddr + ph->p_memsz > page && ph->p_vaddr < page + 4096)
            p |= ph->p_flags;
    }
    return VMM_FLAG_PRESENT | VMM_FLAG_USER | (p & PF_W ? VMM_FLAG_WRITABLE : 0) | (p & PF_X ? 0 : VMM_FLAG_NOEXEC);
}

/* ELF dosyasını yeni bir sayfa dizinine yükler. 0 | -errno.
 * Başarıda *out_pdir sahipliği çağırana geçer. */
static int elf_load_image(const char *abs_path, page_directory_t **out_pdir,
                          uintptr_t *out_entry, uintptr_t *out_brk) {
    kdbg("elf", "Loading '%s'", abs_path);

    int allowed = sec_check_visit(abs_path);       /* başka programın klasöründen çalıştırılamaz */
    if (allowed == 0) allowed = sec_check_exec(abs_path);
    if (allowed < 0) return allowed;
    vfs_node_t *node = vfs_lookup(abs_path);
    if (!node) return vfs_lookup_error();
    if (vfs_node_type(node) == VFS_DIRECTORY) return -ZX_EACCES;
    if (vfs_node_type(node) != VFS_FILE) return -ZX_ENOEXEC;

    int fd = vfs_open(abs_path, 0);
    if (fd < 0) return -ZX_ENOENT;

    /* Dosya boyutunu VFS node'undan öğren; bilinmiyorsa 64KB'lık tampon kullan.
     * Kırpılmış (truncated) bir ELF asla yüklenmez. */
    uint32_t known_size = node->length;
    uint32_t file_size = known_size ? known_size : 65536u;
    if (file_size > ELF_MAX_FILE_SIZE) {
        kwarn("elf", "REJECTED: '%s' too large (%u bytes)", abs_path, file_size);
        vfs_close(fd);
        return -ZX_E2BIG;
    }

    /* +1: boyutu bilinmeyen dosyalarda kırpılmayı tespit etmek için */
    uint8_t *file_buf = kmalloc(file_size + 1);
    if (!file_buf) {
        vfs_close(fd);
        return -ZX_ENOMEM;
    }

    int bytes_read = 0;
    while ((uint32_t)bytes_read < file_size + 1) {
        int r = vfs_read(fd, file_buf + bytes_read, file_size + 1 - (uint32_t)bytes_read);
        if (r <= 0) break;
        bytes_read += r;
    }
    vfs_close(fd);

    int err = 0;
    elf_ehdr_t *ehdr = (elf_ehdr_t*)file_buf;

    if ((uint32_t)bytes_read > file_size) {
        kwarn("elf", "REJECTED: '%s' exceeds %u byte buffer (would be truncated)", abs_path, file_size);
        err = -ZX_E2BIG;
    } else if (bytes_read < (int)sizeof(elf_ehdr_t) || !elf_check_header(ehdr)) {
        kwarn("elf", "Invalid ELF format in '%s'", abs_path);
        err = -ZX_ENOEXEC;
    } else if (ehdr->e_phoff > (uint32_t)bytes_read || (uint64_t)ehdr->e_phoff + (uint64_t)ehdr->e_phnum * (uint64_t)ehdr->e_phentsize > (uint64_t)bytes_read
               || ehdr->e_phentsize < sizeof(elf_phdr_t)) {
        kwarn("elf", "REJECTED: Program Headers exceed file size in '%s'", abs_path);
        err = -ZX_ENOEXEC;
    }
    if (err) { kfree(file_buf); return err; }

    page_directory_t *pdir = vmm_create_user_dir();
    if (!pdir) { kfree(file_buf); return -ZX_ENOMEM; }

    uintptr_t max_vaddr = 0;
    for (int i = 0; i < ehdr->e_phnum && !err; i++) {
        elf_phdr_t *ph = (elf_phdr_t*)(file_buf + ehdr->e_phoff + (uint32_t)i * ehdr->e_phentsize);
        if (ph->p_type != PT_LOAD) continue;

        uint32_t memsz  = (uint32_t)ph->p_memsz;             /* denetimler aşağıda, alanların tam boyuyla */
        uint32_t filesz = (uint32_t)ph->p_filesz;
        uintptr_t vaddr = ph->p_vaddr;
        uint32_t offset = (uint32_t)ph->p_offset;

        /* Segmentler kullanıcı bölgesinde kalmalı (kernel/stack'e taşmamalı) */
        if (ph->p_vaddr < VMM_USER_BASE || ph->p_vaddr > USER_HEAP_LIMIT || ph->p_memsz > USER_HEAP_LIMIT - ph->p_vaddr) {
            kwarn("elf", "REJECTED: p_vaddr (%p) points to kernel/invalid memory!", (void *)vaddr);
            err = -ZX_ENOEXEC;
            break;
        }
        /* Segment verisi dosya sınırları içinde olmalı (OOB okuma koruması) */
        if (ph->p_filesz > ph->p_memsz || ph->p_offset > (uint32_t)bytes_read || (uint64_t)offset + (uint64_t)filesz > (uint64_t)bytes_read) {
            kwarn("elf", "REJECTED: segment data (off 0x%x, size %u) exceeds file bounds!", offset, filesz);
            err = -ZX_ENOEXEC;
            break;
        }
        if (vaddr + memsz > max_vaddr) max_vaddr = vaddr + memsz;

        /* Segment sayfa sınırında başlamayabilir ve önceki segmentle aynı
         * sayfayı paylaşabilir: sayfa sayfa ilerle, map'li sayfayı yeniden kullan. */
        for (uintptr_t page = vaddr & ~(uintptr_t)0xFFF; memsz && page < vaddr + memsz; page += 4096) {
            uint8_t *dest = (uint8_t*)elf_user_page(pdir, page);
            if (!dest && page >= vaddr + filesz) {                                 /* yalnızca sıfır: ilk dokunuşta gelir */
                uint32_t flags;
                vmm_page(pdir, page, &flags);
                if (flags & VMM_FLAG_LAZY) continue;
                if (vmm_pages_available() > VMM_USER_RESERVE &&
                    vmm_reserve_page(pdir, page, segment_flags(file_buf, ehdr, page)) == 0) continue;
                err = -ZX_ENOMEM;
                break;
            }
            if (!dest) {
                dest = vmm_new_user_frame();
                if (!dest) { err = -ZX_ENOMEM; break; }
                if (vmm_map_page(pdir, page, (uintptr_t)dest, segment_flags(file_buf, ehdr, page)) < 0) {
                    pmm_free_block(dest);
                    err = -ZX_ENOMEM;
                    break;
                }
            }
            uintptr_t from = (page > vaddr) ? page : vaddr;                        /* bu sayfadaki ilk bayt */
            uintptr_t to   = (page + 4096 < vaddr + filesz) ? page + 4096 : vaddr + filesz;
            for (uintptr_t a = from; a < to; a++) dest[a - page] = file_buf[offset + (a - vaddr)];
        }
    }

    uintptr_t entry = ehdr->e_entry;
    kfree(file_buf);

    if (err) {
        vmm_free_dir(pdir);
        return err;
    }

    *out_pdir  = pdir;
    *out_entry = entry;
    *out_brk   = (max_vaddr + 0xFFF) & ~(uintptr_t)0xFFF;
    return 0;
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

    page_directory_t *pdir = NULL;
    uintptr_t entry = 0, brk = 0;
    r = elf_load_image(abs, &pdir, &entry, &brk);
    if (r < 0) { task_args_free(&args); return r; }

    int pid = user_process_create(entry, brk, abs, pdir, &args);
    task_args_free(&args);
    if (pid < 0) vmm_free_dir(pdir);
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

    page_directory_t *pdir = NULL;
    uintptr_t entry = 0, brk = 0, esp = 0;
    r = elf_load_image(abs, &pdir, &entry, &brk);
    if (r < 0) { task_args_free(&args); return r; }

    r = task_build_user_stack(pdir, &args, &esp);
    if (r == 0) r = task_set_env(t, &args);
    task_args_free(&args);
    if (r < 0) { vmm_free_dir(pdir); return r; }

    /* Point of no return: yeni görüntüye geç. Eski görüntünün pencereleri, eşlemeleri
     * eski sayfa dizininde olduğu için onunla birlikte gider. */
    wm_release_owner_windows((int32_t)t->proc->pid);
    page_directory_t *old = t->page_directory;
    task_kill_siblings(pdir);
    t->tls = t->tid_addr = 0;
    arch_set_tls(0);
    vmm_switch_page_directory(pdir);
    vmm_free_dir(old);

    proc_exec_fds(t->proc);
    fpu_reset(t);
    t->proc->heap_start = brk;
    t->proc->heap_end   = brk;
    vmm_regions_free(&t->proc->regions);
    const char *bn = elf_basename(abs);
    uint32_t i = 0;
    for (; bn[i] && i < TASK_NAME_MAX_LEN - 1; i++) t->name[i] = bn[i];
    t->name[i] = '\0';
    sec_set_identity(t, abs, t);

    kdbg("elf", "PID %u execve -> '%s'", t->pid, abs);
    *out_entry = entry;
    *out_esp   = esp;
    return 0;
}
