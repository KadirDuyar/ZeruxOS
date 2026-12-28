/* =============================================================================
 * ZeruX OS — Preemptive Round-Robin Scheduler Header
 * File: kernel/include/scheduler.h
 * =============================================================================
 *
 * Çok Görevli (Multitasking) Zamanlayıcı Sürücüsü:
 *   - `schedule()`: Preemptive Round-Robin görev seçici.
 *   - `sys_yield()`: Görevin CPU'yu gönüllü olarak bırakması.
 * =============================================================================
 */

#ifndef SCHEDULER_H
#define SCHEDULER_H

#include "task.h"

/* Public API Bildirimleri */
void scheduler_init(void);
void schedule(void);
void scheduler_idle_loop(void) __attribute__((noreturn));   /* PID 0, açılış bitince */
void scheduler_forget(task_t *t);  /* görev listeden çıkarılıyor */
void scheduler_request(void);      /* bu kesmenin çıkışında schedule() çağrılsın */
void scheduler_irq_exit(void);     /* irq_handler() sonunda */


#endif /* SCHEDULER_H */
