/* =============================================================================
 * ZeruX OS — Spinlock
 * File: kernel/include/spinlock.h
 * =============================================================================
 * irq_save() yalnızca BU çekirdeği korur. İki çekirdeğin birden dokunduğu veri
 * spinlock ister; kesme işleyicisinin de aldığı kilit _irqsave ile alınmalıdır,
 * yoksa kilidi tutan görevi bölen kesme aynı kilidi sonsuza dek bekler.
 * Kilit tutulurken uyunmaz (task_sleep_ms, task_block).
 */
#ifndef SPINLOCK_H
#define SPINLOCK_H

#include "cpu.h"

typedef struct { volatile uint32_t held; } spinlock_t;

static inline int spin_trylock(spinlock_t *l) {
    return __sync_lock_test_and_set(&l->held, 1u) == 0;
}

static inline void spin_lock(spinlock_t *l) {
    while (!spin_trylock(l)) {
        while (l->held) cpu_relax();     /* yalnızca oku: veri yolunu kilitleme */
    }
}

static inline void spin_unlock(spinlock_t *l) {
    __sync_lock_release(&l->held);
}

static inline uint32_t spin_lock_irqsave(spinlock_t *l) {
    uint32_t flags = irq_save();
    spin_lock(l);
    return flags;
}

static inline void spin_unlock_irqrestore(spinlock_t *l, uint32_t flags) {
    spin_unlock(l);
    irq_restore(flags);
}

#endif /* SPINLOCK_H */
