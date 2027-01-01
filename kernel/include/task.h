/* =============================================================================
 * ZeruX OS — Process Control Block (PCB / task_t) Header
 * File: kernel/include/task.h
 * =============================================================================
 *
 * İşlem Yönetimi (Process Management) ve Kernel Thread yapıları.
 * Her bir görevin (task/thread) durumunu (READY, RUNNING, SLEEPING, ZOMBIE),
 * stack adreslerini, CPU register bağlamını (context) ve PID bilgilerini saklar.
 * =============================================================================
 */

#ifndef TASK_H
#define TASK_H

#include <stdint.h>
#include <stddef.h>
#include "arch.h"
#include "vmm.h"
#include "object.h"
#include "zerux/abi.h"

#define TASK_NAME_MAX_LEN 32
/* Ring 3 sanal adres yerleşimi:
 *   ELF segmentleri + heap : VMM_USER_BASE .. USER_HEAP_LIMIT
 *   koruma (guard) boşluğu : USER_HEAP_LIMIT .. USER_STACK_LIMIT (map'lenmez)
 *   user stack             : USER_STACK_LIMIT .. USER_STACK_TOP (8 MB); ilk 32 KB baştan
 *                            ayrılır, altı dokundukça gelir (vmm_fault_in)
 * Heap/segmentler stack'e asla taşamaz; stack taşması map'siz sayfaya
 * düşerek sessiz bozulma yerine page fault üretir. Her işlemin kendi sayfa
 * dizini olduğundan stack adresi tüm işlemlerde aynıdır. */
#define USER_STACK_LIMIT      (VMM_USER_END - 0x900000u)      /* üstü pencere bölgesiyle çakışmaz (window.h) */
#define USER_HEAP_LIMIT       (USER_STACK_LIMIT - 0x10000u)
#define USER_STACK_TOP        (VMM_USER_END - 0x100000u)
#define USER_STACK_PAGES      8u                       /* baştan ayrılan 32 KB */
#define USER_STACK_BOTTOM     (USER_STACK_TOP - USER_STACK_PAGES * 4096u)

#define TASK_STACK_SIZE   ARCH_STACK_SIZE  /* kernel yığını */
#define TASK_MAX_FDS      1024  /* Maksimum açık dosya sayısı (per-process) == ZX_OPEN_MAX */
#define TASK_FDS_INLINE   16    /* bu kadarı işlemin içindedir; fazlası gerekince ayrılır */
#define TASK_CWD_MAX      256

/* fds[] içindeki özel değerler: konsol (stdin/stdout/stderr) ve boş slot */
#define TASK_FD_FREE        (-1)
#define TASK_FD_CONSOLE_IN  (-10)
#define TASK_FD_CONSOLE_OUT (-11)
#define TASK_FD_CONSOLE_ERR (-12)

/* Görev Durumu (Task State Enum) */
typedef enum {
    TASK_STATE_READY = 0,   /* Çalışmaya hazır */
    TASK_STATE_RUNNING,     /* Şu an CPU'da çalışıyor */
    TASK_STATE_SLEEPING,    /* Uyuyor / Zamanlayıcı bekliyor */
    TASK_STATE_WAITING,     /* Non-blocking sleep queue bekliyor */
    TASK_STATE_BLOCKED,     /* I/O (Soket vs) bekliyor, wakeup gerektirir */
    TASK_STATE_ZOMBIE       /* Sonlandı / Temizlenecek */
} task_state_t;

struct task;

/* Bekleme kuyruğu (wait.h) */
typedef struct {
    struct task *head;
    struct task *tail;
    uint32_t     seq;                    /* kaç kez uyandırıldı: epoll'ün kenar tetiklemesi */
} wait_queue_head_t;

/* İşlem: thread'lerinin ortak malı. Kernel thread'lerinin de birer tane vardır. */
typedef struct process {
    uint32_t            pid;                /* işlem numarası = ilk thread'in numarası */
    struct task        *leader;             /* ilk thread; işlem bitmeden serbest bırakılmaz */
    uint32_t            threads;            /* yaşayan (ZOMBIE olmayan) thread sayısı */
    uint32_t            refs;               /* belleği duran thread sayısı; sıfırda bu yapı da gider */
    int32_t             exit_code;
    uint8_t             exiting;            /* bitiyor: yeni thread açılmaz, sistem çağrısından dönen durur */
    uint8_t             shares;             /* memfd ile başka işlemle bellek paylaşıyor olabilir */

    /* Bellek haritası kilidi (thread.c): değiştiren tek başınadır, dosya okuyup yazanlar birlikte girer */
    struct task        *mm_owner;
    uint32_t            mm_pins, mm_writers;
    wait_queue_head_t   mm_wait;

    int32_t            *fds;                /* fd_cap yer; başta fds0. Okumak için proc_fd() */
    uint32_t            fd_cap;
    int32_t             fds0[TASK_FDS_INLINE];
    uint32_t            cloexec[TASK_MAX_FDS / 32];     /* FD_CLOEXEC: fd başına bir bit */
    zx_handle_table_t   handle_table;       /* ZXAPI nesneleri */
    uintptr_t           heap_start;         /* sbrk */
    uintptr_t           heap_end;
    vm_regions_t        regions;            /* mmap ile ayrılan aralıklar; hepsi heap_end'in üstündedir */
    char                cwd[TASK_CWD_MAX];  /* göreli yollar buna göre çözülür */
    char               *env_block;          /* Başlangıç ortamı: "A=1\0B=2\0\0" (kmalloc) */
    uint32_t            env_size;

    uint32_t            vfork_tid;          /* belleği babasından ödünç: execve'yi ya da çıkışı bekleyen thread; 0: kendi belleği */
    uint8_t             linux_abi;          /* Linux programı: çağrıları linux.c'ye gider, int 0x80 ona kapalıdır */
    uint16_t            linux_umask;        /* Linux programının açtığı dosyalarda kapalı izinler */
    uint32_t            group, session;     /* Linux işlem grubu ve oturumu; 0: kendi numarası (proc_group) */
    struct linux_signals *sig;              /* Linux programının sinyal işleyicileri (signal.c); ötekilerde NULL */
    uint32_t            caps;               /* ZX_CAP_* (bkz. security.h) */
    char                app[64];            /* kimlik: çalıştırılan dosyanın tam yolu */
    char                user[ZX_USER_MAX];  /* oturumun kullanıcısı; başlatandan miras */
    char                client[ZX_USER_MAX];  /* servis kime hizmet ediyor (ZX_SEC_CLIENT); miras kalmaz */
} process_t;

static inline int32_t proc_fd(const process_t *p, uintptr_t fd) { return fd < p->fd_cap ? p->fds[fd] : TASK_FD_FREE; }
static inline int proc_cloexec(const process_t *p, uint32_t fd) { return (p->cloexec[fd / 32] >> (fd % 32)) & 1u; }
static inline uint32_t proc_group(const process_t *p)   { return p->group ? p->group : p->pid; }
static inline uint32_t proc_session(const process_t *p) { return p->session ? p->session : p->pid; }
void proc_set_cloexec(process_t *p, uint32_t fd, int on);
void     proc_close_kfd(const process_t *p, int32_t kfd);      /* işlemin fd'si kapanıyor: kfd'yi ve işlemin kilitlerini bırakır */
void proc_exec_fds(process_t *p);                     /* execve: FD_CLOEXEC olanları kapatır */
int proc_fd_grow(process_t *p, uint32_t need);        /* tabloda en az need yer olsun: 0 | -errno */

/* Thread: zamanlayıcının çalıştırdığı şey */
typedef struct task {
    uint32_t            pid;                /* thread numarası; ilk thread'de işlem numarasıyla aynı */
    uint32_t            parent_pid;         /* ebeveyn işlem; sonradan açılan thread'lerde 1 (reaper toplar) */
    process_t          *proc;
    char                name[TASK_NAME_MAX_LEN];
    task_state_t        state;
    uint32_t            priority;           /* Öncelik Seviyesi (default 1) */
    uint32_t            time_slice;         /* Kalan zaman dilimi (tick sayısı) */
    uintptr_t           sp;                 /* çalışmıyorken kernel yığın göstergesi (arch_switch) */
    page_directory_t   *page_directory;     /* işlemin bütün thread'lerinde aynıdır */
    void               *kernel_stack;       /* koruma alanlı kernel yığınının tabanı */
    uintptr_t           kernel_stack_top;
    uint32_t            wake_tick;          /* Görevin uyanacağı PIT tick zamanı (Non-blocking sleep queue) */
    uint8_t             is_user;            /* Ring 3 programı mı */

    /* Kullanıcı thread'i */
    uintptr_t           tls;                /* FS (64 bit) / GS (32 bit) tabanı */
    uintptr_t           gs;                 /* GS tabanı (Linux programı, arch_prctl) */
    uintptr_t           tid_addr;           /* biterken sıfırlanıp futex ile uyandırılan sözcük; 0: yok */
    uintptr_t           futex_key;          /* beklediği sözcüğün fiziksel adresi */
    uint32_t            futex_bits;

    /* Linux sinyalleri (signal.c): 1. sinyal 0. bittir */
    uint64_t            sig_mask, sig_pending;
    uint64_t            sig_old;            /* sig_suspended: çağrı boyunca değişen maskenin eskisi */
    uint64_t            sig_wait;           /* rt_sigtimedwait'in beklediği küme */
    uintptr_t           sig_alt, sig_alt_size;
    uint8_t             sig_suspended;
    uint8_t             sig_wake;           /* bu beklemeyi sinyal kesebilir */

    /* Öteki çekirdeklere devir (smp.c) */
    uint8_t             cpu;                /* 0: kernel'in çekirdeğinde ya da bekliyor; üstü: o çekirdekte program kodu yürütüyor */
    uint8_t             in_user;            /* program kodundayken kesildi: yığınında yalnızca dönüş çerçevesi var, devredilebilir */
    uint32_t            ready_tick;         /* bu hâlde beklemeye başladığı an */
    uintptr_t           cr2;                /* öteki çekirdekteki sayfa hatasının adresi */

    /* Sistem çağrısı sürerken tutulanlar; thread öldürülürse task_drop_held() bırakır */
    uint8_t             mm_state;           /* MM_* (thread.c) */
    int32_t             lookup_err;         /* son vfs_lookup neden bulamadı (vfs_lookup_error) */
    uint32_t            lookup_mark;        /* çağrının ilk vfs_lookup'ının sırası; 0: bakmadı (vfs_node_held) */
    int32_t             held_fd;            /* kernel fd'si + 1: başka thread kapatsa da çağrı bitene dek durur */
    zx_kernel_object_t *held_obj;
    void               *held_buf;           /* diskten okurken kullanılan tampon: görev o sırada öldürülürse geri verilir */

    /* Kernel thread desteği */
    void               *karg;               /* kthread_create_arg() ile verilen argüman */
    uint8_t             critical;           /* 1: bu görev çökerse sistem durur (panic);
                                               0: yalnızca görev sonlandırılır (oops) */

    /* Çift Yönlü Bağlı Liste (Scheduler) */
    struct task        *next;               /* Dairesel bağlı liste için sonraki görev */
    struct task        *prev;               /* Dairesel bağlı liste için önceki görev */

    struct task        *wait_next;          /* bekleme kuyruğundaki sıradaki görev */
    void               *wait_q;             /* Beklediği wait_queue_head_t (yoksa NULL): görev
                                               öldürülürse kuyrukta sarkan işaretçi kalmasın */
    uint8_t             woken;              /* yeni uyandırıldı: sıradaki seçimde öne alınır */
    uint8_t             wait_child;         /* task_wait() içinde: biten çocuk uyandırır */
    uint8_t             oops_count;         /* bu görevde kaç kernel hatası yakalandı */
    uint8_t             fpu_used;           /* fpu[] geçerli mi */
    uint8_t             fpu[ARCH_FPU_SIZE]; /* x87/SSE durumu, yalnızca kullananlarda */
    void              **recover;            /* kritik görevin hatadan sonra döneceği nokta
                                               (__builtin_setjmp) */
} task_t;

/* Listede bir işlemi temsil eden tek kayıt mı ve işlem yaşıyor mu? */
static inline int task_is_process(const task_t *t) {
    return t->is_user && t == t->proc->leader && t->proc->threads > 0;
}

/* Public API Bildirimleri */
void     task_init(void);
task_t*  kthread_create(void (*entry_point)(void), const char *name);
/* Argümanlı kernel thread: giriş fonksiyonu task_get_current()->karg ile okur.
 * Giriş fonksiyonu geri dönerse thread temizce sonlanır (task_exit(0)).
 * Tüm kernel thread'lerinin ebeveyni init'tir (PID 1); zombileri init toplar. */
task_t*  kthread_create_arg(void (*entry_point)(void), const char *name, void *arg);

/* ── Aşama 1: argüman paketi + işlem oluşturma ─────────────────────────────
 * argv/envp dizeleri kernel belleğine tek bir pakette kopyalanır; böylece
 * kaynak adres alanı (execve'de) yok edilse bile güvenle kullanılabilir. */
typedef struct {
    int      argc;
    int      envc;
    char   **argv;     /* argc+1 eleman, paket içine işaret eder */
    char   **envp;     /* envc+1 eleman */
    char    *buf;      /* tek kmalloc bloğu (işaretçi dizileri + dizeler) */
} task_args_t;

/* user_src=1 ise işaretçiler ve dizeler çağıran Ring 3 adres alanından okunur
 * ve doğrulanır. envp == NULL: ebeveynin ortamı (kernel ise sistem ortamı). */
int      task_args_pack(task_args_t *out, const char *const *argv, const char *const *envp, int user_src);
void     task_args_free(task_args_t *a);

/* Belleğe yüklenmiş program (elf.c) */
typedef struct {
    page_directory_t *pdir;
    uintptr_t entry, brk;                   /* brk: heap başı */
    uintptr_t start, base;                  /* ilk çalışan komut; dinamik Linux programında yükleyicinin (ld.so) girişi ve tabanı */
    uintptr_t phdr;                         /* Linux: program başlıklarının adresi ve sayısı */
    uint32_t  phnum;
    uint8_t   linux_abi;
} program_t;

/* Programın sayfa dizinine user stack'in ilk 32 KB'ını map'ler ve argc/argv/envp yerleşimini yazar. */
int      task_build_user_stack(const program_t *img, const task_args_t *args, const char *path, uintptr_t *out_esp);

/* Tam oluşturma: stack + PCB + ebeveynden fd/cwd/ortam mirası. pid | -errno.
 * Hata olursa img->pdir çağıranda kalır. */
int      user_process_create(const program_t *img, const char *path, const task_args_t *args);

/* Ortam bloğunu (env_block) args->envp'den doldurur. */
int      task_set_env(task_t *t, const task_args_t *args);

task_t*  task_get_current(void);
void     task_set_current(task_t *t);
void     task_exit(int32_t exit_code);       /* çağıranın işlemini bütün thread'leriyle bitirir */
void     task_exit_thread(void);            /* yalnızca çağıran thread; sonuncuysa işlem 0 koduyla biter */
void     task_kill_siblings(page_directory_t *pdir);   /* execve: çağıran tek thread kalır, işlemin dizini pdir olur */
void     task_exit_raw(void);               /* temizlik de hata verdiyse: hiçbir şeye dokunmadan bitir */
void     task_make_ready(task_t *t);        /* uyuyan görevi hazır yapar ve öne alır (IRQ'da güvenli) */
uint32_t task_oldest_lookup(void);           /* süren çağrıların en eski lookup_mark'ı; 0: yok */
uint32_t task_count_user(const char *user, int threads);   /* kullanıcının işlem ya da thread sayısı */
extern uint32_t g_user_procs_max;                    /* SEC_USER_PROCS; test küçültür */
void     task_kill(int32_t pid);
void     syscall_freeze(int on);     /* 1: çağıran dışındaki programlar sonraki sistem çağrısında bekler (kapanış) */
/* Kullanıcı programını sonlandırır. by: isteyen görev, NULL ise yetki sorulmaz. 0 | -errno */
int      task_kill_user(uint32_t pid, const task_t *by);
void     task_sleep_ms(uint32_t ms);
int      task_sleep_signal(uint32_t ms);     /* Linux sinyali keser: -ZX_EINTR, yoksa 0 */
void     task_block(void);
void     task_unblock(task_t *task);
int32_t  task_waitpid(int32_t pid);
/* pid (-1: herhangi) çocuğunu bekler; çocuk yoksa -1, Linux sinyali keserse -ZX_EINTR; toplanan pid'i döndürür, çıkış kodu *status'a.
 * nohang: bitmiş çocuk yoksa beklemeden 0 döner. */
int32_t  task_wait(int32_t pid, int32_t *status, int nohang);

/* ── Thread'ler (thread.c, task.c) ── */
int      user_thread_create(const struct zx_thread *a);              /* thread numarası | -errno */
#if ARCH_LINUX
/* Linux'un clone bayrakları; task_clone() yalnızca bunlara bakar */
#define CLONE_VM             0x00000100u     /* bellek ortak */
#define CLONE_VFORK          0x00004000u     /* babası execve'ye ya da çıkışa dek bekler */
#define CLONE_THREAD         0x00010000u     /* aynı işlemde yeni thread */
#define CLONE_SETTLS         0x00080000u
#define CLONE_PARENT_SETTID  0x00100000u
#define CLONE_CHILD_CLEARTID 0x00200000u
#define CLONE_CHILD_SETTID   0x01000000u
typedef struct { uint32_t flags; uintptr_t sp, child_tid, tls; } task_clone_t;      /* sp 0: babasınınki. Adresler sınanmış olmalı */
int      task_clone(const registers_t *regs, const task_clone_t *c);  /* çağıranın kopyası: numarası | -errno */
void     task_vfork_wait(uint32_t pid);
#endif
void     task_vfork_done(process_t *p);      /* ödünç bellek bırakıldı: babası sürer (kesmeler kapalı) */
int      futex_op(const struct zx_futex *f);
int      futex_wake(uintptr_t addr, uint32_t count, uint32_t bits);  /* uyananlar | -errno */
/* Çağıranın işleminin bellek haritası. Sırayla: değiştirmeden önce lock; program belleğine kesmeler
 * açıkken dokunacaklar pin. İkisi de drop ile bırakılır. */
void     mm_lock(void);
void     mm_pin(void);
void     mm_drop(task_t *t);
void     task_drop_held(task_t *t);         /* kesmeler kapalı: bu çağrının tuttuğu her şey */

/* Task listesini dolaşmak için (read-only) */
task_t *task_get_list_head(void);

#endif /* TASK_H */
