/* =============================================================================
 * ZeruX OS - Unified Wait Queues
 * File: kernel/task/wait.c
 * =============================================================================
 */

#include "wait.h"
#include "timer.h"
#include "cpu.h"
#include "events.h"
#include "linux.h"

void init_waitqueue_head(wait_queue_head_t *q) {
    if (q) {
        q->head = NULL;
        q->tail = NULL;
        q->seq  = 0;
    }
}

void wait_cancel(task_t *t) {
    if (!t) return;
    uint32_t fl = irq_save();
    wait_queue_head_t *q = (wait_queue_head_t *)t->wait_q;
    if (q) {
        task_t *prev = NULL, *e = q->head;
        while (e && e != t) { prev = e; e = e->wait_next; }
        if (e) {
            if (prev) prev->wait_next = e->wait_next; else q->head = e->wait_next;
            if (q->tail == e) q->tail = prev;
        }
        t->wait_next = NULL;
        t->wait_q = NULL;
    }
    irq_restore(fl);
}

int wait_event_timeout(wait_queue_head_t *q, uint32_t timeout_ms) {
    task_t *curr = task_get_current();
    if (!q || !curr) return 0;

    /* Kuyruğa girme ile uyuma arasında kesmeler açılmaz: arada gelen bir
     * wake_up() kaybolur ve görev sonsuza dek uyurdu. */
    uint32_t fl = irq_save();
    curr->wait_next = NULL;
    if (q->tail) q->tail->wait_next = curr; else q->head = curr;
    q->tail = curr;
    curr->wait_q = q;

    if (timeout_ms == WAIT_FOREVER) task_block();
    else                            task_sleep_ms(timeout_ms);

    /* wake_up() kaydı kuyruktan çıkarıp wait_q'yu temizler; duruyorsa süre dolmuştur */
    int woken = (curr->wait_q == NULL);
    if (!woken) wait_cancel(curr);
    irq_restore(fl);
    return woken;
}

void wait_event(wait_queue_head_t *q) {
    wait_event_timeout(q, WAIT_FOREVER);
}

int wait_event_signal(wait_queue_head_t *q, uint32_t timeout_ms) {
    task_t *me = task_get_current();
    uint32_t fl = irq_save();
    int r = linux_signal_pending(me) ? -ZX_EINTR : 0;
    if (r == 0) {
        me->sig_wake = 1;
        r = wait_event_timeout(q, timeout_ms);
        me->sig_wake = 0;
        if (r == 0 && linux_signal_pending(me)) r = -ZX_EINTR;      /* uyandırıldıysa önce o işlenir */
    }
    irq_restore(fl);
    return r;
}

/* Baştaki görevi kuyruktan çıkarıp uyandır (kesmeler kapalı çağrılır) */
static void wake_first(wait_queue_head_t *q) {
    task_t *t = q->head;
    q->head = t->wait_next;
    if (!q->head) q->tail = NULL;
    task_unblock(t);                    /* wait_q'ya bakar: temizlemeden önce */
    t->wait_next = NULL;
    t->wait_q = NULL;
}

void wake_up(wait_queue_head_t *q) {
    if (!q) return;
    uint32_t fl = irq_save();
    if (q->head) wake_first(q);
    q->seq++;
    poll_notify(q);
    irq_restore(fl);
}

void wake_up_all(wait_queue_head_t *q) {
    if (!q) return;
    uint32_t fl = irq_save();
    while (q->head) wake_first(q);
    q->seq++;
    poll_notify(q);
    irq_restore(fl);
}
