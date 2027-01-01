/* =============================================================================
 * ZeruX OS - Unified Wait Queues
 * File: kernel/include/wait.h
 * =============================================================================
 */

#ifndef WAIT_H
#define WAIT_H

#include <stdint.h>
#include <stddef.h>
#include "task.h"

/* Görevler task_t.wait_next ile bağlanır: beklemek ve uyandırmak bellek ayırmaz,
 * heap doluyken de çalışır. Bir görev aynı anda tek kuyrukta bekler. */
/* wait_queue_head_t: task.h */

#define INIT_WAIT_QUEUE_HEAD(name) { NULL, NULL, 0 }

/* Public API */
void init_waitqueue_head(wait_queue_head_t *q);
void wait_event(wait_queue_head_t *q);

/* Süreli bekleme. Dönüş: 1 = wake_up() ile uyandı, 0 = süre doldu.
 * WAIT_FOREVER: süresiz. Çağıran koşulunu her dönüşte yeniden sınamalıdır. */
#define WAIT_FOREVER 0xFFFFFFFFu
int  wait_event_timeout(wait_queue_head_t *q, uint32_t timeout_ms);
/* Programın uzun sürebilen beklemesi: Linux sinyali keserse -ZX_EINTR */
int  wait_event_signal(wait_queue_head_t *q, uint32_t timeout_ms);

/* Görevi beklediği kuyruktan çıkarır (öldürülürken; beklemiyorsa etkisiz) */
void wait_cancel(task_t *t);
void wake_up(wait_queue_head_t *q);
void wake_up_all(wait_queue_head_t *q);

#endif /* WAIT_H */
