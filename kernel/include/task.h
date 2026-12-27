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
#include "vmm.h"
#include "object.h"
#include "zerux/abi.h"

#define TASK_NAME_MAX_LEN 32
/* Ring 3 sanal adres yerleşimi:
 *   ELF segmentleri + heap : VMM_USER_BASE (0x50000000) .. USER_HEAP_LIMIT
 *   koruma (guard) boşluğu : USER_HEAP_LIMIT .. USER_STACK_BOTTOM (map'lenmez)
 *   user stack             : USER_STACK_BOTTOM .. USER_STACK_TOP (32 KB)
 * Heap/segmentler stack'e asla taşamaz; stack taşması map'siz sayfaya
 * düşerek sessiz bozulma yerine page fault üretir. Her işlemin kendi sayfa
 * dizini olduğundan stack adresi tüm işlemlerde aynıdır. */
#define USER_STACK_VIRT_BASE  0x7FE00000u
#define USER_HEAP_LIMIT       (USER_STACK_VIRT_BASE - 0x10000u)
#define USER_STACK_TOP        0x7FF00000u
#define USER_STACK_PAGES      8u                       /* 32 KB */
#define USER_STACK_BOTTOM     (USER_STACK_TOP - USER_STACK_PAGES * 4096u)

#define TASK_STACK_SIZE   16384  /* Her task için 16 KB kernel yığını */
#define TASK_MAX_FDS      16    /* Maksimum açık dosya sayısı (per-process) == ZX_OPEN_MAX */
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

/* Context Switch sırasında stack'e kaydedilen 40-Baytlık CPU Register çerçevesi */
typedef struct {
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t esp;
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;
    uint32_t eflags;
    uint32_t eip;
} __attribute__((packed)) task_context_t;

/* Process Control Block (PCB / task_t Yapısı) */
typedef struct task {
    uint32_t            pid;                /* Benzersiz Görev Kimliği (Process ID) */
    uint32_t            parent_pid;         /* Ebeveyn Sürecin PID'si (PID 0 veya 1 = Init/Kernel) */
    char                name[TASK_NAME_MAX_LEN]; /* Görev İsmi (örn. "Task A") */
    task_state_t        state;              /* READY, RUNNING, SLEEPING, ZOMBIE */
    uint32_t            priority;           /* Öncelik Seviyesi (default 1) */
    uint32_t            time_slice;         /* Kalan zaman dilimi (tick sayısı) */
    uint32_t            esp;                /* Görevin kaydedilmiş ESP stack pointer'ı */
    uint32_t            ebp;                /* Görevin EBP pointer'ı */
    uint32_t            eip;                /* Görevin başlangıç/devam adresi */
    uint32_t            eflags;             /* EFLAGS register'ı (0x202 = Interrupts Enabled) */
    page_directory_t   *page_directory;     /* Görevin Sanal Bellek Dizini (Paging CR3) */
    void               *kernel_stack;       /* koruma alanlı 16 KB kernel yığınının tabanı */
    uint32_t            kernel_stack_top;   /* Çekirdek stack tepesi (tepe noktası) */
    uint32_t            wake_tick;          /* Görevin uyanacağı PIT tick zamanı (Non-blocking sleep queue) */
    int32_t             exit_code;          /* sys_exit() ile dönen çıkış kodu */
    int32_t             fds[TASK_MAX_FDS];  /* Dosya Tanımlayıcıları (File Descriptors) */
    
    /* ZXAPI Handle Table (Phase 0) */
    zx_handle_table_t   handle_table;

    /* User Heap (sbrk) Pointers */
    uint32_t            heap_start;
    uint32_t            heap_end;

    /* Aşama 1 — POSIX işlem durumu */
    uint8_t             is_user;            /* Ring 3 işlemi mi (fd/cwd mirası için) */
    char                cwd[TASK_CWD_MAX];  /* Çalışma dizini (göreli yollar buna göre çözülür) */
    char               *env_block;          /* Başlangıç ortamı: "A=1\0B=2\0\0" (kmalloc) */
    uint32_t            env_size;           /* env_block bayt sayısı */

    /* Kernel thread desteği (DİKKAT: yeni alanlar yalnızca SONA eklenir —
     * switch_asm.asm 'esp' alanının ofsetini (52) sabit kullanır). */
    void               *karg;               /* kthread_create_arg() ile verilen argüman */
    uint8_t             critical;           /* 1: bu görev çökerse sistem durur (panic);
                                               0: yalnızca görev sonlandırılır (oops) */

    /* Çift Yönlü Bağlı Liste (Scheduler) */
    struct task        *next;               /* Dairesel bağlı liste için sonraki görev */
    struct task        *prev;               /* Dairesel bağlı liste için önceki görev */

    struct task        *wait_next;          /* bekleme kuyruğundaki sıradaki görev */
    uint8_t             woken;              /* yeni uyandırıldı: sıradaki seçimde öne alınır */
    uint8_t             wait_child;         /* task_wait() içinde: biten çocuk uyandırır */
    uint8_t             oops_count;         /* bu görevde kaç kernel hatası yakalandı */
    uint8_t             fpu_used;           /* fpu[] geçerli mi */
    uint8_t             fpu[108];           /* x87 durumu (fnsave), yalnızca kullananlarda */
    void              **recover;            /* kritik görevin hatadan sonra döneceği nokta
                                               (__builtin_setjmp) */

    void               *wait_q;             /* Beklediği wait_queue_head_t (yoksa NULL): görev
                                               öldürülürse kuyrukta sarkan işaretçi kalmasın */

    uint32_t            caps;               /* ZX_CAP_* (kullanıcı işlemi; bkz. security.h) */
    char                app[64];            /* kimlik: çalıştırılan dosyanın tam yolu */
    char                user[ZX_USER_MAX];  /* oturumun kullanıcısı; başlatandan miras */
    char                client[ZX_USER_MAX];  /* servis kime hizmet ediyor (ZX_SEC_CLIENT); miras kalmaz */
} task_t;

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

/* Verilen sayfa dizinine 32 KB user stack map'ler ve argc/argv/envp yerleşimini yazar. */
int      task_build_user_stack(page_directory_t *pdir, const task_args_t *args, uint32_t *out_esp);

/* Tam oluşturma: stack + PCB + ebeveynden fd/cwd/ortam mirası. brk: heap başı. pid | -errno.
 * Hata olursa pdir çağıranda kalır. */
int      user_process_create(uint32_t entry, uint32_t brk, const char *path, page_directory_t *pdir,
                             const task_args_t *args);

/* Ortam bloğunu (env_block) args->envp'den doldurur. */
int      task_set_env(task_t *t, const task_args_t *args);

/* Tüm açık fd'leri kapatır (çıkışta ve execve'de değil — yalnızca çıkışta). */
void     task_close_all_fds(task_t *t);
task_t*  task_get_current(void);
void     task_set_current(task_t *t);
void     task_exit(int32_t exit_code);
void     task_exit_raw(void);               /* temizlik de hata verdiyse: hiçbir şeye dokunmadan bitir */
void     task_make_ready(task_t *t);        /* uyuyan görevi hazır yapar ve öne alır (IRQ'da güvenli) */
void     task_kill(int32_t pid);
/* Kullanıcı programını sonlandırır. by: isteyen görev, NULL ise yetki sorulmaz. 0 | -errno */
int      task_kill_user(uint32_t pid, const task_t *by);
void     task_sleep_ms(uint32_t ms);
void     task_block(void);
void     task_unblock(task_t *task);
int32_t  task_waitpid(int32_t pid);
/* pid (-1: herhangi) çocuğunu bekler; toplanan pid'i döndürür, çıkış kodu *status'a.
 * nohang: bitmiş çocuk yoksa beklemeden 0 döner. */
int32_t  task_wait(int32_t pid, int32_t *status, int nohang);

/* Adım 3.1 Doğrulama Testi */

/* Task listesini dolaşmak için (read-only) */
task_t *task_get_list_head(void);

#endif /* TASK_H */
