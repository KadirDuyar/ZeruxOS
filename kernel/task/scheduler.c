/* =============================================================================
 * ZeruX OS — Preemptive Round-Robin Scheduler Implementasyonu
 * File: kernel/task/scheduler.c
 * =============================================================================
 *
 * Preemptive Zamanlayıcı (Scheduler):
 *   - PIT IRQ0 (100 Hz / 10ms) zamanlayıcısı ile her tick'te çağrılır.
 *   - Görev listesinde sıradaki READY durumundaki görevi seçer (Round-Robin).
 *   - TSS.esp0 yazmacını yeni görevin kernel stack tepesi ile günceller.
 *   - `arch_switch()` (kernel/arch/<mimari>) ile donanımsal context switch yapar.
 * =============================================================================
 */

#include "klog.h"
#include "scheduler.h"
#include "tss.h"
#include "irq.h"
#include "timer.h"
#include "serial.h"
#include "cpu.h"
#include "usb.h"
#include "smp.h"
#include "fpu.h"
#include "linux.h"

static volatile uint32_t g_schedule_count    = 0;
static volatile uint8_t  g_scheduler_enabled = 0;
static volatile uint8_t  g_need_resched      = 0;
static uint8_t           g_idle_ready        = 0;
static uint32_t          g_last_rr           = 0;
static task_t           *g_rr_cursor         = NULL;   /* sıradan en son seçilen görev */
#define BOOST_TICKS      2u
#define TIME_SLICE_TICKS 2u      /* 20 ms */

static inline int is_runnable(const task_t *t, const task_t *current) {
    if (t->pid == 0 && g_idle_ready) return 0;
    return t->state == TASK_STATE_READY || (t == current && t->state == TASK_STATE_RUNNING);
}

/* Listeden çıkarılan görev imleçte kalmasın (kesmeler kapalı çağrılır) */
void scheduler_forget(task_t *t) {
    if (g_rr_cursor == t) g_rr_cursor = (t->prev != t) ? t->prev : NULL;
}

/* Kesmeler kapalı çağrılmalı: "aktif görev" göstergesi değişip stack henüz
 * değişmemişken gelen bir zamanlayıcı kesmesi schedule()'a yeniden girer ve
 * iki görevin kayıtlı stack'ini birbirine karıştırırdı. */
static void schedule_nl(void) {
    if (!g_scheduler_enabled) return;

    task_t *current = task_get_current();
    if (!current || !current->next) return;

    smp_collect();
    smp_share();
    g_need_resched = 0;

    /* Seçim sırası:
     *   1. yeni uyandırılmış görev (gecikme düşük kalsın),
     *   2. round-robin sırası; imleç, araya giren uyandırılmış görevlerden
     *      etkilenmez, yoksa sık uyanan bir görev sıranın yarısını hep atlatırdı,
     *   3. PID 0, yalnızca başka hazır görev yoksa.
     * Sürekli birbirini uyandıran görevler işlemciyi yutmasın diye en geç
     * BOOST_TICKS'te bir seçim round-robin sırasından yapılır. */
    task_t *woken = NULL, *idle = NULL, *t = current;
    do {
        t = t->next;
        if (t->pid == 0 && g_idle_ready) idle = t;
        else if (t->woken && t->state == TASK_STATE_READY) { woken = t; break; }
    } while (t != current);

    task_t *start = g_rr_cursor ? g_rr_cursor : current, *rr = NULL;
    if (start->time_slice > 0 && is_runnable(start, current)) rr = start;   /* dilimi bitmedi */
    for (t = start->next; !rr; t = t->next) {
        if (is_runnable(t, current)) rr = t;
        if (t == start) break;
    }

    uint32_t now = timer_get_ticks();
    task_t *next = current;
    if (woken && (woken == rr || !rr || now - g_last_rr < BOOST_TICKS)) next = woken;
    else if (rr) {
        next = rr;
        g_last_rr = now;
        g_rr_cursor = rr;
        if (rr->time_slice == 0) rr->time_slice = TIME_SLICE_TICKS;
    }
    else if (current->state != TASK_STATE_RUNNING && idle) next = idle;

    /* Çalıştırılacak başka hazır görev yoksa geri dön.
     * DİKKAT: current ZOMBIE/WAITING/BLOCKED olabilir; bu durumda çağıran
     * (task_exit/task_sleep_ms/task_block) schedule()'ı hlt ile döngüde
     * tekrar çağırmakla yükümlüdür — görev kendi akışına devam etmemelidir. */
    if (next == current) {
        /* Uyumaya hazırlanırken uyandırılmış olabilir: çalışmayı sürdürüyor */
        if (current->state == TASK_STATE_READY) { current->state = TASK_STATE_RUNNING; current->woken = 0; }
        return;
    }

    /* Görev Durumlarını Güncelle */
    if (current->state == TASK_STATE_RUNNING) {
        current->state = TASK_STATE_READY;
        current->ready_tick = now;
    }
    next->state = TASK_STATE_RUNNING;
    next->woken = 0;

    /* Ring 3 -> Ring 0 Güvenliği: TSS'teki kernel yığınını yeni görevin stack tepesi ile güncelle! */
    tss_set_kernel_stack(0, next->kernel_stack_top);

    g_schedule_count++;

    task_t *old = current;

    /* Aktif görev göstericisini güncelle */
    task_set_current(next);

    /* Adım 2: Süreç İzolasyonu - Eğer görevlerin Sanal Bellek Dizinleri farklıysa CR3 değiştir */
    if (old->page_directory != next->page_directory && next->page_directory != NULL) {
        vmm_switch_page_directory(next->page_directory);
    }

    if (next->is_user) { arch_set_tls(next->tls); arch_set_gs(next->gs); }
    fpu_on_switch(next);

    arch_switch(&old->sp, next->sp);
}

void schedule(void) {
    uint32_t fl = irq_save();
    if (irq_in_handler()) g_need_resched = 1;   /* sürücü kesmesi yarıda bırakılmaz */
    else {
        task_t *c = task_get_current();
        if (c && c->state == TASK_STATE_RUNNING) c->time_slice = 0;   /* sırasını kendisi bıraktı */
        schedule_nl();
    }
    irq_restore(fl);
}

void scheduler_request(void) { g_need_resched = 1; }

/* irq_handler() sonunda, kesmeler kapalı çağrılır */
void scheduler_irq_exit(void) { if (g_need_resched) schedule_nl(); }

/* PID 0'ın son durağı: yalnızca kesme bekler. Görev uyandıran kesme çıkışta geçişi yapar. */
void scheduler_idle_loop(void) {
    g_idle_ready = 1;
    for (;;) cpu_hlt();
}

void task_make_ready(task_t *t) {
    t->state = TASK_STATE_READY;
    t->woken = 1;
    g_need_resched = 1;
}

/* =============================================================================
 * scheduler_timer_callback() — PIT IRQ0 Timer Kesme Handler'ı
 * =============================================================================
 */
static void scheduler_timer_callback(registers_t *regs) {
    (void)regs;

    timer_increment_tick();
    usb_poll();              /* klavye, fare ve hub bildirimleri */

    if (!g_scheduler_enabled) return;

    /* Non-blocking Sleep Queue: WAITING durumundaki görevlerin uyandırılma zamanını kontrol et */
    uint32_t current_tick = timer_get_ticks();
    task_t *current = task_get_current();
    if (!current) return;

    task_t *curr_task = current;
    do {
        if (curr_task->state == TASK_STATE_WAITING) {
            if ((int32_t)(current_tick - curr_task->wake_tick) >= 0) {   /* sayaç taşmasına dayanıklı */
                task_make_ready(curr_task);
            }
        }
        curr_task = curr_task->next;
    } while (curr_task != NULL && curr_task != current);

    linux_signal_tick();
    smp_tick();

    /* Time-Slice Takibi (100 Hz = her tick 10ms, 2 tick = 20ms zaman dilimi) */
    if (current->time_slice > 0) {
        current->time_slice--;
    }

    if (current->time_slice == 0) {
        scheduler_request();
    }
}

/* =============================================================================
 * scheduler_init() — Preemptive Scheduler'ı Hazırlar ve IRQ0 Hook'lar
 * =============================================================================
 */
void scheduler_init(void) {

    /* PIT IRQ0 Kesmesine Scheduler Callback'ini Bağla */
    irq_install_handler(IRQ0_TIMER, scheduler_timer_callback);

    g_scheduler_enabled = 1;
    kdbg("task", "preemptive round-robin scheduler on IRQ0 (20 ms slice)");
}
