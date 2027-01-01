/* =============================================================================
 * ZeruX OS — Aynı işlemin thread'leri arasında düzen: bellek haritası kilidi ve futex
 * File: kernel/task/thread.c
 * =============================================================================
 * Sistem çağrıları kesmeler kapalı yürür; başka bir thread araya yalnızca çağrı
 * uyuduğunda ya da kesmeleri bilerek açtığında girer. Aşağıdakiler o anlar içindir.
 * Thread'in açılıp bitmesi task.c'dedir.
 * =============================================================================
 */
#include "task.h"
#include "wait.h"
#include "cpu.h"
#include "vfs.h"
#include "kheap.h"
#include "vmm.h"

/* ── Bellek haritası ────────────────────────────────────────────────────────
 * mmap ve benzerleri uzun işlerde kesmelere pencere açar: iki thread aynı anda
 * değiştirirse bölge listesi ile sayfalar birbirini tutmaz (lock). Dosya okuyup yazan
 * çağrı da tampon bir kez sınandıktan sonra kesmeleri açar: o sürede kaldırılamaz (pin). */
enum { MM_NONE, MM_PIN, MM_WANT, MM_OWN };

void mm_lock(void) {
    task_t *t = task_get_current();
    process_t *p = t->proc;
    uint32_t fl = irq_save();
    t->mm_state = MM_WANT;
    p->mm_writers++;                         /* yeni pin'ler sırasını bekler: aç kalmaz */
    while (p->mm_owner || p->mm_pins) wait_event(&p->mm_wait);
    p->mm_writers--;
    p->mm_owner = t;
    t->mm_state = MM_OWN;
    irq_restore(fl);
}

void mm_pin(void) {
    task_t *t = task_get_current();
    process_t *p = t->proc;
    uint32_t fl = irq_save();
    while (p->mm_owner || p->mm_writers) wait_event(&p->mm_wait);
    p->mm_pins++;
    t->mm_state = MM_PIN;
    irq_restore(fl);
}

void mm_drop(task_t *t) {
    process_t *p = t->proc;
    uint32_t fl = irq_save();
    if (t->mm_state == MM_PIN)  p->mm_pins--;
    if (t->mm_state == MM_WANT) p->mm_writers--;
    if (t->mm_state == MM_OWN)  p->mm_owner = NULL;
    if (t->mm_state != MM_NONE && p->mm_wait.head) wake_up_all(&p->mm_wait);
    t->mm_state = MM_NONE;
    irq_restore(fl);
}

void task_drop_held(task_t *t) {
    int32_t fd = t->held_fd - 1;
    zx_kernel_object_t *obj = t->held_obj;
    mm_drop(t);
    kfree(t->held_buf);
    t->held_buf = NULL;
    t->held_fd = 0;
    t->held_obj = NULL;
    if (fd >= 0) vfs_close(fd);
    if (obj) zx_obj_deref(obj);
}

/* ── Futex ──────────────────────────────────────────────────────────────────
 * Sözcük fiziksel adresiyle tanınır: aynı sayfayı paylaşan işlemler de uyandırabilir. */
#define BUCKETS 64
#define TICK_MS 10u                      /* saat vuruşunun ortasında başlayan bekleme erken bitmesin */
static wait_queue_head_t g_futex[BUCKETS];

static wait_queue_head_t *bucket(uintptr_t key) { return &g_futex[(key >> 2 ^ key >> 12) % BUCKETS]; }

/* Sözcüğün anahtarı; sayfa yalnızca sözse okumak onu getirir. 0: programın değil. Linux programının özel
 * sayfası sanal adresiyle tanınır: fork'tan sonra ilk yazışta çerçevesi değişir, bekleyen kaybolurdu */
static uintptr_t futex_key(uintptr_t addr, uint32_t *value) {
    page_directory_t *pdir = task_get_current()->page_directory;
    if ((addr & 3) || !vmm_user_range_ok(pdir, addr, 4, 0)) return 0;
    *value = *(volatile uint32_t *)addr;
    uint32_t flags;
    uintptr_t phys = vmm_page(pdir, addr, &flags);
    return ARCH_LINUX && task_get_current()->proc->linux_abi && !(flags & VMM_FLAG_COMMON) ? addr : phys + (addr & 0xFFFu);
}

/* Programların adresleri RAM'in bittiği yerden sonra başlar: iki tür anahtar karışmaz */
static int same_word(const task_t *t, uintptr_t key) {
    return t->futex_key == key && (!ARCH_LINUX || key < VMM_USER_BASE || t->proc == task_get_current()->proc);
}

int futex_wake(uintptr_t addr, uint32_t count, uint32_t bits) {
    uint32_t value, fl = irq_save();
    uintptr_t key = futex_key(addr, &value);
    int n = key ? 0 : -ZX_EFAULT;
    for (task_t *t = key ? bucket(key)->head : NULL, *next; t && (uint32_t)n < count; t = next) {
        next = t->wait_next;
        if (!same_word(t, key) || !(t->futex_bits & bits)) continue;
        task_unblock(t);                     /* wait_q'ya bakar: çıkarmadan önce */
        wait_cancel(t);
        n++;
    }
    irq_restore(fl);
    return n;
}

int futex_op(const struct zx_futex *f) {
    if ((uintptr_t)f->addr != f->addr || !f->bits) return -ZX_EINVAL;
    if (f->op == ZX_FUTEX_WAKE) return futex_wake((uintptr_t)f->addr, f->val, f->bits);
    if (f->op != ZX_FUTEX_WAIT) return -ZX_EINVAL;

    /* Değere bakmak ile uyumak arasında kesme açılmaz: arada gelen uyandırma kaçmaz */
    task_t *t = task_get_current();
    uint32_t value, fl = irq_save();
    uintptr_t key = futex_key((uintptr_t)f->addr, &value);
    int r = !key ? -ZX_EFAULT : value != f->val ? -ZX_EAGAIN : f->timeout_ms == 0 ? -ZX_ETIMEDOUT : 0;
    if (r == 0) {
        t->futex_key = key;
        t->futex_bits = f->bits;
        r = wait_event_signal(bucket(key), f->timeout_ms < 0 ? WAIT_FOREVER : (uint32_t)f->timeout_ms + TICK_MS);
        r = r > 0 ? 0 : r == 0 ? -ZX_ETIMEDOUT : r;
    }
    irq_restore(fl);
    return r;
}
