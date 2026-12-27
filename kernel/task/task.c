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
#include "libc.h"
#include "task.h"
#include "fpu.h"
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
#include "usermode.h"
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


static void kernel_init_thread(void);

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
    g_main_task.esp              = cpu_read_esp();
    g_main_task.ebp              = g_main_task.esp;
    g_main_task.eip              = 0;
    g_main_task.eflags           = 0x202; /* Interrupts Enabled */
    g_main_task.page_directory   = vmm_get_kernel_page_directory();
    g_main_task.kernel_stack     = (void*)0x7000;
    g_main_task.kernel_stack_top = 0x7BDC;

    g_main_task.cwd[0] = '/';
    g_main_task.cwd[1] = '\0';
    for (int i = 0; i < TASK_MAX_FDS; i++) g_main_task.fds[i] = TASK_FD_FREE;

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

    t->karg             = arg;
    t->pid              = next_pid();
    t->parent_pid       = 1;   /* kernel thread'leri init'e aittir (zombileri o toplar) */
    kstrncpy(t->name, name ? name : "kthread", TASK_NAME_MAX_LEN - 1);
    t->state            = TASK_STATE_READY;
    t->priority         = 1;
    t->time_slice       = 10;
    t->page_directory   = vmm_get_kernel_page_directory();
    zx_handle_table_init(&t->handle_table);
    /* kzalloc fds[]'i 0 yapar; 0 geçerli bir global fd olduğundan, thread
     * temizlenirken yanlışlıkla global fd 0 kapatılırdı. */
    for (int i = 0; i < TASK_MAX_FDS; i++) t->fds[i] = TASK_FD_FREE;
    t->cwd[0] = '/';
    t->cwd[1] = '\0';

    /* 2. Koruma sayfalı 16 KB kernel yığını */
    t->kernel_stack     = kstack_alloc();
    if (!t->kernel_stack) {
        kerr("task", "out of memory for stack of '%s'", t->name);
        kfree(t);
        return NULL;
    }

    /* Stack Tepesini Hesapla & 8-Byte Hizala */
    uint32_t stack_top = (uint32_t)t->kernel_stack + TASK_STACK_SIZE;
    stack_top &= ~0x07; /* 8-byte alignment */
    t->kernel_stack_top = stack_top;

    /* Giriş fonksiyonu 'ret' yaparsa kthread_return'e düşsün (eskiden çöp
     * bir adrese atlıyordu; bu yüzden thread'ler hlt döngüsüyle bitiyordu). */
    stack_top -= 4;
    *(uint32_t *)stack_top = (uint32_t)kthread_return;

    /* 3. Trampoline Frame Hazırlığı (switch_to ilk popad + ret için) */
    stack_top -= sizeof(task_context_t);
    task_context_t *ctx = (task_context_t*)stack_top;

    ctx->eflags = 0x202;                 /* Interrupts Enabled (EFLAGS.IF = 1) */
    ctx->eip    = (uint32_t)entry_point; /* Thread Giriş Adresi */
    ctx->eax    = 0;
    ctx->ecx    = 0;
    ctx->edx    = 0;
    ctx->ebx    = 0;
    ctx->esp    = stack_top;
    ctx->ebp    = stack_top;
    ctx->esi    = 0;
    ctx->edi    = 0;

    t->esp    = stack_top;
    t->ebp    = stack_top;
    t->eip    = (uint32_t)entry_point;
    t->eflags = 0x202;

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

static int task_user_range_ok(page_directory_t *pdir, uint32_t addr, uint32_t len) {
    return vmm_user_range_ok(pdir, addr, len, 0);
}

/* Dize uzunluğu (sonlandırıcı hariç); geçersiz/çok uzunsa -1 */
static int task_strlen_checked(page_directory_t *pdir, const char *s, uint32_t max, int user_src) {
    if (!s) return -1;
    for (uint32_t i = 0; i < max; i++) {
        if (user_src && (i == 0 || (((uint32_t)s + i) & 0xFFFu) == 0)) {
            if (!task_user_range_ok(pdir, (uint32_t)s + i, 1)) return -1;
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
        if (user_src && !task_user_range_ok(pdir, (uint32_t)&vec[i], sizeof(char*))) return -ZX_EFAULT;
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

int task_args_pack(task_args_t *out, const char *const *argv, const char *const *envp, int user_src) {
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
        if (cur && cur->is_user && cur->env_block) {
            const char *p = cur->env_block;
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

void task_args_free(task_args_t *a) {
    if (a && a->buf) kfree(a->buf);
    if (a) { a->buf = NULL; a->argv = NULL; a->envp = NULL; a->argc = a->envc = 0; }
}

/* =============================================================================
 * task_build_user_stack() — 32 KB user stack + başlangıç yerleşimi
 * =============================================================================
 * Yüksek adresten aşağıya:
 *   [dizeler (argv, envp)] [hizalama] [envp[] NULL] [argv[] NULL] [hizalama]
 *   [envp*] [argv*] [argc]  <- ESP
 * Sayfalar kimlik-eşlemli fiziksel adresler üzerinden yazılır.
 */
static uint8_t *ustack_byte(void **pages, uint32_t virt) {
    uint32_t off = virt - USER_STACK_BOTTOM;
    return (uint8_t*)pages[off >> 12] + (off & 0xFFFu);
}

static void ustack_write(void **pages, uint32_t virt, const void *data, uint32_t len) {
    const uint8_t *d = (const uint8_t*)data;
    for (uint32_t i = 0; i < len; i++) *ustack_byte(pages, virt + i) = d[i];
}

static void ustack_write32(void **pages, uint32_t virt, uint32_t v) {
    ustack_write(pages, virt, &v, 4);
}

int task_build_user_stack(page_directory_t *pdir, const task_args_t *args, uint32_t *out_esp) {
    if (!pdir || !args || !out_esp) return -ZX_EINVAL;

    void *pages[USER_STACK_PAGES];
    for (uint32_t i = 0; i < USER_STACK_PAGES; i++) {
        void *phys = pmm_alloc_block();
        if (!phys) return -ZX_ENOMEM;   /* map'lenenler pdir ile birlikte serbest kalır */
        uint8_t *b = (uint8_t*)phys;
        for (uint32_t k = 0; k < VMM_PAGE_SIZE; k++) b[k] = 0;
        if (vmm_map_page(pdir, USER_STACK_BOTTOM + i * VMM_PAGE_SIZE, (uint32_t)phys,
                         VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER) < 0) {
            pmm_free_block(phys);
            return -ZX_ENOMEM;
        }
        pages[i] = phys;
    }

    uint32_t sp = USER_STACK_TOP;
    uint32_t argv_ptrs[ZX_ARGV_MAX + 1];
    uint32_t envp_ptrs[ZX_ENVP_MAX + 1];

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

    sp &= ~3u;
    sp -= (uint32_t)(args->envc + 1) * 4u;
    uint32_t envp_virt = sp;
    for (int i = 0; i < args->envc; i++) ustack_write32(pages, envp_virt + (uint32_t)i * 4u, envp_ptrs[i]);
    ustack_write32(pages, envp_virt + (uint32_t)args->envc * 4u, 0);

    sp -= (uint32_t)(args->argc + 1) * 4u;
    uint32_t argv_virt = sp;
    for (int i = 0; i < args->argc; i++) ustack_write32(pages, argv_virt + (uint32_t)i * 4u, argv_ptrs[i]);
    ustack_write32(pages, argv_virt + (uint32_t)args->argc * 4u, 0);

    /* argc/argv/envp üçlüsü 16 bayt hizalı bir adresten başlasın */
    sp &= ~0x0Fu;
    sp -= 4; ustack_write32(pages, sp, 0);          /* dolgu: argc 16'nın katında kalsın */
    sp -= 4; ustack_write32(pages, sp, envp_virt);
    sp -= 4; ustack_write32(pages, sp, argv_virt);
    sp -= 4; ustack_write32(pages, sp, (uint32_t)args->argc);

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
    if (t->env_block) kfree(t->env_block);
    t->env_block = blk;
    t->env_size  = total;
    return 0;
}

void task_close_all_fds(task_t *t) {
    if (!t) return;
    for (int i = 0; i < TASK_MAX_FDS; i++) {
        int32_t kfd = t->fds[i];
        t->fds[i] = TASK_FD_FREE;      /* önce bırak: kapatma hata verirse yeniden denenmesin */
        if (kfd >= 0) vfs_close(kfd);
    }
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
int user_process_create(uint32_t entry, uint32_t brk, const char *path, page_directory_t *pdir,
                        const task_args_t *args) {
    uint32_t ustack_top = 0;
    int r = task_build_user_stack(pdir, args, &ustack_top);
    if (r < 0) return r;

    task_t *t = (task_t*)kzalloc(sizeof(task_t));
    if (!t) return -ZX_ENOMEM;

    t->kernel_stack = kstack_alloc();
    if (!t->kernel_stack) { kfree(t); return -ZX_ENOMEM; }

    if (task_set_env(t, args) < 0) {
        kstack_free(t->kernel_stack); kfree(t);
        return -ZX_ENOMEM;
    }

    task_t *parent = task_get_current();

    t->pid = next_pid();
    t->heap_start = brk;
    t->heap_end   = brk;
    t->parent_pid = parent ? parent->pid : 0;
    const char *name = path;
    for (const char *p = path; *p; p++) if (*p == '/' && p[1]) name = p + 1;
    kstrncpy(t->name, name, TASK_NAME_MAX_LEN);
    t->state = TASK_STATE_READY;
    t->priority = 1;
    t->time_slice = 2;
    t->wake_tick = 0;
    t->exit_code = 0;
    t->is_user = 1;
    sec_set_identity(t, path, parent);
    t->page_directory = pdir;
    zx_handle_table_init(&t->handle_table);

    if (parent && parent->is_user) {
        for (int i = 0; i < TASK_MAX_FDS; i++) {
            int32_t kfd = parent->fds[i];
            if (kfd >= 0) {
                t->fds[i] = (vfs_fd_ref(kfd) >= 0) ? kfd : TASK_FD_FREE;
            } else {
                t->fds[i] = kfd;   /* konsol işaretleri veya boş */
            }
        }
        kstrncpy(t->cwd, parent->cwd[0] ? parent->cwd : "/", TASK_CWD_MAX);
    } else {
        /* Kernel ebeveyn: kendi fds[0..2]'si ayarlıysa (ör. GUI terminalinin
         * pipe'ları) onları stdin/stdout/stderr olarak ver, değilse konsol. */
        static const int32_t console_fd[3] = { TASK_FD_CONSOLE_IN, TASK_FD_CONSOLE_OUT, TASK_FD_CONSOLE_ERR };
        for (int i = 0; i < 3; i++) {
            int32_t kfd = parent ? parent->fds[i] : TASK_FD_FREE;
            if (kfd >= 0 && vfs_fd_ref(kfd) >= 0) t->fds[i] = kfd;
            else if (kfd <= TASK_FD_CONSOLE_IN && kfd >= TASK_FD_CONSOLE_ERR) t->fds[i] = kfd;
            else t->fds[i] = console_fd[i];
        }
        for (int i = 3; i < TASK_MAX_FDS; i++) t->fds[i] = TASK_FD_FREE;
        kstrncpy(t->cwd, (parent && parent->cwd[0] == '/') ? parent->cwd : "/", TASK_CWD_MAX);
    }

    uint32_t kstack_top = (uint32_t)t->kernel_stack + TASK_STACK_SIZE;
    kstack_top &= ~0x07u;
    t->kernel_stack_top = kstack_top;

    /* Trampoline: enter_usermode(entry_point, user_stack_top) */
    uint32_t *targs = (uint32_t*)(kstack_top - 12);
    targs[0] = 0;
    targs[1] = entry;
    targs[2] = ustack_top;

    kstack_top -= sizeof(task_context_t) + 12;
    task_context_t *ctx = (task_context_t*)kstack_top;
    ctx->eflags = 0x202;
    ctx->eip    = (uint32_t)enter_usermode;
    ctx->eax = ctx->ecx = ctx->edx = ctx->ebx = 0;
    ctx->esp    = kstack_top;
    ctx->ebp    = kstack_top;
    ctx->esi = ctx->edi = 0;

    t->esp = kstack_top;
    t->ebp = kstack_top;
    t->eip = (uint32_t)enter_usermode;

    int pid = (int)t->pid;
    kinfo("proc", "start pid=%u '%s' argc=%d cwd=%s", t->pid, t->name, args->argc, t->cwd);
    task_list_append(t);        /* en son: bundan sonra t'ye dokunma */
    return pid;
}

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

/* task_wait() içinde uyuyan ebeveyni hemen uyandırır (kesmeler kapalı çağrılır) */
static void task_wake_parent(const task_t *child) {
    task_t *p = task_find_nl(child->parent_pid);
    if (p && p->wait_child && p->state == TASK_STATE_WAITING) task_make_ready(p);
}

static void task_finish(task_t *curr, int32_t exit_code) __attribute__((noreturn));

/* =============================================================================
 * task_exit() — Görevi ZOMBIE Seviyesine Alır ve CPU'yu Bırakır (Adım 3.5.1)
 * =============================================================================
 */
void task_exit(int32_t exit_code) {
    task_t *curr = task_get_current();
    if (!curr || curr->pid == 0) return;

    if (curr->is_user) kinfo("proc", "exit  pid=%u '%s' status=%d", curr->pid, curr->name, exit_code);
    else              kdbg("task", "thread %u '%s' exited (%d)", curr->pid, curr->name, exit_code);

    task_orphan_children(curr->pid);
    if (curr->is_user) wm_release_owner_windows((int32_t)curr->pid);

    /* POSIX: fd'ler çıkışta kapanır (reap'i beklemeden). Böylece bir pipe'ın
     * yazar ucu, yazan işlem bitince hemen EOF üretir. */
    task_close_all_fds(curr);

    task_finish(curr, exit_code);
}

/* Görev kaydını ZOMBIE yapar ve bir daha dönmez */
static void __attribute__((noreturn)) task_finish(task_t *curr, int32_t exit_code) {
    cpu_cli();
    curr->exit_code = exit_code;         /* ZOMBIE olduğu an ebeveyn okuyabilir */
    curr->state = TASK_STATE_ZOMBIE;
    task_wake_parent(curr);

    /* ZOMBIE görev ASLA kendi kod akışına geri dönmemeli. schedule() başka
     * çalıştırılabilir görev bulamazsa geri döner; bu durumda kesmeleri açıp
     * bir görev READY olana (ör. uyuyan idle/PID 0 uyanana) kadar bekleriz. */
    for (;;) {
        schedule();
        __asm__ volatile ("sti; hlt");
    }
}

void task_exit_raw(void) {
    task_t *t = task_get_current();
    if (!t || t->pid == 0) return;
    /* Hangi kaynağın bozuk olduğu bilinmiyor: hepsi sızdırılır, ebeveyn de dokunmaz */
    for (int i = 0; i < TASK_MAX_FDS; i++) t->fds[i] = TASK_FD_FREE;
    zx_handle_table_init(&t->handle_table);
    t->env_block = NULL;
    task_orphan_children(t->pid);
    task_finish(t, -1);
}

/* =============================================================================
 * task_kill() — Başka bir görevi sonlandırır (Ctrl+C, Görev Yöneticisi)
 * =============================================================================
 * Hedef bir kernel fonksiyonunun ortasında uyuyor olabilir; tuttuğu ortak
 * kaynaklar burada bırakılır: FAT32 kilidi, bekleme kuyruğu kaydı, fd'ler, çocuklar.
 */
void task_kill(int32_t pid) {
    if (pid <= 2) return; /* Do not kill kernel/init tasks */

    uint32_t fl = irq_save();
    task_t *t;
    for (int tries = 0; ; tries++) {
        t = task_find_nl((uint32_t)pid);
        if (!t || t->state == TASK_STATE_ZOMBIE || t->critical) { irq_restore(fl); return; }
        if (t == g_current_task) { irq_restore(fl); task_exit(-1); }
        /* Disk yazmasının ortasında öldürmek FAT tablosunu yarım bırakırdı: bitmesini bekle */
        if (!fat32_lock_held_by(t) || tries >= 200) break;
        task_sleep_ms(10);
    }

    wait_cancel(t);
    t->state = TASK_STATE_BLOCKED;       /* fd'ler kapanırken artık çalışmasın */
    fat32_release_locks_of(t);
    task_orphan_children(t->pid);
    if (t->is_user) wm_release_owner_windows((int32_t)t->pid);
    task_close_all_fds(t);
    t->exit_code = -1;
    t->state = TASK_STATE_ZOMBIE;        /* bundan sonra ebeveyni t'yi serbest bırakabilir */
    task_wake_parent(t);
    irq_restore(fl);
    kinfo("proc", "pid=%d killed", pid);
}

int task_kill_user(uint32_t pid, const task_t *by) {
    uint32_t fl = irq_save();
    task_t *t = task_find_nl(pid);
    /* Kernel thread'i öldürmek ortak bir kilidi açık bırakabilir */
    int alive = t && t->is_user && t->state != TASK_STATE_ZOMBIE;
    int own = alive && by && (t == by || t->parent_pid == by->pid);
    int foreign = alive && by && kstrcmp(t->user, by->user) != 0;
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

    /* 1. Kapatılmamış Bütün Dosyalar (ve Soketleri) Kapat */
    for (int i = 0; i < TASK_MAX_FDS; i++) {
        if (task->fds[i] >= 0) {
            vfs_close(task->fds[i]);
            task->fds[i] = TASK_FD_FREE;
        }
    }

    /* 2. User Page Directory (ve mapped user memory) Temizliği */
    if (task->page_directory) {
        zx_handle_table_destroy(&task->handle_table);
        vmm_free_dir(task->page_directory);
    }

    if (task->env_block) {
        kfree(task->env_block);
        task->env_block = NULL;
    }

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
/* task_wait() — pid (veya -1: herhangi biri) çocuğunun bitmesini bekler.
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
            if (curr->parent_pid == current->pid &&
                (pid == -1 || curr->pid == (uint32_t)pid)) {
                has_children = true;
                if (curr->state == TASK_STATE_ZOMBIE) {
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
            task_sleep_ms(500);
            current->wait_child = 0;
            irq_restore(fl);
            continue;
        }
        irq_restore(fl);

        if (!has_children) return -1; /* Beklenecek uygun bir çocuk kalmadı */

        if (zombie_to_reap) {
            int32_t reaped = (int32_t)zombie_to_reap->pid;
            if (status) *status = zombie_to_reap->exit_code;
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
