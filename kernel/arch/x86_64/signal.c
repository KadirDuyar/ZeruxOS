/* =============================================================================
 * ZeruX OS — Linux programlarının sinyalleri (x86_64)
 * File: kernel/arch/x86_64/signal.c
 * =============================================================================
 * Yalnızca Linux programları içindir; ZeruX programlarının sinyali yoktur.
 *
 *  - Gönderen yalnızca bekleyenler kümesine yazar ve uyuyanı uyandırır. Sinyali thread'in
 *    kendisi, programa dönerken işler (linux_signal_return): çağrı, kesme ya da hata sonunda.
 *  - İşleyicinin çerçevesi programın yığınına Linux düzeninde yazılır; rt_sigreturn onu geri
 *    okur. Okunanların hepsi programın elindedir: yetki taşıyan alanlar yok sayılır.
 *  - Durdurma sinyalleri (SIGSTOP, SIGTSTP...) yok: kill() EINVAL döner.
 * =============================================================================
 */
#include "linux.h"
#include "cpu.h"
#include "fpu.h"
#include "kheap.h"
#include "klog.h"
#include "smp.h"
#include "syscall.h"
#include "task.h"
#include "timer.h"
#include "zerux/abi.h"

#define BIT(s)        (1ull << ((s) - 1))
#define SIGS          64
#define UNBLOCKABLE   (BIT(9) | BIT(19))                          /* KILL, STOP */
#define STOPS         (BIT(19) | BIT(20) | BIT(21) | BIT(22))     /* STOP, TSTP, TTIN, TTOU */
#define QUIET         (STOPS | BIT(17) | BIT(18) | BIT(23) | BIT(28))   /* işleyicisi yoksa yok sayılan: CHLD, CONT, URG, WINCH */

#define DEFAULT       0u
#define IGNORE        1u
#define NO_CHILD_WAIT 0x2u
#define ON_ALT_STACK  0x08000000u
#define RESTART       0x10000000u
#define NO_DEFER      0x40000000u
#define RESET_HAND    0x80000000u
#define RESTORER      0x04000000u

typedef struct { uint64_t handler, flags, restorer, mask; } action_t;                  /* struct kernel_sigaction */
typedef struct { int32_t code; uint32_t pid; int32_t status; uint64_t addr; } info_t;

struct linux_signals {
    uint64_t pending;                                             /* işleme gönderilenler; thread'inkiler task_t'de */
    action_t act[SIGS + 1];
    info_t   info[SIGS + 1];                                      /* sinyal başına tek kayıt */
    uint64_t alarm_at, alarm_every;                               /* setitimer: SIGALRM'ın anı (ns; 0: kurulu değil) ve aralığı */
};
static uint64_t g_next_alarm = ~0ull;                             /* en yakın alarm: çoğu vuruşta liste gezilmez */

/* ── Programın yığınındaki çerçeve (Linux: struct rt_sigframe) ──────────── */
typedef struct {
    uint64_t pretcode;
    struct {
        uint64_t flags, link, alt_sp;
        uint32_t alt_flags, pad;
        uint64_t alt_size;
        uint64_t r8, r9, r10, r11, r12, r13, r14, r15, rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, rflags;
        uint16_t cs, gs, fs, ss;
        uint64_t err, trap, old_mask, cr2, fpu, reserved[8];
        uint64_t mask;
    } uc;
    union { uint8_t raw[128]; struct { int32_t signo, error, code, pad; uint64_t a, b; } s; } info;
} frame_t;
_Static_assert(sizeof(frame_t) == 440 && __builtin_offsetof(frame_t, info) == 312, "rt_sigframe");

static task_t *self(void) { return task_get_current(); }

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int put(uintptr_t to, const void *from, uint32_t n) {
    if (!syscall_user_ok(to, n, 1)) return -ZX_EFAULT;
    for (uint32_t i = 0; i < n; i++) ((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
    return 0;
}

static int get(void *to, uintptr_t from, uint32_t n) {
    if (!syscall_user_ok(from, n, 0)) return -ZX_EFAULT;
    for (uint32_t i = 0; i < n; i++) ((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
    return 0;
}

/* ── Ömür ───────────────────────────────────────────────────────────────── */

int linux_signals_new(process_t *p, const process_t *from) {
    p->sig = kzalloc(sizeof(*p->sig));
    if (!p->sig) return -ZX_ENOMEM;
    for (int i = 1; from && i <= SIGS; i++) p->sig->act[i] = from->sig->act[i];
    return 0;
}

/* execve: işleyicilerin adresi eski görüntüdeydi; yok sayılanlar ve maske kalır */
void linux_signals_exec(task_t *t) {
    for (int i = 1; i <= SIGS; i++) {
        uint64_t h = t->proc->sig->act[i].handler;
        t->proc->sig->act[i] = (action_t){ .handler = h == IGNORE ? IGNORE : DEFAULT };
    }
    t->sig_alt = t->sig_alt_size = 0;
    t->sig_suspended = 0;
}

/* ── Gönderme ───────────────────────────────────────────────────────────── */

static int ignored(const action_t *a, int sig) { return a->handler == IGNORE || (a->handler == DEFAULT && (QUIET & BIT(sig))); }

static uint64_t ready(const task_t *t) { return (t->sig_pending | t->proc->sig->pending) & ~t->sig_mask; }

int linux_signal_pending(const task_t *t) {
    return t->proc->sig && (ready(t) || ((t->sig_pending | t->proc->sig->pending) & t->sig_wait));
}

/* Uyandırılabilir bir beklemedeyse ya da başka çekirdekteyse hemen görsün */
static void kick(task_t *t) {
    smp_recall(t);
    if (t->sig_wake && (t->state == TASK_STATE_WAITING || t->state == TASK_STATE_BLOCKED)) task_make_ready(t);
}

/* to: yalnızca bu thread'e; NULL: işlemin sinyali kapatmamış bir thread'ine (kesmeler kapalı) */
static void post(process_t *p, task_t *to, int sig, info_t info) {
    struct linux_signals *s = p->sig;
    task_t *head = task_get_list_head(), *t = head, *open = NULL;
    if (to) { if (!(to->sig_mask & BIT(sig)) || (to->sig_wait & BIT(sig))) open = to; }
    else do {
        if (t->proc == p && t->state != TASK_STATE_ZOMBIE && (!(t->sig_mask & BIT(sig)) || (t->sig_wait & BIT(sig))) && (!open || t == p->leader)) open = t;
        t = t->next;
    } while (t != head);
    if (open && ignored(&s->act[sig], sig) && !(open->sig_wait & BIT(sig))) return;
    if (to) to->sig_pending |= BIT(sig); else s->pending |= BIT(sig);
    s->info[sig] = info;
    if (open) kick(open);
}

void linux_signal_child(task_t *leader) {
    task_t *head = task_get_list_head(), *t = head;
    do {
        process_t *p = t->proc;
        if (p->pid == leader->parent_pid && p->sig && p->linux_abi && !p->exiting && t->state != TASK_STATE_ZOMBIE) {
            int32_t code = leader->proc->exit_code;
            post(p, NULL, 17, (info_t){ .code = code < 0 ? 2 : 1, .pid = leader->pid, .status = code < 0 ? -code : code & 0xFF });
            if (p->sig->act[17].handler == IGNORE || (p->sig->act[17].flags & NO_CHILD_WAIT)) leader->parent_pid = 1;      /* beklenmeyecek: reaper toplar */
            return;
        }
        t = t->next;
    } while (t != head);
}

/* Zamanlayıcı kesmesinden: çözünürlük bir vuruştur (10 ms) */
void linux_signal_tick(void) {
    uint64_t now = timer_get_ns();
    if (now < g_next_alarm) return;
    g_next_alarm = ~0ull;
    task_t *head = task_get_list_head(), *t = head;
    do {
        struct linux_signals *s = t->proc->sig;
        if (s && t == t->proc->leader && s->alarm_at && !t->proc->exiting && t->proc->threads) {
            if (s->alarm_at <= now) {
                s->alarm_at = s->alarm_every ? now + s->alarm_every : 0;
                post(t->proc, NULL, 14, (info_t){ .code = 0x80 });            /* SIGALRM, SI_KERNEL */
            }
            if (s->alarm_at && s->alarm_at < g_next_alarm) g_next_alarm = s->alarm_at;
        }
        t = t->next;
    } while (t != head);
}

/* ITIMER_REAL. İşlemci süresini ölçen ikisi (VIRTUAL, PROF) yok */
static intptr_t interval_timer(uintptr_t which, uintptr_t set, uintptr_t old) {
    struct linux_signals *s = self()->proc->sig;
    int64_t v[4];                                                 /* aralık ve kalan: saniye, mikrosaniye */
    uint64_t now = timer_get_ns(), left = !s->alarm_at ? 0 : s->alarm_at > now ? s->alarm_at - now : 1000;
    if (which) return -ZX_EINVAL;
    if (set && get(v, set, sizeof(v)) < 0) return -ZX_EFAULT;
    for (int i = 0; set && i < 4; i++) if (v[i] < 0 || v[i] >= (i & 1 ? 1000000 : 0x7FFFFFFF)) return -ZX_EINVAL;
    int64_t was[4] = { (int64_t)(s->alarm_every / 1000000000u), (int64_t)(s->alarm_every % 1000000000u / 1000), (int64_t)(left / 1000000000u), (int64_t)(left % 1000000000u / 1000) };
    if (old && put(old, was, sizeof(was)) < 0) return -ZX_EFAULT;
    if (!set) return 0;
    uint64_t first = (uint64_t)v[2] * 1000000000u + (uint64_t)v[3] * 1000;
    s->alarm_every = (uint64_t)v[0] * 1000000000u + (uint64_t)v[1] * 1000;
    s->alarm_at = first ? now + first : 0;
    if (first && s->alarm_at < g_next_alarm) g_next_alarm = s->alarm_at;
    return 0;
}

static intptr_t alarm_seconds(uint32_t seconds) {
    struct linux_signals *s = self()->proc->sig;
    uint64_t now = timer_get_ns(), left = s->alarm_at > now ? s->alarm_at - now : 0;
    s->alarm_every = 0;
    s->alarm_at = seconds ? now + (uint64_t)seconds * 1000000000u : 0;
    if (seconds && s->alarm_at < g_next_alarm) g_next_alarm = s->alarm_at;
    return (intptr_t)((left + 999999999u) / 1000000000u);
}

void linux_signal_pipe(void) { post(self()->proc, self(), 13, (info_t){ .pid = self()->proc->pid }); }

/* kill (tid 0), tgkill ve tkill (pid 0: fark etmez). Yalnızca aynı kullanıcının Linux programları görünür */
static intptr_t send(uint32_t pid, uint32_t tid, uintptr_t sig) {
    if (sig > SIGS || (sig && (STOPS & BIT(sig)))) return -ZX_EINVAL;
    task_t *me = self(), *head = task_get_list_head(), *t = head;
    do {
        if (t->pid == (tid ? tid : pid) && (!pid || t->proc->pid == pid)) break;
        t = t->next;
    } while (t != head);
    if (t->pid != (tid ? tid : pid) || (pid && t->proc->pid != pid) || !t->proc->linux_abi || !t->proc->sig) return -ZX_ESRCH;
    if (tid && t->state == TASK_STATE_ZOMBIE) return -ZX_ESRCH;
    if (!same(t->proc->user, me->proc->user)) return -ZX_EPERM;
    if (!sig || t->proc->threads == 0) return 0;
    if (sig == 9) { task_kill((int32_t)t->proc->pid); return 0; }
    post(t->proc, tid ? t : NULL, (int)sig, (info_t){ .code = tid ? -6 : 0, .pid = me->proc->pid });       /* SI_TKILL, SI_USER */
    return 0;
}

/* ── İşlem grupları ve oturumlar ────────────────────────────────────────── */

static process_t *linux_process(uint32_t pid) {
    task_t *head = task_get_list_head(), *t = head;
    do {
        if (t->proc->pid == pid && t == t->proc->leader) return t->proc->linux_abi && t->proc->sig ? t->proc : NULL;
        t = t->next;
    } while (t != head);
    return NULL;
}

/* kill(0) ve kill(-grup): gönderen de gruptaysa en son o alır */
static intptr_t send_group(uint32_t group, uintptr_t sig) {
    process_t *me = self()->proc;
    uint32_t after = 0, found = 0;
    intptr_t r = -ZX_ESRCH;
    for (;;) {                                                    /* numara sırasıyla: gönderirken liste değişebilir */
        task_t *head = task_get_list_head(), *t = head;
        uint32_t next = 0;
        do {
            const process_t *p = t->proc;
            if (t == p->leader && p != me && p->linux_abi && p->sig && p->threads && proc_group(p) == group && p->pid > after && (!next || p->pid < next)) next = p->pid;
            t = t->next;
        } while (t != head);
        if (!next) break;
        after = next;
        intptr_t one = send(next, 0, sig);
        if (one == 0) found = 1; else r = one;
    }
    if (proc_group(me) == group) return send(me->pid, 0, sig);
    return found ? 0 : r;
}

static intptr_t set_group(uint32_t pid, uint32_t group) {
    process_t *me = self()->proc, *p = pid ? linux_process(pid) : me;
    if ((int32_t)group < 0) return -ZX_EINVAL;
    if (!p || (p != me && p->leader->parent_pid != me->pid)) return -ZX_ESRCH;
    if (!group) group = p->pid;
    if (proc_session(p) == p->pid || proc_session(p) != proc_session(me)) return -ZX_EPERM;
    if (group != p->pid) {                                        /* ancak aynı oturumda var olan bir gruba girilir */
        task_t *head = task_get_list_head(), *t = head;
        while (!(t->proc->linux_abi && proc_group(t->proc) == group && proc_session(t->proc) == proc_session(me)))
            if ((t = t->next) == head) return -ZX_EPERM;
    }
    p->group = group;
    return 0;
}

static intptr_t new_session(void) {
    process_t *me = self()->proc;
    if (proc_group(me) == me->pid) return -ZX_EPERM;
    me->group = me->session = me->pid;
    return (intptr_t)me->pid;
}

/* ── Teslim ─────────────────────────────────────────────────────────────── */

static void __attribute__((noreturn)) die(int sig) {
    task_exit(-sig);
    __builtin_unreachable();
}

/* fault: programın kendi hatası; cr2 yalnızca sayfa hatasında dolu */
static void build(registers_t *r, int sig, const info_t *info, int fault, uint64_t cr2) {
    task_t *t = self();
    action_t *a = &t->proc->sig->act[sig];
    uint64_t sp = r->rsp - 128, fpu = 0;                          /* yığının altındaki 128 bayt derleyicinindir */
    int on_alt = t->sig_alt_size && r->rsp - t->sig_alt - 1 < t->sig_alt_size;
    if ((a->flags & ON_ALT_STACK) && t->sig_alt_size && !on_alt) sp = t->sig_alt + t->sig_alt_size;

    fpu_take_out(t);
    if (t->fpu_used) {
        fpu = sp = (sp - 512) & ~63ull;
        for (int i = 464; i < 512; i++) arch_fpu_area(t->fpu)[i] = 0;       /* yazılıma ayrılmış: "yalnızca fxsave" */
        if (put(fpu, arch_fpu_area(t->fpu), 512) < 0) die(11);
    }
    frame_t f = { .pretcode = a->restorer };
    f.uc.flags = 6;                                               /* SS alanı geçerli */
    f.uc.alt_sp = t->sig_alt; f.uc.alt_size = t->sig_alt_size; f.uc.alt_flags = t->sig_alt_size ? (uint32_t)on_alt : 2;
    f.uc.r8 = r->r8; f.uc.r9 = r->r9; f.uc.r10 = r->r10; f.uc.r11 = r->r11; f.uc.r12 = r->r12; f.uc.r13 = r->r13; f.uc.r14 = r->r14; f.uc.r15 = r->r15;
    f.uc.rdi = r->rdi; f.uc.rsi = r->rsi; f.uc.rbp = r->rbp; f.uc.rbx = r->rbx; f.uc.rdx = r->rdx; f.uc.rax = r->rax; f.uc.rcx = r->rcx;
    f.uc.rsp = r->rsp; f.uc.rip = r->rip; f.uc.rflags = r->rflags; f.uc.cs = (uint16_t)r->cs; f.uc.ss = (uint16_t)r->ss;
    f.uc.err = fault ? r->err_code : 0; f.uc.trap = fault ? r->int_no : 0; f.uc.cr2 = cr2; f.uc.fpu = fpu;
    f.uc.mask = f.uc.old_mask = t->sig_suspended ? t->sig_old : t->sig_mask;
    f.info.s.signo = sig; f.info.s.code = info->code;
    if (fault) f.info.s.a = info->addr;
    else { f.info.s.a = info->pid | (uint64_t)LINUX_UID << 32; f.info.s.b = (uint32_t)info->status; }

    uint64_t at = ((sp - sizeof(f)) & ~15ull) - 8;                /* işlev girişindeki hizalama */
    if (!(a->flags & RESTORER) || a->handler >> 47 || put(at, &f, sizeof(f)) < 0) die(11);
    r->rdi = (uint64_t)sig;
    r->rsi = at + __builtin_offsetof(frame_t, info);
    r->rdx = at + __builtin_offsetof(frame_t, uc);
    r->rax = 0;
    r->rsp = at;
    r->rip = a->handler;
    r->rflags = 0x202;
    fpu_reset(t);

    t->sig_suspended = 0;
    t->sig_mask = (t->sig_mask | a->mask | (a->flags & NO_DEFER ? 0 : BIT(sig))) & ~UNBLOCKABLE;
    if (a->flags & RESET_HAND) a->handler = DEFAULT;
}

/* Sinyal yüzünden yarım kalınca SA_RESTART ile yeniden başlayan çağrılar. Süreli bekleyenler başlamaz */
static int restarts(uint64_t call, const registers_t *r) {
    switch (call) {
        case 0: case 1: case 17: case 18: case 19: case 20: case 43: case 44: case 45: case 46: case 47: case 61: case 288: return 1;
        case 202: return r->r10 == 0;
        default:  return 0;
    }
}

/* call: biten çağrının numarası (LINUX_NO_CALL: çağrıdan dönülmüyor). Kesmeler kapalıdır */
void linux_signal_return(registers_t *r, uint64_t call) {
    task_t *t = self();
    if (!t || !t->proc->sig || !regs_from_user(r)) return;
    if (t->proc->exiting) task_exit(-1);
    int again = call != LINUX_NO_CALL && (int64_t)r->rax == -ZX_EINTR && restarts(call, r);
    for (uint64_t set; (set = ready(t)) != 0; ) {
        int sig = __builtin_ctzll(set) + 1;
        uint64_t *from = t->sig_pending & BIT(sig) ? &t->sig_pending : &t->proc->sig->pending;
        *from &= ~BIT(sig);
        const action_t *a = &t->proc->sig->act[sig];
        if (ignored(a, sig)) continue;
        if (a->handler == DEFAULT) die(sig);
        if (again && (a->flags & RESTART)) { r->rax = call; r->rip -= 2; }
        again = 0;
        build(r, sig, &t->proc->sig->info[sig], 0, 0);
    }
    if (again) { r->rax = call; r->rip -= 2; }                    /* uyandıran sinyali başka bir thread aldı */
    if (t->sig_suspended) { t->sig_mask = t->sig_old; t->sig_suspended = 0; }
}

/* Programın kendi hatası: işleyicisi varsa ve kapalı değilse oraya gider. 1: program sürüyor */
int linux_signal_fault(registers_t *r, uintptr_t addr) {
    task_t *t = self();
    int sig = linux_fault_signal(r->int_no);
    if (!t->proc->sig || t->proc->exiting || t->proc->sig->act[sig].handler <= IGNORE || (t->sig_mask & BIT(sig))) return 0;
    info_t i = { .code = 1, .addr = r->rip };                     /* FPE_INTDIV, TRAP_BRKPT */
    uint64_t cr2 = 0;
    if (r->int_no == 14) {
        uint32_t page = 0;                                        /* kernel'in adresleri programa göre haritasızdır */
        if (addr >= VMM_USER_BASE) vmm_page(t->page_directory, addr, &page);
        i.code = page ? 2 : 1;                                    /* SEGV_ACCERR, SEGV_MAPERR */
        i.addr = cr2 = addr;
    }
    else if (sig == 11)  { i.code = 0x80; i.addr = 0; }           /* SI_KERNEL */
    else if (sig == 7)   { i.code = 2; i.addr = addr; }           /* BUS_ADRERR */
    else if (sig == 4)   i.code = 2;                              /* ILL_ILLOPN */
    build(r, sig, &i, 1, cr2);
    return 1;
}

static intptr_t sig_return(registers_t *r) {
    task_t *t = self();
    frame_t f;
    uint8_t fx[512];
    /* pretcode'u ret almıştır */
    if (get(&f.uc, r->rsp, sizeof(f.uc)) < 0 || f.uc.rip >> 47 || f.uc.rsp >> 47 || (f.uc.fpu && get(fx, f.uc.fpu, 512) < 0)) die(11);
    r->r8 = f.uc.r8; r->r9 = f.uc.r9; r->r10 = f.uc.r10; r->r11 = f.uc.r11; r->r12 = f.uc.r12; r->r13 = f.uc.r13; r->r14 = f.uc.r14; r->r15 = f.uc.r15;
    r->rdi = f.uc.rdi; r->rsi = f.uc.rsi; r->rbp = f.uc.rbp; r->rbx = f.uc.rbx; r->rdx = f.uc.rdx; r->rax = f.uc.rax; r->rcx = f.uc.rcx;
    r->rsp = f.uc.rsp; r->rip = f.uc.rip;
    r->rflags = (f.uc.rflags & 0xCD5u) | 0x202;                   /* CF, PF, AF, ZF, SF, DF, OF */
    t->sig_mask = f.uc.mask & ~UNBLOCKABLE;
    fpu_reset(t);
    if (f.uc.fpu) {
        fx[26] = fx[27] = 0;                              /* MXCSR'ın ayrılmış bitleri kernel'de hata verdirirdi */
        for (int i = 0; i < 512; i++) arch_fpu_area(t->fpu)[i] = fx[i];
        t->fpu_used = 1;
    }
    return 0;
}

/* ── Çağrılar ───────────────────────────────────────────────────────────── */

static intptr_t set_action(uintptr_t sig, uintptr_t set, uintptr_t old, uintptr_t size) {
    struct linux_signals *s = self()->proc->sig;
    action_t a;
    if (size != 8 || !sig || sig > SIGS || (set && (UNBLOCKABLE & BIT(sig)))) return -ZX_EINVAL;
    if (set && get(&a, set, sizeof(a)) < 0) return -ZX_EFAULT;
    action_t was = s->act[sig];
    if (old && put(old, &was, sizeof(was)) < 0) return -ZX_EFAULT;
    if (!set) return 0;
    a.mask &= ~UNBLOCKABLE;
    s->act[sig] = a;
    if (ignored(&a, (int)sig)) { s->pending &= ~BIT(sig); self()->sig_pending &= ~BIT(sig); }
    return 0;
}

static intptr_t set_mask(uintptr_t how, uintptr_t set, uintptr_t old, uintptr_t size) {
    task_t *t = self();
    uint64_t was = t->sig_mask, m = 0;
    if (size != 8) return -ZX_EINVAL;
    if (set && get(&m, set, 8) < 0) return -ZX_EFAULT;
    if (set && how > 2) return -ZX_EINVAL;
    if (old && put(old, &was, 8) < 0) return -ZX_EFAULT;
    if (set) t->sig_mask = (how == 0 ? was | m : how == 1 ? was & ~m : m) & ~UNBLOCKABLE;      /* BLOCK, UNBLOCK, SETMASK */
    return 0;
}

static intptr_t alt_stack(const registers_t *r, uintptr_t set, uintptr_t old) {
    task_t *t = self();
    struct { uint64_t sp; uint32_t flags, pad; uint64_t size; } s, was = { .sp = t->sig_alt, .size = t->sig_alt_size };
    int on = t->sig_alt_size && r->rsp - t->sig_alt - 1 < t->sig_alt_size;
    was.flags = t->sig_alt_size ? (uint32_t)on : 2;
    if (set && get(&s, set, sizeof(s)) < 0) return -ZX_EFAULT;
    if (set && on) return -ZX_EPERM;
    if (set && (s.flags & ~3u)) return -ZX_EINVAL;
    if (set && !(s.flags & 2) && s.size < 2048) return -ZX_ENOMEM;
    if (old && put(old, &was, sizeof(was)) < 0) return -ZX_EFAULT;
    if (set) { t->sig_alt = s.flags & 2 ? 0 : s.sp; t->sig_alt_size = s.flags & 2 ? 0 : s.size; }
    return 0;
}

static intptr_t suspend(uintptr_t set, uintptr_t size) {
    task_t *t = self();
    uint64_t m = t->sig_mask;
    if (set && size != 8) return -ZX_EINVAL;
    if (set && get(&m, set, 8) < 0) return -ZX_EFAULT;
    linux_signal_mask_for_call(m);
    while (!linux_signal_pending(t) && !t->proc->exiting) task_sleep_signal(1000);
    return -ZX_EINTR;
}

/* ppoll, pselect, sigsuspend: maske yalnızca bu çağrı boyunca; eskisi dönerken geri gelir */
void linux_signal_mask_for_call(uint64_t mask) {
    task_t *t = self();
    t->sig_old = t->sig_mask;
    t->sig_mask = mask & ~UNBLOCKABLE;
    t->sig_suspended = 1;
}

/* Kapalı tutulan sinyali işleyicisiz alır */
static intptr_t timed_wait(uintptr_t set, uintptr_t uinfo, uintptr_t uts, uintptr_t size) {
    task_t *t = self();
    uint64_t want, ts[2] = { 0, 0 }, start = timer_get_ns();
    if (size != 8) return -ZX_EINVAL;
    if (get(&want, set, 8) < 0 || (uts && get(ts, uts, sizeof(ts)) < 0)) return -ZX_EFAULT;
    if (ts[1] >= 1000000000u || ts[0] > 0x7FFFFFFFu) return -ZX_EINVAL;
    uint64_t limit = ts[0] * 1000000000u + ts[1], passed;
    want &= ~UNBLOCKABLE;
    for (;;) {
        uint64_t have = (t->sig_pending | t->proc->sig->pending) & want;
        if (have) {
            int sig = __builtin_ctzll(have) + 1;
            uint64_t *from = t->sig_pending & BIT(sig) ? &t->sig_pending : &t->proc->sig->pending;
            const info_t *i = &t->proc->sig->info[sig];
            frame_t f = { .pretcode = 0 };
            f.info.s.signo = sig; f.info.s.code = i->code; f.info.s.a = i->pid | (uint64_t)LINUX_UID << 32; f.info.s.b = (uint32_t)i->status;
            if (uinfo && put(uinfo, &f.info, sizeof(f.info)) < 0) return -ZX_EFAULT;
            *from &= ~BIT(sig);
            return sig;
        }
        if (ready(t)) return -ZX_EINTR;
        passed = timer_get_ns() - start;
        if (uts && passed >= limit) return -ZX_EAGAIN;
        uint64_t ms = uts ? (limit - passed + 999999) / 1000000 : 1000;
        t->sig_wait = want;
        task_sleep_signal(ms > 1000 ? 1000 : (uint32_t)ms);
        t->sig_wait = 0;
    }
}

intptr_t linux_signal_call(uint32_t n, registers_t *r) {
    uintptr_t a = r->rdi, b = r->rsi, c = r->rdx, d = r->r10;
    switch (n) {
        case 13:  return set_action(a, b, c, d);
        case 14:  return set_mask(a, b, c, d);
        case 15:  return sig_return(r);
        case 34:  return suspend(0, 0);
        case 36:  return b ? interval_timer(a, 0, b) : -ZX_EFAULT;
        case 37:  return alarm_seconds((uint32_t)a);
        case 38:  return interval_timer(a, b, c);
        case 62:  return (int32_t)a > 0 ? send((uint32_t)a, 0, b) : (int32_t)a == -1 ? -ZX_EPERM : send_group(a ? 0u - (uint32_t)a : proc_group(self()->proc), b);
        case 109: return set_group((uint32_t)a, (uint32_t)b);
        case 111: return (intptr_t)proc_group(self()->proc);
        case 112: return new_session();
        case 121: case 124: {
            const process_t *p = (uint32_t)a ? linux_process((uint32_t)a) : self()->proc;
            return !p ? -ZX_ESRCH : (intptr_t)(n == 121 ? proc_group(p) : proc_session(p));
        }
        case 127: {
            uint64_t p = (self()->sig_pending | self()->proc->sig->pending) & self()->sig_mask;
            return b == 8 ? put(a, &p, 8) : -ZX_EINVAL;
        }
        case 128: return timed_wait(a, b, c, d);
        case 130: return a ? suspend(a, b) : -ZX_EFAULT;
        case 131: return alt_stack(r, a, b);
        case 200: return (int32_t)a > 0 ? send(0, (uint32_t)a, b) : -ZX_EINVAL;
        default:  return (int32_t)a > 0 && (int32_t)b > 0 ? send((uint32_t)a, (uint32_t)b, c) : -ZX_EINVAL;     /* 234: tgkill */
    }
}
