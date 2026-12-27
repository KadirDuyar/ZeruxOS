/* =============================================================================
 * ZeruX OS — ZXAPI senkronizasyon nesneleri (mutex, semafor, olay)
 * File: kernel/task/sync.c
 * =============================================================================
 * Dönüş: 0 | negatif ZXAPI hata kodu (bkz. user_apps/api/core/zx_error.h).
 * Durum yalnızca kesmeler kapalıyken okunur/yazılır (irq_save); beklerken görev
 * uyuduğundan diğer görevler çalışmaya devam eder.
 */
#include "sync.h"
#include "kheap.h"
#include "timer.h"
#include "cpu.h"

/* Kalan süreyi izleyerek kuyrukta bekler. 0 = süre doldu, 1 = koşulu yeniden sına */
static int wait_left(wait_queue_head_t *q, uint32_t start_ms, uint32_t timeout_ms) {
    if (timeout_ms == WAIT_FOREVER) { wait_event_timeout(q, WAIT_FOREVER); return 1; }
    uint32_t passed = timer_get_uptime_ms() - start_ms;
    if (passed >= timeout_ms) return 0;
    wait_event_timeout(q, timeout_ms - passed);
    return 1;
}

/* ── Mutex (özyinelemeli: sahibi yeniden alabilir) ──────────────────────── */
zx_kernel_object_t* k_mutex_create(uint8_t initial_owner) {
    zx_kernel_mutex_t *mut = kzalloc(sizeof(*mut));
    if (!mut) return NULL;
    init_waitqueue_head(&mut->wait_queue);
    if (initial_owner) {
        mut->locked = 1;
        mut->owner_pid = task_get_current()->pid;
    }
    return zx_obj_create(ZX_OBJ_MUTEX, mut, kfree);
}

int k_mutex_lock(zx_kernel_object_t *obj, uint32_t timeout_ms) {
    if (!obj || obj->type != ZX_OBJ_MUTEX) return -ZXE_INVALID_HANDLE;
    zx_kernel_mutex_t *mut = obj->ptr;
    uint32_t me = task_get_current()->pid, start = timer_get_uptime_ms();
    int r = 0;

    uint32_t fl = irq_save();
    while (mut->locked && mut->owner_pid != me) {
        if (!wait_left(&mut->wait_queue, start, timeout_ms)) { r = -ZXE_TIMEOUT; break; }
    }
    if (r == 0) { mut->locked++; mut->owner_pid = me; }
    irq_restore(fl);
    return r;
}

int k_mutex_unlock(zx_kernel_object_t *obj) {
    if (!obj || obj->type != ZX_OBJ_MUTEX) return -ZXE_INVALID_HANDLE;
    zx_kernel_mutex_t *mut = obj->ptr;
    int r = -ZXE_ACCESS_DENIED;

    uint32_t fl = irq_save();
    if (mut->locked && mut->owner_pid == task_get_current()->pid) {
        if (--mut->locked == 0) {
            mut->owner_pid = 0;
            wake_up(&mut->wait_queue);
        }
        r = 0;
    }
    irq_restore(fl);
    return r;
}

/* ── Semafor (max <= 0: üst sınır INT32_MAX) ────────────────────────────── */
zx_kernel_object_t* k_sem_create(int32_t initial, int32_t max) {
    zx_kernel_semaphore_t *sem = kzalloc(sizeof(*sem));
    if (!sem) return NULL;
    sem->count = initial;
    sem->max_count = (max > 0) ? max : 0x7FFFFFFF;
    init_waitqueue_head(&sem->wait_queue);
    return zx_obj_create(ZX_OBJ_SEMAPHORE, sem, kfree);
}

int k_sem_wait(zx_kernel_object_t *obj, uint32_t timeout_ms) {
    if (!obj || obj->type != ZX_OBJ_SEMAPHORE) return -ZXE_INVALID_HANDLE;
    zx_kernel_semaphore_t *sem = obj->ptr;
    uint32_t start = timer_get_uptime_ms();
    int r = 0;

    uint32_t fl = irq_save();
    while (sem->count <= 0) {
        if (!wait_left(&sem->wait_queue, start, timeout_ms)) { r = -ZXE_TIMEOUT; break; }
    }
    if (r == 0) sem->count--;
    irq_restore(fl);
    return r;
}

/* Üst sınırı aşacak bir bırakma hiçbir şeyi değiştirmeden reddedilir */
int k_sem_release(zx_kernel_object_t *obj, int32_t count, int32_t *prev_count) {
    if (!obj || obj->type != ZX_OBJ_SEMAPHORE) return -ZXE_INVALID_HANDLE;
    if (count <= 0) return -ZXE_INVALID_PARAMETER;
    zx_kernel_semaphore_t *sem = obj->ptr;
    int r = 0;

    uint32_t fl = irq_save();
    if (count > sem->max_count - sem->count) {
        r = -ZXE_INVALID_PARAMETER;
    } else {
        if (prev_count) *prev_count = sem->count;
        sem->count += count;
        for (int32_t i = 0; i < count && sem->wait_queue.head; i++) wake_up(&sem->wait_queue);
    }
    irq_restore(fl);
    return r;
}

/* ── Olay (event) ───────────────────────────────────────────────────────── */
zx_kernel_object_t* k_event_create(uint8_t manual_reset, uint8_t initial_state) {
    zx_kernel_event_t *evt = kzalloc(sizeof(*evt));
    if (!evt) return NULL;
    evt->manual_reset = manual_reset;
    evt->state = initial_state;
    init_waitqueue_head(&evt->wait_queue);
    return zx_obj_create(ZX_OBJ_EVENT, evt, kfree);
}

int k_event_wait(zx_kernel_object_t *obj, uint32_t timeout_ms) {
    if (!obj || obj->type != ZX_OBJ_EVENT) return -ZXE_INVALID_HANDLE;
    zx_kernel_event_t *evt = obj->ptr;
    uint32_t start = timer_get_uptime_ms();
    int r = 0;

    uint32_t fl = irq_save();
    while (!evt->state) {
        if (!wait_left(&evt->wait_queue, start, timeout_ms)) { r = -ZXE_TIMEOUT; break; }
    }
    if (r == 0 && !evt->manual_reset) evt->state = 0;   /* auto-reset */
    irq_restore(fl);
    return r;
}

int k_event_set(zx_kernel_object_t *obj) {
    if (!obj || obj->type != ZX_OBJ_EVENT) return -ZXE_INVALID_HANDLE;
    zx_kernel_event_t *evt = obj->ptr;
    uint32_t fl = irq_save();
    evt->state = 1;
    if (evt->manual_reset) wake_up_all(&evt->wait_queue);
    else                   wake_up(&evt->wait_queue);
    irq_restore(fl);
    return 0;
}

int k_event_reset(zx_kernel_object_t *obj) {
    if (!obj || obj->type != ZX_OBJ_EVENT) return -ZXE_INVALID_HANDLE;
    zx_kernel_event_t *evt = obj->ptr;
    uint32_t fl = irq_save();
    evt->state = 0;
    irq_restore(fl);
    return 0;
}
