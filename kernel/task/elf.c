/* =============================================================================
 * ZeruX OS — ELF32 Parser and Loader Implementation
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
 * elf32_check_header() — Validate ELF Header
 * =============================================================================
 * Returns: 1 if valid, 0 if invalid
 */
int elf32_check_header(const elf32_ehdr_t *ehdr) {
    if (!ehdr) return 0;

    /* Check Magic (0x7F 'E' 'L' 'F') */
    if (*(uint32_t*)ehdr->e_ident != ELF_MAGIC) {
        kerr("elf", "Invalid Magic Number");
        return 0;
    }

    /* Check Class (32-bit) */
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS32) {
        kerr("elf", "Not a 32-bit ELF");
        return 0;
    }

    /* Check Endianness (Little Endian) */
    if (ehdr->e_ident[EI_DATA] != ELFDATA2LSB) {
        kerr("elf", "Not Little Endian");
        return 0;
    }

    /* Check Machine (x86) */
    if (ehdr->e_machine != EM_386) {
        kerr("elf", "Not compiled for x86 (EM_386)");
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
    const char *cwd = (cur && cur->cwd[0] == '/') ? cur->cwd : "/";
    return vfs_path_normalize(cwd, path, out, out_sz);
}

static const char *elf_basename(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++) if (*p == '/') b = p + 1;
    return *b ? b : path;
}

/* 'virt' bu süreçte zaten map'li bir kullanıcı sayfası mı? Fiziksel adres | 0 */
static uint32_t elf_user_page(page_directory_t *pdir, uint32_t virt) {
    const uint32_t need = VMM_FLAG_PRESENT | VMM_FLAG_USER;
    pd_entry_t pde = pdir->entries[virt >> 22];
    if ((pde & need) != need) return 0;
    pt_entry_t pte = ((page_table_t*)(pde & 0xFFFFF000u))->entries[(virt >> 12) & 0x3FF];
    return ((pte & need) == need) ? (pte & 0xFFFFF000u) : 0;
}

/* Sayfaya değen bölümlerden biri yazılabilirse sayfa da yazılabilir; yalnızca kod ve sabit taşıyan sayfa salt okunur */
static uint32_t segment_flags(const uint8_t *file, const elf32_ehdr_t *eh, uint32_t page) {
    for (int i = 0; i < eh->e_phnum; i++) {
        const elf32_phdr_t *ph = (const elf32_phdr_t *)(file + eh->e_phoff + (uint32_t)i * eh->e_phentsize);
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_W) && (uint64_t)ph->p_vaddr + ph->p_memsz > page && ph->p_vaddr < page + 4096)
            return VMM_FLAG_PRESENT | VMM_FLAG_USER | VMM_FLAG_WRITABLE;
    }
    return VMM_FLAG_PRESENT | VMM_FLAG_USER;
}

/* ELF dosyasını yeni bir sayfa dizinine yükler. 0 | -errno.
 * Başarıda *out_pdir sahipliği çağırana geçer. */
static int elf_load_image(const char *abs_path, page_directory_t **out_pdir,
                          uint32_t *out_entry, uint32_t *out_brk) {
    kdbg("elf", "Loading '%s'", abs_path);

    int allowed = sec_check_visit(abs_path);       /* başka programın klasöründen çalıştırılamaz */
    if (allowed == 0) allowed = sec_check_exec(abs_path);
    if (allowed < 0) return allowed;
    vfs_node_t *node = vfs_lookup(abs_path);
    if (!node) return -ZX_ENOENT;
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
    elf32_ehdr_t *ehdr = (elf32_ehdr_t*)file_buf;

    if ((uint32_t)bytes_read > file_size) {
        kwarn("elf", "REJECTED: '%s' exceeds %u byte buffer (would be truncated)", abs_path, file_size);
        err = -ZX_E2BIG;
    } else if (bytes_read < (int)sizeof(elf32_ehdr_t) || !elf32_check_header(ehdr)) {
        kwarn("elf", "Invalid ELF format in '%s'", abs_path);
        err = -ZX_ENOEXEC;
    } else if ((uint64_t)ehdr->e_phoff + (uint64_t)ehdr->e_phnum * (uint64_t)ehdr->e_phentsize > (uint64_t)bytes_read
               || ehdr->e_phentsize < sizeof(elf32_phdr_t)) {
        kwarn("elf", "REJECTED: Program Headers exceed file size in '%s'", abs_path);
        err = -ZX_ENOEXEC;
    }
    if (err) { kfree(file_buf); return err; }

    page_directory_t *pdir = vmm_create_user_dir();
    if (!pdir) { kfree(file_buf); return -ZX_ENOMEM; }

    uint32_t max_vaddr = 0;
    for (int i = 0; i < ehdr->e_phnum && !err; i++) {
        elf32_phdr_t *ph = (elf32_phdr_t*)(file_buf + ehdr->e_phoff + (uint32_t)i * ehdr->e_phentsize);
        if (ph->p_type != PT_LOAD) continue;

        uint32_t memsz  = ph->p_memsz;
        uint32_t filesz = ph->p_filesz;
        uint32_t vaddr  = ph->p_vaddr;
        uint32_t offset = ph->p_offset;

        /* Segmentler kullanıcı bölgesinde kalmalı (kernel/stack'e taşmamalı) */
        if (vaddr < VMM_USER_BASE || (uint64_t)vaddr + memsz > USER_HEAP_LIMIT) {
            kwarn("elf", "REJECTED: p_vaddr (0x%x) points to kernel/invalid memory!", vaddr);
            err = -ZX_ENOEXEC;
            break;
        }
        /* Segment verisi dosya sınırları içinde olmalı (OOB okuma koruması) */
        if (filesz > memsz || (uint64_t)offset + (uint64_t)filesz > (uint64_t)bytes_read) {
            kwarn("elf", "REJECTED: segment data (off 0x%x, size %u) exceeds file bounds!", offset, filesz);
            err = -ZX_ENOEXEC;
            break;
        }
        if (vaddr + memsz > max_vaddr) max_vaddr = vaddr + memsz;

        /* Segment sayfa sınırında başlamayabilir ve önceki segmentle aynı
         * sayfayı paylaşabilir: sayfa sayfa ilerle, map'li sayfayı yeniden kullan. */
        for (uint32_t page = vaddr & ~0xFFFu; memsz && page < vaddr + memsz; page += 4096) {
            uint8_t *dest = (uint8_t*)elf_user_page(pdir, page);
            if (!dest) {
                dest = (uint8_t*)pmm_alloc_block();
                if (!dest) { err = -ZX_ENOMEM; break; }
                for (int k = 0; k < 4096; k++) dest[k] = 0;
                if (vmm_map_page(pdir, page, (uint32_t)dest, segment_flags(file_buf, ehdr, page)) < 0) {
                    pmm_free_block(dest);
                    err = -ZX_ENOMEM;
                    break;
                }
            }
            uint32_t from = (page > vaddr) ? page : vaddr;                        /* bu sayfadaki ilk bayt */
            uint32_t to   = (page + 4096 < vaddr + filesz) ? page + 4096 : vaddr + filesz;
            for (uint32_t a = from; a < to; a++) dest[a - page] = file_buf[offset + (a - vaddr)];
        }
    }

    uint32_t entry = ehdr->e_entry;
    kfree(file_buf);

    if (err) {
        vmm_free_dir(pdir);
        return err;
    }

    *out_pdir  = pdir;
    *out_entry = entry;
    *out_brk   = (max_vaddr + 0xFFFu) & ~0xFFFu;
    return 0;
}

/* =============================================================================
 * elf32_spawn() — Yeni işlem (posix_spawn benzeri). pid | -errno
 * =============================================================================
 * envp == NULL: ortam miras alınır. user_src: argv/envp Ring 3 belleğinde mi.
 */
int elf32_spawn(const char *path, const char *const *argv, const char *const *envp, int user_src) {
    char abs[ZX_PATH_MAX];
    int r = elf_resolve_path(path, abs, sizeof(abs));
    if (r < 0) return r;

    /* argv'yi ELF'i yüklemeden ÖNCE kopyala/doğrula (EFAULT erken dönsün) */
    task_args_t args;
    r = task_args_pack(&args, argv, envp, user_src);
    if (r < 0) return r;

    page_directory_t *pdir = NULL;
    uint32_t entry = 0, brk = 0;
    r = elf_load_image(abs, &pdir, &entry, &brk);
    if (r < 0) { task_args_free(&args); return r; }

    int pid = user_process_create(entry, brk, abs, pdir, &args);
    task_args_free(&args);
    if (pid < 0) vmm_free_dir(pdir);
    else kdbg("elf", "'%s' scheduled as PID %d", abs, pid);
    return pid;
}

/* =============================================================================
 * elf32_spawn_detached() — Başlatıp beklemeyen kernel thread'leri için
 * =============================================================================
 * İşlem PID 1'e (reaper) devredilir; bitince zombi kalmaz. argv kernel belleğidir.
 */
int elf32_spawn_detached(const char *path, const char *const *argv) {
    int pid = elf32_spawn(path, argv, NULL, 0);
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
 * elf32_execve() — Çağıran işlemin görüntüsünü değiştirir
 * =============================================================================
 * Başarıda: yeni sayfa dizini etkin, eskisi serbest; *out_entry / *out_esp
 * syscall dönüş çerçevesine yazılmalıdır. Hata durumunda eski görüntü
 * dokunulmadan kalır (Linux'taki "point of no return" öncesi hata).
 * Açık fd'ler, cwd, pid ve ebeveyn korunur.
 */
int elf32_execve(const char *path, const char *const *argv, const char *const *envp, int user_src,
                 uint32_t *out_entry, uint32_t *out_esp) {
    task_t *t = task_get_current();
    if (!t || !t->is_user) return -ZX_EPERM;

    char abs[ZX_PATH_MAX];
    int r = elf_resolve_path(path, abs, sizeof(abs));
    if (r < 0) return r;

    /* Eski adres alanı yok edilmeden önce argv/envp kernel'e kopyalanır */
    task_args_t args;
    r = task_args_pack(&args, argv, envp, user_src);
    if (r < 0) return r;

    page_directory_t *pdir = NULL;
    uint32_t entry = 0, brk = 0, esp = 0;
    r = elf_load_image(abs, &pdir, &entry, &brk);
    if (r < 0) { task_args_free(&args); return r; }

    r = task_build_user_stack(pdir, &args, &esp);
    if (r == 0) r = task_set_env(t, &args);
    task_args_free(&args);
    if (r < 0) { vmm_free_dir(pdir); return r; }

    /* Point of no return: yeni görüntüye geç. Eski görüntünün pencereleri, eşlemeleri
     * eski sayfa dizininde olduğu için onunla birlikte gider. */
    wm_release_owner_windows((int32_t)t->pid);
    page_directory_t *old = t->page_directory;
    t->page_directory = pdir;
    vmm_switch_page_directory(pdir);
    vmm_free_dir(old);

    fpu_reset(t);
    t->heap_start = brk;
    t->heap_end   = brk;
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
