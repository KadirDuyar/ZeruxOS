/* =============================================================================
 * ZeruX OS — Process Control Block (PCB / task_t) & Task Manager
 * File: kernel/task/task.c
 * =============================================================================
 *
 * İşlem Yöneticisi:
 *   - Ana çekirdek görevini (PID 0) tanımlar.
 *   - `kthread_create` ile yeni çekirdek iş parçacıkları (threads) oluşturur.
 *   - Her göreve 4 KB'lık bağımsız çekirdek stack'i tahsis eder (kmalloc).
 *   - İlk context switch için stack üzerine sahte trampoline çerçevesi kurar.
 * =============================================================================
 */

#include "window.h"
#include "security.h"
#include "elf.h"
#include "linux.h"
#include "random.h"
#include "libc.h"
#include "task.h"
#include "fpu.h"
#include "smp.h"
#include "scheduler.h"
#include "wait.h"
#include "fat32.h"
#include "kheap.h"
#include "pmm.h"
#include "vmm.h"
#include "serial.h"
#include "cpu.h"
#include "timer.h"
#include "scheduler.h"
#include "vfs.h"
#include "filelock.h"
#include "klog.h"
#include <stdbool.h>

/* Freestanding kstrncpy (libc bağımlılığını kaldırmak için) */
static char* kstrncpy(char *dest, const char *src, size_t n) {
    size_t i = 0;
    if (!dest || !src || n == 0) return dest;
    for (i = 0; i < n - 1 && src[i] != '\0'; i++) {
        dest[i] = src[i];
    }
    dest[i] = '\0';
    return dest;
}

static task_t *g_current_task   = NULL;
static task_t *g_task_list_head = NULL;
static uint32_t g_next_pid      = 0;

/* Ana Çekirdek Görevi (PID 0 - kernel_main) */
static task_t g_main_task;
static process_t g_main_proc;


static void kernel_init_thread(void);

static void proc_init(process_t *p, task_t *leader) {
    p->pid = leader->pid;
    p->leader = leader;
    p->threads = p->refs = 1;
    p->cwd[0] = '/';
    p->fds = p->fds0;
    p->fd_cap = TASK_FDS_INLINE;
    for (int i = 0; i < TASK_FDS_INLINE; i++) p->fds[i] = TASK_FD_FREE;  /* 0 geçerli bir kernel fd'sidir */
    leader->proc = p;
}

int proc_fd_grow(process_t *p, uint32_t need) {
    if (need > TASK_MAX_FDS) return -ZX_EMFILE;
    uint32_t fl = irq_save(), cap = p->fd_cap;
    while (cap < need) cap *= 2;
    int32_t *old = p->fds, *fds = cap == p->fd_cap ? old : kmalloc(cap * sizeof(*fds));
    if (fds && fds != old) {
        for (uint32_t i = 0; i < cap; i++) fds[i] = i < p->fd_cap ? old[i] : TASK_FD_FREE;
        p->fds = fds;
        p->fd_cap = cap;
        if (old != p->fds0) kfree(old);
    }
    irq_restore(fl);
    return fds ? 0 : -ZX_ENOMEM;
}

static void proc_free(process_t *p) {
    if (p->fds != p->fds0) kfree(p->fds);
    if (p->env_block) kfree(p->env_block);
    if (p->sig) kfree(p->sig);
    kfree(p);
}

/* Dairesel listeye ekle. Zamanlayıcı kesmesi listeyi gezdiği için yarım
 * bağlanmış bir düğüm (next == NULL) asla görünür olmamalı. */
static void task_list_append(task_t *t) {
    uint32_t fl = irq_save();
    task_t *last = g_task_list_head->prev;
    t->prev      = last;
    t->next      = g_task_list_head;
    last->next   = t;
    g_task_list_head->prev = t;
    irq_restore(fl);
}

/* Görev oluşturma kesmeler açıkken çalışır: iki görev aynı numarayı almasın */
static uint32_t next_pid(void) {
    uint32_t fl = irq_save();
    uint32_t pid = ++g_next_pid;
    irq_restore(fl);
    return pid;
}

/* =============================================================================
 * task_init() — Görev Yöneticisini ve Ana Çekirdek Görevini (PID 0) Başlatır
 * =============================================================================
 */
void task_init(void) {
    uint8_t *ptr = (uint8_t*)&g_main_task;
    for (size_t i = 0; i < sizeof(task_t); i++) ptr[i] = 0;

    g_main_task.pid              = 0;
    kstrncpy(g_main_task.name, "kernel_main", TASK_NAME_MAX_LEN - 1);
    g_main_task.state            = TASK_STATE_RUNNING;
    g_main_task.priority         = 1;
    g_main_task.time_slice       = 10;
    g_main_task.page_directory   = vmm_get_kernel_page_directory();
    g_main_task.kernel_stack     = (void*)0x7000;
    g_main_task.kernel_stack_top = 0x7BDC;

    proc_init(&g_main_proc, &g_main_task);

    g_main_task.next = &g_main_task;
    g_main_task.prev = &g_main_task;

    g_current_task   = &g_main_task;
    g_task_list_head = &g_main_task;
    g_main_task.critical = 1;   /* idle görevi: çökerse sistem durur */

    /* PID 1 (Init) Thread'ini başlat */
    task_t *init = kthread_create(kernel_init_thread, "reaper");
    if (init) {
        init->parent_pid = 0;
        init->critical = 1;
    }
    kinfo("task", "scheduler ready: PID 0 idle, PID 1 reaper");
}

/* Giriş fonksiyonu dönen kernel thread'leri buraya "döner" */
static void kthread_return(void) {
    task_exit(0);
}

task_t* kthread_create(void (*entry_point)(void), const char *name) {
    return kthread_create_arg(entry_point, name, NULL);
}

/* =============================================================================
 * kthread_create_arg() — Yeni Çekirdek İş Parçacığı (Thread) Oluşturur
 * =============================================================================
 */
task_t* kthread_create_arg(void (*entry_point)(void), const char *name, void *arg) {
    if (!entry_point) return NULL;

    /* 1. PCB için Bellek Ayır (kmalloc) */
    task_t *t = (task_t*)kzalloc(sizeof(task_t));
    if (!t) {
        kerr("task", "out of memory creating thread '%s'", name ? name : "?");
        return NULL;
    }

    process_t *p = kzalloc(sizeof(process_t));
    if (!p) {
        kerr("task", "out of memory creating thread '%s'", name ? name : "?");
        kfree(t);
        return NULL;
    }

    t->karg             = arg;
    t->pid              = next_pid();
    proc_init(p, t);
    t->parent_pid       = 1;   /* kernel thread'leri init'e aittir (zombileri o toplar) */
    kstrncpy(t->name, name ? name : "kthread", TASK_NAME_MAX_LEN - 1);
    t->state            = TASK_STATE_READY;
    t->priority         = 1;
    t->time_slice       = 10;
    t->page_directory   = vmm_get_kernel_page_directory();

    /* 2. Koruma sayfalı 16 KB kernel yığını */
    t->kernel_stack     = kstack_alloc();
    if (!t->kernel_stack) {
        kerr("task", "out of memory for stack of '%s'", t->name);
        kfree(p);
        kfree(t);
        return NULL;
    }

    /* Stack Tepesini Hesapla & 8-Byte Hizala */
    uintptr_t stack_top = (uintptr_t)t->kernel_stack + TASK_STACK_SIZE;
    stack_top &= ~(uintptr_t)7; /* 8-byte alignment */
    t->kernel_stack_top = stack_top;

    /* Giriş fonksiyonu geri dönerse kthread_return'e düşer */
    t->sp = arch_thread_frame(stack_top, entry_point, kthread_return);

    /* 4. Listeye en son eklenir: thread bu andan itibaren çalışabilir */
    kdbg("task", "thread %u '%s' created", t->pid, t->name);
    task_list_append(t);

    return t;
}

/* =============================================================================
 * Aşama 1 — Argüman paketi (argv + envp)
 * =============================================================================
 * Dizeler tek bir kmalloc bloğuna kopyalanır:
 *   [argv işaretçileri (argc+1)][envp işaretçileri (envc+1)][dizeler...]
 * Kullanıcı kaynağından okurken her işaretçi ve dize, çağıranın sayfa
 * dizinine göre doğrulanır (EFAULT).
 */
#include "zerux/abi.h"
#include "kenv.h"

static int task_user_range_ok(page_directory_t *pdir, uintptr_t addr, uint32_t len) {
    return vmm_user_range_ok(pdir, addr, len, 0);
}

/* Dize uzunluğu (sonlandırıcı hariç); geçersiz/çok uzunsa -1 */
static int task_strlen_checked(page_directory_t *pdir, const char *s, uint32_t max, int user_src) {
    if (!s) return -1;
    for (uint32_t i = 0; i < max; i++) {
        if (user_src && (i == 0 || (((uintptr_t)s + i) & 0xFFFu) == 0)) {
            if (!task_user_range_ok(pdir, (uintptr_t)s + i, 1)) return -1;
        }
        if (s[i] == '\0') return (int)i;
    }
    return -1;
}

/* Bir NULL-sonlu işaretçi dizisini say ve dize baytlarını topla */
static int task_vec_measure(page_directory_t *pdir, const char *const *vec, int max_count,
                            int user_src, int *count, uint32_t *bytes) {
    *count = 0;
    *bytes = 0;
    if (!vec) return 0;
    for (int i = 0; ; i++) {
        if (user_src && !task_user_range_ok(pdir, (uintptr_t)&vec[i], sizeof(char*))) return -ZX_EFAULT;
        const char *s = vec[i];
        if (!s) break;
        if (i >= max_count) return -ZX_E2BIG;
        int l = task_strlen_checked(pdir, s, ZX_ARG_MAX, user_src);
        if (l < 0) return user_src ? -ZX_EFAULT : -ZX_E2BIG;
        *bytes += (uint32_t)l + 1;
        if (*bytes > ZX_ARG_MAX) return -ZX_E2BIG;
        (*count)++;
    }
    return 0;
}

static int args_pack_nl(task_args_t *out, const char *const *argv, const char *const *envp, int user_src) {
    if (!out) return -ZX_EINVAL;
    out->argc = 0; out->envc = 0; out->argv = NULL; out->envp = NULL; out->buf = NULL;

    task_t *cur = task_get_current();
    page_directory_t *pdir = cur ? cur->page_directory : NULL;
    if (user_src && !pdir) return -ZX_EFAULT;

    /* envp verilmediyse: kullanıcı ebeveynin başlangıç ortamı, aksi halde kenv */
    const char *inherit[ZX_ENVP_MAX + 1];
    int inherit_user = user_src;
    if (!envp) {
        int n = 0;
        if (cur && cur->is_user && cur->proc->env_block) {
            const char *p = cur->proc->env_block;
            while (*p && n < ZX_ENVP_MAX) {
                inherit[n++] = p;
                while (*p) p++;
                p++;
            }
        } else {
            int kc = kenv_count();
            for (int i = 0; i < kc && n < ZX_ENVP_MAX; i++) inherit[n++] = kenv_entry(i);
        }
        inherit[n] = NULL;
        envp = inherit;
        inherit_user = 0;   /* kernel belleği */
    }

    int argc = 0, envc = 0;
    uint32_t abytes = 0, ebytes = 0;
    int r = task_vec_measure(pdir, argv, ZX_ARGV_MAX, user_src, &argc, &abytes);
    if (r < 0) return r;
    r = task_vec_measure(pdir, envp, ZX_ENVP_MAX, inherit_user, &envc, &ebytes);
    if (r < 0) return r;
    if (abytes + ebytes + (uint32_t)(argc + envc + 2) * 4u > ZX_ARG_MAX) return -ZX_E2BIG;

    uint32_t ptr_bytes = (uint32_t)(argc + 1 + envc + 1) * sizeof(char*);
    char *buf = (char*)kmalloc(ptr_bytes + abytes + ebytes + 1);
    if (!buf) return -ZX_ENOMEM;

    char **av = (char**)buf;
    char **ev = av + argc + 1;
    char *sp = buf + ptr_bytes;

    for (int i = 0; i < argc; i++) {
        av[i] = sp;
        const char *s = argv[i];
        while ((*sp++ = *s++) != '\0') { }
    }
    av[argc] = NULL;
    for (int i = 0; i < envc; i++) {
        ev[i] = sp;
        const char *s = envp[i];
        while ((*sp++ = *s++) != '\0') { }
    }
    ev[envc] = NULL;

    out->argc = argc; out->envc = envc;
    out->argv = av;   out->envp = ev;
    out->buf  = buf;
    return 0;
}

/* Ölçme ile kopyalama arasında başka bir thread dizeleri uzatırsa kernel tamponu taşardı: kesmeler kapalı */
int task_args_pack(task_args_t *out, const char *const *argv, const char *const *envp, int user_src) {
    uint32_t fl = irq_save();
    int r = args_pack_nl(out, argv, envp, user_src);
    irq_restore(fl);
    return r;
}

void task_args_free(task_args_t *a) {
    if (a && a->buf) kfree(a->buf);
    if (a) { a->buf = NULL; a->argv = NULL; a->envp = NULL; a->argc = a->envc = 0; }
}

/* =============================================================================
 * task_build_user_stack() — user stack'in ilk 32 KB'ı + başlangıç yerleşimi
 * =============================================================================
 * Yüksek adresten aşağıya:
 *   [dizeler (argv, envp)] [hizalama] [envp[] NULL] [argv[] NULL] [hizalama]
 *   [envp*] [argv*] [argc]  <- ESP
 * Sayfalar kimlik-eşlemli fiziksel adresler üzerinden yazılır.
 */
static uint8_t *ustack_byte(void **pages, uintptr_t virt) {
    uintptr_t off = virt - USER_STACK_BOTTOM;
    return (uint8_t*)pages[off >> 12] + (off & 0xFFFu);
}

static void ustack_write(void **pages, uintptr_t virt, const void *data, uint32_t len) {
    const uint8_t *d = (const uint8_t*)data;
    for (uint32_t i = 0; i < len; i++) *ustack_byte(pages, virt + i) = d[i];
}

#define WORD ((uintptr_t)sizeof(uintptr_t))      /* yığındaki işaretçi ve sayıların boyu */

static void ustack_write_word(void **pages, uintptr_t virt, uintptr_t v) {
    ustack_write(pages, virt, &v, sizeof(v));
}

/* Linux düzeni: argc, argv[], NULL, envp[], NULL, auxv. C kütüphanesi programın başlıklarını,
 * sayfa boyunu ve yığın korumasının rastgele değerini auxv'den öğrenir. */
static uintptr_t linux_stack(void **pages, uintptr_t sp, const program_t *img, const task_args_t *args, const char *path,
                             const uintptr_t *argv, const uintptr_t *envp) {
    static const char PLATFORM[] = "x86_64";
    uint8_t seed[16];
    uint32_t len = 1;
    while (path[len - 1]) len++;
    random_wait();
    random_bytes(seed, sizeof(seed));
    uintptr_t name = sp -= len;               ustack_write(pages, name, path, len);
    uintptr_t plat = sp -= sizeof(PLATFORM);  ustack_write(pages, plat, PLATFORM, sizeof(PLATFORM));
    uintptr_t rnd  = sp -= sizeof(seed);      ustack_write(pages, rnd, seed, sizeof(seed));

    const uintptr_t aux[][2] = {
        { 3, img->phdr }, { 4, sizeof(elf_phdr_t) }, { 5, img->phnum }, { 6, VMM_PAGE_SIZE }, { 7, img->base }, { 8, 0 }, { 9, img->entry },
        { 11, LINUX_UID }, { 12, LINUX_UID }, { 13, LINUX_UID }, { 14, LINUX_UID }, { 15, plat }, { 16, cpu_features() },
        { 17, 100 }, { 23, 0 }, { 25, rnd }, { 31, name }, { 0, 0 },
    };
    uint32_t argc = (uint32_t)args->argc, envc = (uint32_t)args->envc;
    sp = (sp - (3 + argc + envc) * WORD - sizeof(aux)) & ~(uintptr_t)15;
    uintptr_t at = sp;
    ustack_write_word(pages, at, argc);
    for (uint32_t i = 0; i <= argc; i++) ustack_write_word(pages, at += WORD, i < argc ? argv[i] : 0);
    for (uint32_t i = 0; i <= envc; i++) ustack_write_word(pages, at += WORD, i < envc ? envp[i] : 0);
    ustack_write(pages, at + WORD, aux, sizeof(aux));
    return sp;
}

int task_build_user_stack(const program_t *img, const task_args_t *args, const char *path, uintptr_t *out_esp) {

    void *pages[USER_STACK_PAGES];
    for (uint32_t i = 0; i < USER_STACK_PAGES; i++) {
        void *phys = vmm_new_user_frame();
        if (!phys) return -ZX_ENOMEM;   /* map'lenenler pdir ile birlikte serbest kalır */
        if (vmm_map_page(img->pdir, USER_STACK_BOTTOM + i * VMM_PAGE_SIZE, (uintptr_t)phys,
                         VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_NOEXEC) < 0) {
            pmm_free_block(phys);
            return -ZX_ENOMEM;
        }
        pages[i] = phys;
    }

    uintptr_t sp = USER_STACK_TOP;
    uintptr_t argv_ptrs[ZX_ARGV_MAX + 1];
    uintptr_t envp_ptrs[ZX_ENVP_MAX + 1];

    for (int i = args->envc - 1; i >= 0; i--) {
        uint32_t len = 0;
        while (args->envp[i][len]) len++;
        sp -= len + 1;
        ustack_write(pages, sp, args->envp[i], len + 1);
        envp_ptrs[i] = sp;
    }
    for (int i = args->argc - 1; i >= 0; i--) {
        uint32_t len = 0;
        while (args->argv[i][len]) len++;
        sp -= len + 1;
        ustack_write(pages, sp, args->argv[i], len + 1);
        argv_ptrs[i] = sp;
    }

    if (ARCH_LINUX && img->linux_abi) {          /* dizeler ve işaretçiler ZX_ARG_MAX'ı aşmaz: 32 KB'a sığar */
        *out_esp = linux_stack(pages, sp, img, args, path, argv_ptrs, envp_ptrs);
        return 0;
    }

    sp &= ~(WORD - 1);
    sp -= (uint32_t)(args->envc + 1) * WORD;
    uintptr_t envp_virt = sp;
    for (int i = 0; i < args->envc; i++) ustack_write_word(pages, envp_virt + (uint32_t)i * WORD, envp_ptrs[i]);
    ustack_write_word(pages, envp_virt + (uint32_t)args->envc * WORD, 0);

    sp -= (uint32_t)(args->argc + 1) * WORD;
    uintptr_t argv_virt = sp;
    for (int i = 0; i < args->argc; i++) ustack_write_word(pages, argv_virt + (uint32_t)i * WORD, argv_ptrs[i]);
    ustack_write_word(pages, argv_virt + (uint32_t)args->argc * WORD, 0);

    /* argc/argv/envp üçlüsü 16 bayt hizalı bir adresten başlasın */
    sp &= ~(uintptr_t)15;
    sp -= WORD; ustack_write_word(pages, sp, 0);          /* dolgu: argc 16'nın katında kalsın */
    sp -= WORD; ustack_write_word(pages, sp, envp_virt);
    sp -= WORD; ustack_write_word(pages, sp, argv_virt);
    sp -= WORD; ustack_write_word(pages, sp, (uint32_t)args->argc);

    if (sp < USER_STACK_BOTTOM + 1024u) return -ZX_E2BIG;  /* program için yer kalmalı */
    *out_esp = sp;
    return 0;
}

int task_set_env(task_t *t, const task_args_t *args) {
    if (!t || !args) return -ZX_EINVAL;
    uint32_t total = 1;
    for (int i = 0; i < args->envc; i++) {
        uint32_t l = 0;
        while (args->envp[i][l]) l++;
        total += l + 1;
    }
    char *blk = (char*)kmalloc(total);
    if (!blk) return -ZX_ENOMEM;
    uint32_t o = 0;
    for (int i = 0; i < args->envc; i++) {
        const char *s = args->envp[i];
        while ((blk[o++] = *s++) != '\0') { }
    }
    blk[o] = '\0';
    uint32_t fl = irq_save();
    char *old = t->proc->env_block;
    t->proc->env_block = blk;
    t->proc->env_size  = total;
    irq_restore(fl);
    if (old) kfree(old);
    return 0;
}

void proc_close_kfd(const process_t *p, int32_t kfd) {
    if (kfd < 0) return;
    filelock_drop(vfs_get_node(kfd), FILELOCK_PROC(p->pid));      /* POSIX: dosyanın başka fd'si açık olsa da */
    vfs_close(kfd);
}

static void proc_close_fds(process_t *p) {
    for (uint32_t i = 0; i < p->fd_cap; i++) {
        int32_t kfd = p->fds[i];
        p->fds[i] = TASK_FD_FREE;      /* önce bırak: kapatma hata verirse yeniden denenmesin */
        proc_close_kfd(p, kfd);
    }
}

void proc_set_cloexec(process_t *p, uint32_t fd, int on) {
    uint32_t fl = irq_save(), bit = 1u << (fd % 32);
    p->cloexec[fd / 32] = on ? p->cloexec[fd / 32] | bit : p->cloexec[fd / 32] & ~bit;
    irq_restore(fl);
}

void proc_exec_fds(process_t *p) {
    for (uint32_t i = 0; i < p->fd_cap; i++) {
        int32_t kfd = p->fds[i];
        if (!proc_cloexec(p, i)) continue;
        proc_set_cloexec(p, i, 0);
        p->fds[i] = TASK_FD_FREE;
        proc_close_kfd(p, kfd);
    }
}

uint32_t g_user_procs_max = SEC_USER_PROCS;

uint32_t task_oldest_lookup(void) {
    uint32_t oldest = 0, fl = irq_save();
    task_t *t = g_task_list_head;
    if (t) do {
        if (t->lookup_mark && (!oldest || (int32_t)(t->lookup_mark - oldest) < 0)) oldest = t->lookup_mark;
        t = t->next;
    } while (t != g_task_list_head);
    irq_restore(fl);
    return oldest;
}

uint32_t task_count_user(const char *user, int threads) {
    uint32_t n = 0, fl = irq_save();
    task_t *t = g_task_list_head;
    if (t) do {
        if (t->is_user && (threads || t == t->proc->leader) && !kstrcmp(t->proc->user, user)) n++;
        t = t->next;
    } while (t != g_task_list_head);
    irq_restore(fl);
    return n;
}

/* =============================================================================
 * user_process_create() — Ring 3 işlemi oluşturur (POSIX mirası ile)
 * =============================================================================
 * Ebeveyn bir kullanıcı işlemiyse: tüm fd'ler (referans artırılarak) ve cwd
 * miras alınır — fork+exec sonrası Linux davranışı. Ebeveyn kernel ise
 * stdin/stdout/stderr konsola bağlanır ve cwd "/" olur (shell kendi cwd'sini
 * çağırmadan önce task->cwd'ye yazar).
 * Görev değil pid döner: işlem listeye girdiği an çalışıp bitebilir ve
 * toplanabilir, çağıranın elindeki görev işaretçisi geçersiz olurdu.
 */
int user_process_create(const program_t *img, const char *path, const task_args_t *args) {
    uintptr_t ustack_top = 0;
    int r = task_build_user_stack(img, args, path, &ustack_top);
    if (r < 0) return r;

    task_t *t = (task_t*)kzalloc(sizeof(task_t));
    if (!t) return -ZX_ENOMEM;

    process_t *p = kzalloc(sizeof(process_t));
    t->kernel_stack = p ? kstack_alloc() : NULL;
    if (!t->kernel_stack) { if (p) kfree(p); kfree(t); return -ZX_ENOMEM; }

    t->pid = next_pid();
    proc_init(p, t);
    if (task_set_env(t, args) < 0) {
        kstack_free(t->kernel_stack); kfree(p); kfree(t);
        return -ZX_ENOMEM;
    }

    task_t *parent = task_get_current();

    p->heap_start = img->brk;
    p->heap_end   = img->brk;
    t->parent_pid = parent ? parent->proc->pid : 0;
    const char *name = path;
    for (const char *p = path; *p; p++) if (*p == '/' && p[1]) name = p + 1;
    kstrncpy(t->name, name, TASK_NAME_MAX_LEN);
    t->state = TASK_STATE_READY;
    t->priority = 1;
    t->time_slice = 2;
    t->is_user = 1;
    sec_set_identity(t, path, parent);
    if (img->linux_abi) { p->linux_abi = 1; p->linux_umask = 022; p->caps = 0; }
    if (img->linux_abi && linux_signals_new(p, NULL) < 0) { kstack_free(t->kernel_stack); proc_free(p); kfree(t); return -ZX_ENOMEM; }
    if (kstrcmp(p->user, KENV_USER) && task_count_user(p->user, 0) >= g_user_procs_max) {
        kdbg("proc", "'%s': user '%s' already has %u processes", t->name, p->user, g_user_procs_max);
        kstack_free(t->kernel_stack); proc_free(p); kfree(t);
        return -ZX_EAGAIN;
    }

    uint32_t fl = irq_save();                /* ebeveynin başka bir thread'i arada fd açıp kapatmasın */
    uint32_t fds = parent && parent->is_user ? parent->proc->fd_cap : 0;
    while (fds > TASK_FDS_INLINE && parent->proc->fds[fds - 1] == TASK_FD_FREE) fds--;
    if (proc_fd_grow(p, fds) < 0) {
        irq_restore(fl);
        kstack_free(t->kernel_stack); proc_free(p); kfree(t);
        return -ZX_ENOMEM;
    }
    t->page_directory = img->pdir;
    if (parent && parent->is_user) {
        for (uint32_t i = 0; i < fds; i++) {
            int32_t kfd = proc_cloexec(parent->proc, i) ? TASK_FD_FREE : parent->proc->fds[i];
            if (kfd >= 0) {
                p->fds[i] = (vfs_fd_ref(kfd) >= 0) ? kfd : TASK_FD_FREE;
            } else {
                p->fds[i] = kfd;   /* konsol işaretleri veya boş */
            }
        }
        kstrncpy(p->cwd, parent->proc->cwd[0] ? parent->proc->cwd : "/", TASK_CWD_MAX);
    } else {
        /* Kernel ebeveyn: kendi fds[0..2]'si ayarlıysa (ör. GUI terminalinin
         * pipe'ları) onları stdin/stdout/stderr olarak ver, değilse konsol. */
        static const int32_t console_fd[3] = { TASK_FD_CONSOLE_IN, TASK_FD_CONSOLE_OUT, TASK_FD_CONSOLE_ERR };
        for (int i = 0; i < 3; i++) {
            int32_t kfd = parent ? parent->proc->fds[i] : TASK_FD_FREE;
            if (kfd >= 0 && vfs_fd_ref(kfd) >= 0) p->fds[i] = kfd;
            else if (kfd <= TASK_FD_CONSOLE_IN && kfd >= TASK_FD_CONSOLE_ERR) p->fds[i] = kfd;
            else p->fds[i] = console_fd[i];
        }
        kstrncpy(p->cwd, (parent && parent->proc->cwd[0] == '/') ? parent->proc->cwd : "/", TASK_CWD_MAX);
    }
    irq_restore(fl);

    uintptr_t kstack_top = (uintptr_t)t->kernel_stack + TASK_STACK_SIZE;
    kstack_top &= ~(uintptr_t)7;
    t->kernel_stack_top = kstack_top;

    t->sp = arch_user_frame(kstack_top, img->start, ustack_top);

    int pid = (int)t->pid;
    kinfo("proc", "start pid=%u '%s' argc=%d cwd=%s", t->pid, t->name, args->argc, p->cwd);
    task_list_append(t);        /* en son: bundan sonra t'ye dokunma */
    return pid;
}

/* Çağıranın işleminde yeni bir thread. Yığını ve TLS'i program ayırır. Numarası | -errno */
int user_thread_create(const struct zx_thread *a) {
    task_t *me = task_get_current();
    process_t *p = me->proc;
    page_directory_t *pdir = me->page_directory;
    /* Bozuk bir taban ya da adres kernel'i ring 3'e inerken düşürürdü: baştan sınanır */
    uint64_t all = a->entry | a->sp | a->tls | a->tid_addr;
    if ((uintptr_t)all != all || (a->tid_addr & 3) || a->sp < 16) return -ZX_EINVAL;
    if (!vmm_user_range_ok(pdir, (uintptr_t)a->entry, 1, 0) || !vmm_user_range_ok(pdir, (uintptr_t)a->sp - 16, 16, 1) ||
        (a->tls && !vmm_user_range_ok(pdir, (uintptr_t)a->tls, sizeof(uintptr_t), 1)) ||
        (a->tid_addr && !vmm_user_range_ok(pdir, (uintptr_t)a->tid_addr, 4, 1))) return -ZX_EFAULT;
    if (p->exiting || p->threads >= ZX_THREADS_MAX) return -ZX_EAGAIN;
    if (kstrcmp(p->user, KENV_USER) && task_count_user(p->user, 1) >= SEC_USER_THREADS) return -ZX_EAGAIN;

    task_t *t = kzalloc(sizeof(task_t));
    if (!t) return -ZX_ENOMEM;
    t->kernel_stack = kstack_alloc();
    if (!t->kernel_stack) { kfree(t); return -ZX_ENOMEM; }

    t->pid = next_pid();
    t->parent_pid = 1;                       /* yığınını kendisi bırakamaz: reaper toplar */
    t->proc = p;
    kstrncpy(t->name, me->name, TASK_NAME_MAX_LEN);
    t->state = TASK_STATE_READY;
    t->priority = 1;
    t->time_slice = 2;
    t->is_user = 1;
    t->page_directory = pdir;
    t->tls = (uintptr_t)a->tls;
    t->tid_addr = (uintptr_t)a->tid_addr;
    t->kernel_stack_top = ((uintptr_t)t->kernel_stack + TASK_STACK_SIZE) & ~(uintptr_t)7;
    t->sp = arch_user_frame(t->kernel_stack_top, (uintptr_t)a->entry, (uintptr_t)a->sp);

    int tid = (int)t->pid;
    uint32_t fl = irq_save();
    p->threads++;
    p->refs++;
    /* Thread çalışmadan yazılır: bitip sıfırlaması bundan sonra olsun */
    if (t->tid_addr) *(volatile uint32_t *)t->tid_addr = (uint32_t)tid;
    task_list_append(t);
    irq_restore(fl);
    return tid;
}

#if ARCH_LINUX
/* ── fork, vfork ve Linux thread'i ──────────────────────────────────────── */

/* Başka bir dizindeki sözcüğü yazar; sayfa söz verilmiş ya da ortaksa önce çocuğun olur */
static int poke(page_directory_t *pdir, uintptr_t addr, uint32_t value) {
    uint32_t flags;
    if (vmm_fault_in(pdir, addr) < 0 || vmm_unshare(pdir, addr) <= 0) return -ZX_ENOMEM;
    *(volatile uint32_t *)(vmm_page(pdir, addr, &flags) + (addr & 0xFFFu)) = value;
    return 0;
}

/* Yeni işlem: bellek kopyası (ya da ödünç), açık dosyalar ve kimlik babasınınkidir */
static int clone_process(task_t *t, const task_t *me, const task_clone_t *c) {
    const process_t *from = me->proc;
    process_t *p = kzalloc(sizeof(*p));
    if (!p) return -ZX_ENOMEM;
    proc_init(p, t);
    t->parent_pid = from->pid;
    p->heap_start = from->heap_start;
    p->heap_end   = from->heap_end;
    p->linux_abi  = 1;
    p->linux_umask = from->linux_umask;
    p->group      = proc_group(from);
    p->session    = proc_session(from);
    p->shares     = from->shares;
    kstrncpy(p->cwd, from->cwd, sizeof(p->cwd));
    kstrncpy(p->app, from->app, sizeof(p->app));
    kstrncpy(p->user, from->user, sizeof(p->user));

    int r = vmm_regions_copy(&p->regions, &from->regions);
    if (r == 0) r = proc_fd_grow(p, from->fd_cap);
    if (r == 0) r = linux_signals_new(p, from);
    if (r == 0) {
        t->page_directory = c->flags & CLONE_VM ? pmm_ref_block(me->page_directory) == 0 ? me->page_directory : NULL : vmm_fork_dir(me->page_directory);
        if (!t->page_directory) r = -1;
    }
    if (r == 0 && (c->flags & CLONE_CHILD_SETTID)) r = poke(t->page_directory, c->child_tid, t->pid);
    if (r < 0) {
        vmm_free_dir(t->page_directory);
        vmm_regions_free(&p->regions);
        proc_free(p);
        return -ZX_ENOMEM;
    }
    for (uint32_t i = 0; i < from->fd_cap; i++) {
        int32_t kfd = from->fds[i];
        p->fds[i] = kfd >= 0 && vfs_fd_ref(kfd) < 0 ? TASK_FD_FREE : kfd;
        proc_set_cloexec(p, i, proc_cloexec(from, i));
    }
    return 0;
}

int task_clone(const registers_t *regs, const task_clone_t *c) {
    task_t *me = task_get_current();
    process_t *from = me->proc;
    int thread = (c->flags & CLONE_THREAD) != 0, limited = kstrcmp(from->user, KENV_USER) != 0;
    if (from->exiting || (thread && from->threads >= ZX_THREADS_MAX)) return -ZX_EAGAIN;
    if (limited && (task_count_user(from->user, 1) >= SEC_USER_THREADS || (!thread && task_count_user(from->user, 0) >= g_user_procs_max))) return -ZX_EAGAIN;

    task_t *t = kzalloc(sizeof(*t));
    if (!t) return -ZX_ENOMEM;
    t->kernel_stack = kstack_alloc();
    if (!t->kernel_stack) { kfree(t); return -ZX_EAGAIN; }
    t->pid = next_pid();
    if (thread) {
        t->proc = from;
        t->parent_pid = 1;                   /* yığınını kendisi bırakamaz: reaper toplar */
        t->page_directory = me->page_directory;
        if (c->flags & CLONE_CHILD_SETTID) *(volatile uint32_t *)c->child_tid = t->pid;
    } else {
        int r = clone_process(t, me, c);
        if (r < 0) { kstack_free(t->kernel_stack); kfree(t); return r; }
        if (c->flags & CLONE_VM) {           /* öteki çekirdekteki thread'ler bu belleğe yazabilir */
            t->proc->vfork_tid = me->pid;
            t->proc->shares = from->shares = 1;
        }
    }
    kstrncpy(t->name, me->name, TASK_NAME_MAX_LEN);
    t->state = TASK_STATE_READY;
    t->priority = 1;
    t->time_slice = 2;
    t->is_user = 1;
    t->tls = c->flags & CLONE_SETTLS ? c->tls : me->tls;
    t->gs = me->gs;
    t->tid_addr = c->flags & CLONE_CHILD_CLEARTID ? c->child_tid : 0;
    t->sig_mask = me->sig_mask;
    if (!thread) { t->sig_alt = me->sig_alt; t->sig_alt_size = me->sig_alt_size; }
    fpu_take_out(me);
    t->fpu_used = me->fpu_used;
    for (uint32_t i = 0; i < 512; i++) arch_fpu_area(t->fpu)[i] = arch_fpu_area(me->fpu)[i];
    t->kernel_stack_top = ((uintptr_t)t->kernel_stack + TASK_STACK_SIZE) & ~(uintptr_t)7;
    t->sp = arch_fork_frame(t->kernel_stack_top, regs, c->sp ? c->sp : regs->rsp);

    int pid = (int)t->pid;
    if (!thread) kinfo("proc", "fork  pid=%d '%s' from %u", pid, t->name, from->pid);
    uint32_t fl = irq_save();
    if (thread) { from->threads++; from->refs++; }
    task_list_append(t);                     /* en son: bundan sonra t'ye dokunma */
    irq_restore(fl);
    return pid;
}
#endif

/* =============================================================================
 * task_get_current() — Aktif Görevi Döner
 * =============================================================================
 */
task_t* task_get_current(void) {
    return g_current_task;
}

void task_set_current(task_t *t) {
    if (t) {
        g_current_task = t;
    }
}

task_t *task_get_list_head(void) {
    return g_task_list_head;
}

/* Biten görevin çocuklarını PID 1'e (reaper) devret; yoksa zombileri kalırdı */
static void task_orphan_children(uint32_t pid) {
    uint32_t fl = irq_save();
    task_t *t = g_task_list_head;
    if (t) {
        do {
            if (t->parent_pid == pid) t->parent_pid = 1;
            t = t->next;
        } while (t != g_task_list_head);
    }
    irq_restore(fl);
}

static task_t *task_find_nl(uint32_t pid) {
    task_t *t = g_task_list_head;
    if (!t) return NULL;
    do {
        if (t->pid == pid) return t;
        t = t->next;
    } while (t != g_task_list_head);
    return NULL;
}

/* Ebeveyn toplayabilir mi? İlk thread, işlemin son thread'i de bitene dek listede kalır */
static int task_reapable(const task_t *t) {
    return t->state == TASK_STATE_ZOMBIE && (t != t->proc->leader || t->proc->threads == 0);
}

/* task_wait() içinde uyuyan ebeveyni hemen uyandırır (kesmeler kapalı çağrılır) */
static void task_wake_parent(const task_t *child) {
    task_t *t = g_task_list_head;
    do {
        if (t->proc->pid == child->parent_pid && t->wait_child && t->state == TASK_STATE_WAITING) task_make_ready(t);
        t = t->next;
    } while (t != g_task_list_head);
}

void task_vfork_done(process_t *p) {
    task_t *t = p->vfork_tid ? task_find_nl(p->vfork_tid) : NULL;
    p->vfork_tid = 0;
    if (t && t->state == TASK_STATE_WAITING) task_make_ready(t);
}

#if ARCH_LINUX
void task_vfork_wait(uint32_t pid) {
    uint32_t fl = irq_save();
    for (const task_t *t; (t = task_find_nl(pid)) != NULL && t->proc->vfork_tid; ) task_sleep_ms(500);
    irq_restore(fl);
}
#endif

/* Kesmeler kapalı çağrılır. Bundan sonra t'yi ebeveyni serbest bırakabilir. */
static void task_zombie(task_t *t) {
    process_t *p = t->proc;
    t->state = TASK_STATE_ZOMBIE;
    if (--p->threads == 0) {
        task_vfork_done(p);
        linux_signal_child(p->leader);
        task_wake_parent(p->leader);
    }
    if (t != p->leader)    task_wake_parent(t);
}

/* Görev kaydını ZOMBIE yapar ve bir daha dönmez */
static void __attribute__((noreturn)) task_finish(task_t *curr) {
    cpu_cli();
    curr->lookup_mark = 0;
    task_zombie(curr);

    /* ZOMBIE görev ASLA kendi kod akışına geri dönmemeli. schedule() başka
     * çalıştırılabilir görev bulamazsa geri döner; bu durumda kesmeleri açıp
     * bir görev READY olana (ör. uyuyan idle/PID 0 uyanana) kadar bekleriz. */
    for (;;) {
        schedule();
        __asm__ volatile ("sti; hlt");
    }
}

/* Başka bir thread'i olduğu yerde durdurur; bir kernel fonksiyonunun ortasında uyuyor olabilir (kesmeler kapalı) */
static void task_stop(task_t *t) {
    smp_recall(t);
    wait_cancel(t);
    t->state = TASK_STATE_BLOCKED;           /* tuttukları bırakılırken artık çalışmasın */
    fat32_release_locks_of(t);
    task_drop_held(t);
}

/* p'nin except dışındaki yaşayan ilk thread'i; disk: yalnızca disk kilidini tutan */
static task_t *proc_thread(const process_t *p, const task_t *except, int disk) {
    task_t *t = g_task_list_head;
    do {
        if (t->proc == p && t != except && t->state != TASK_STATE_ZOMBIE && (!disk || fat32_lock_held_by(t))) return t;
        t = t->next;
    } while (t != g_task_list_head);
    return NULL;
}

/* Disk yazmasının ortasında öldürmek FAT tablosunu yarım bırakırdı: en çok 2 sn bitmesini bekler.
 * Biten çağrı p->exiting yüzünden programa dönmez, yani yenisi başlamaz. (kesmeler kapalı) */
static void proc_wait_disk(uint32_t pid, const task_t *except) {
    for (int tries = 0; tries < 200; tries++) {
        const task_t *t = task_find_nl(pid);        /* uyurken işlem bitip serbest kalmış olabilir */
        if (!t || !proc_thread(t->proc, except, 1)) return;
        task_sleep_ms(10);
    }
}

/* Çağıran dışındaki thread'leri bitirir (kesmeler kapalı) */
static void proc_stop_others(task_t *me) {
    task_t *t;
    proc_wait_disk(me->proc->pid, me);
    while ((t = proc_thread(me->proc, me, 0)) != NULL) {
        task_stop(t);
        task_zombie(t);
    }
}

void task_kill_siblings(page_directory_t *pdir) {
    task_t *me = task_get_current();
    uint32_t fl = irq_save();
    proc_stop_others(me);
    task_t *t = me;                          /* toplanmayı bekleyenler eski dizini göstermesin */
    do {
        if (t->proc == me->proc) t->page_directory = pdir;
        t = t->next;
    } while (t != me);
    irq_restore(fl);
}

static void proc_set_exit(process_t *p, int32_t code) {
    if (p->exiting) return;                  /* ilk söylenen kod geçerlidir */
    p->exiting = 1;
    p->exit_code = code;
}

/* =============================================================================
 * task_exit() — Çağıranın işlemini bitirir (kernel thread'inde: kendisini)
 * =============================================================================
 */
void task_exit(int32_t exit_code) {
    task_t *curr = task_get_current();
    if (!curr || curr->pid == 0) return;
    process_t *p = curr->proc;

    uint32_t fl = irq_save();
    proc_set_exit(p, exit_code);
    task_drop_held(curr);
    proc_stop_others(curr);
    irq_restore(fl);

    if (curr->is_user) kinfo("proc", "exit  pid=%u '%s' status=%d", p->pid, curr->name, p->exit_code);
    else              kdbg("task", "thread %u '%s' exited (%d)", curr->pid, curr->name, p->exit_code);

    task_orphan_children(p->pid);
    if (curr->is_user) wm_release_owner_windows((int32_t)p->pid);

    /* POSIX: fd'ler çıkışta kapanır (reap'i beklemeden). Böylece bir pipe'ın
     * yazar ucu, yazan işlem bitince hemen EOF üretir. */
    proc_close_fds(p);

    task_finish(curr);
}

void task_exit_thread(void) {
    task_t *t = task_get_current();
    cpu_cli();
    task_drop_held(t);
    if (t->proc->threads == 1 || t->proc->exiting) task_exit(0);
    if (t->tid_addr && vmm_user_range_ok(t->page_directory, t->tid_addr, 4, 1)) {
        *(volatile uint32_t *)t->tid_addr = 0;
        futex_wake(t->tid_addr, 0xFFFFFFFFu, 0xFFFFFFFFu);
    }
    task_finish(t);
}

void task_exit_raw(void) {
    task_t *t = task_get_current();
    if (!t || t->pid == 0) return;
    process_t *p = t->proc;
    cpu_cli();
    proc_set_exit(p, -1);
    /* Hangi kaynağın bozuk olduğu bilinmiyor: hepsi sızdırılır, ebeveyn de dokunmaz */
    p->fds = p->fds0;
    p->fd_cap = TASK_FDS_INLINE;
    for (int i = 0; i < TASK_FDS_INLINE; i++) p->fds[i] = TASK_FD_FREE;
    zx_handle_table_init(&p->handle_table);
    p->env_block = NULL;
    t->held_fd = 0;
    t->held_obj = NULL;
    proc_stop_others(t);
    task_orphan_children(p->pid);
    task_finish(t);
}

/* =============================================================================
 * task_kill() — Bir işlemi bütün thread'leriyle sonlandırır (Ctrl+C, Görev Yöneticisi)
 * =============================================================================
 */
void task_kill(int32_t pid) {
    if (pid <= 2) return; /* Do not kill kernel/init tasks */

    uint32_t fl = irq_save();
    task_t *t = task_find_nl((uint32_t)pid);
    if (!t || t != t->proc->leader || t->proc->threads == 0 || t->critical) { irq_restore(fl); return; }
    if (t->proc == g_current_task->proc) { irq_restore(fl); task_exit(t->proc->linux_abi ? -9 : -1); }

    proc_set_exit(t->proc, t->proc->linux_abi ? -9 : -1);           /* Linux: SIGKILL */
    proc_wait_disk((uint32_t)pid, NULL);
    t = task_find_nl((uint32_t)pid);
    if (!t || t->proc->threads == 0) { irq_restore(fl); return; }    /* beklerken kendisi bitti */

    process_t *p = t->proc;
    task_t *e = g_task_list_head;
    do {                                     /* önce hepsi durur, sonra ortak mal bırakılır */
        if (e->proc == p && e->state != TASK_STATE_ZOMBIE) task_stop(e);
        e = e->next;
    } while (e != g_task_list_head);
    task_orphan_children(p->pid);
    if (t->is_user) wm_release_owner_windows((int32_t)p->pid);
    proc_close_fds(p);
    while ((e = proc_thread(p, NULL, 0)) != NULL) task_zombie(e);
    irq_restore(fl);
    kinfo("proc", "pid=%d killed", pid);
}

int task_kill_user(uint32_t pid, const task_t *by) {
    uint32_t fl = irq_save();
    task_t *t = task_find_nl(pid);
    /* Kernel thread'i öldürmek ortak bir kilidi açık bırakabilir */
    int alive = t && task_is_process(t);
    int own = alive && by && (t->proc == by->proc || t->parent_pid == by->proc->pid);
    int foreign = alive && by && kstrcmp(t->proc->user, by->proc->user) != 0;
    irq_restore(fl);
    if (!alive) return -ZX_ESRCH;
    if (by && !own) {
        int r = sec_check(ZX_CAP_PROCESS, "kill");
        if (r == 0 && foreign) r = sec_check(ZX_CAP_USERS, "kill");
        if (r < 0) return r;
    }
    task_kill((int32_t)pid);
    return 0;
}

/* =============================================================================
 * Uyuma / bloklanma
 * =============================================================================
 * Durum kesmeler kapalıyken yazılır ve sınanır; böylece uyandırma kaçırılamaz.
 * Çalıştırılacak başka görev yoksa "sti; hlt" ile kesme beklenir: syscall'lar
 * IF=0 çalıştığından düz bir hlt işlemciyi sonsuza dek durdururdu.
 */
static void task_park(task_t *curr, task_state_t st) {
    uint32_t fl = irq_save();
    curr->state = st;
    while (curr->state == st) {
        schedule();
        if (curr->state == st) __asm__ volatile ("sti; hlt; cli" ::: "memory");
    }
    irq_restore(fl);
}

void task_sleep_ms(uint32_t ms) {
    task_t *curr = task_get_current();
    if (!curr) return;
    curr->wake_tick = timer_get_ticks() + ms / 10 + (ms % 10 ? 1 : 0);
    task_park(curr, TASK_STATE_WAITING);
}

int task_sleep_signal(uint32_t ms) {
    task_t *me = task_get_current();
    uint32_t fl = irq_save();
    int r = linux_signal_pending(me) ? -ZX_EINTR : 0;
    if (r == 0) {
        me->sig_wake = 1;
        task_sleep_ms(ms);
        me->sig_wake = 0;
        if (linux_signal_pending(me)) r = -ZX_EINTR;
    }
    irq_restore(fl);
    return r;
}

/* Yalnızca task_unblock() uyandırır (bkz. wait.c) */
void task_block(void) {
    task_t *curr = task_get_current();
    if (curr) task_park(curr, TASK_STATE_BLOCKED);
}

/* Bloklanmış ya da bekleme kuyruğunda süreli uyuyan görevi uyandırır */
void task_unblock(task_t *task) {
    if (!task) return;
    if (task->state == TASK_STATE_BLOCKED || (task->state == TASK_STATE_WAITING && task->wait_q)) {
        task_make_ready(task);
    }
}

/* =============================================================================
 * task_destroy() - Tam Görev Temizliği
 * =============================================================================
 */
void task_destroy(task_t *task) {
    if (!task) return;

    wait_cancel(task);
    fpu_release(task);

    /* İlk thread en son toplanabilir hale gelir (task_reapable): programın belleği onunla birlikte, hemen geri verilir.
     * Öteki thread'lerin kaydını PID 1 biraz sonra toplar; onların beklediği yalnızca process_t'dir. */
    process_t *p = task->proc;
    if (task == p->leader) {
        page_directory_t *pdir = task->page_directory;
        uint32_t fl = irq_save();
        task_t *t = g_task_list_head;
        do {
            if (t->proc == p) t->page_directory = vmm_get_kernel_page_directory();
            t = t->next;
        } while (t != g_task_list_head);
        irq_restore(fl);
        proc_close_fds(p);
        zx_handle_table_destroy(&p->handle_table);
        vmm_free_dir(pdir);
        vmm_regions_free(&p->regions);
    }
    uint32_t fl = irq_save();
    int last = --p->refs == 0;
    irq_restore(fl);
    if (last) proc_free(p);

    /* 3. Kernel Stack ve Task Struct (Heap) Temizliği */
    if (task->kernel_stack) {
        kstack_free(task->kernel_stack);
    }
    kfree(task);
}

/* =============================================================================
 * task_waitpid() - Bir görevin (çocuğun) sonlanmasını bekle ve zombiyi temizle
 * pid == -1 ise herhangi bir çocuğun sonlanmasını bekler.
 * =============================================================================
 */
/* task_wait() — pid (veya -1: herhangi biri; Linux programında -grup) çocuğunun bitmesini bekler.
 * Dönüş: toplanan çocuğun pid'i (çıkış kodu *status'a), uygun çocuk yoksa -1.
 * nohang != 0 ise beklemez: çocuk var ama henüz bitmemişse 0 döner. */
int32_t task_wait(int32_t pid, int32_t *status, int nohang) {
    if (!g_task_list_head) return -1;
    task_t *current = task_get_current();
    if (!current) return -1;

    while (1) {
        bool has_children = false;
        task_t *zombie_to_reap = NULL;

        uint32_t fl = irq_save();
        task_t *curr = g_task_list_head->next;
        while (curr != g_task_list_head) {
            if (curr->parent_pid == current->proc->pid &&
                (pid == -1 || curr->pid == (uint32_t)pid || (pid < -1 && current->proc->linux_abi && proc_group(curr->proc) == 0u - (uint32_t)pid))) {
                has_children = true;
                if (task_reapable(curr)) {
                    zombie_to_reap = curr;
                    break;
                }
            }
            curr = curr->next;
        }
        if (zombie_to_reap) {
            /* Listeden kesmeler kapalıyken çıkar (zamanlayıcı listeyi geziyor) */
            scheduler_forget(zombie_to_reap);
            zombie_to_reap->prev->next = zombie_to_reap->next;
            zombie_to_reap->next->prev = zombie_to_reap->prev;
        } else if (has_children && !nohang) {
            /* Kesmeler kapalıyken uyunur: arada biten çocuk kaçmaz. Süre yalnızca güvencedir. */
            current->wait_child = 1;
            int cut = task_sleep_signal(500);
            current->wait_child = 0;
            irq_restore(fl);
            if (cut) return cut;
            continue;
        }
        irq_restore(fl);

        if (!has_children) return -1; /* Beklenecek uygun bir çocuk kalmadı */

        if (zombie_to_reap) {
            int32_t reaped = (int32_t)zombie_to_reap->pid;
            if (status) *status = zombie_to_reap->proc->exit_code;
            kdbg("task", "pid %u reaped by %u", zombie_to_reap->pid, current->pid);
            task_destroy(zombie_to_reap);
            return reaped;
        }

        return 0;      /* nohang: çocuk var ama bitmedi */
    }
}

/* Eski arayüz: çıkış kodunu döndürür (uygun çocuk yoksa -1) */
int32_t task_waitpid(int32_t pid) {
    int32_t status = -1;
    if (task_wait(pid, &status, 0) < 0) return -1;
    return status;
}

/* =============================================================================
 * kernel_init_thread() - PID 1 Init Süreci
 * =============================================================================
 */
static void kernel_init_thread(void) {
    /* Bozuk bir zombi temizlenirken hata olursa buradan sürülür: zombi listeden
     * çoktan çıkarıldığı için aynı hata yinelenmez, yalnızca belleği sızar. */
    static void *point[5];
    __builtin_setjmp(point);
    task_get_current()->recover = point;
    cpu_sti();

    while (1) {
        if (task_waitpid(-1) < 0) {
            task_sleep_ms(100);
        }
    }
}
