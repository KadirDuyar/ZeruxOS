/* =============================================================================
 * ZeruX OS — Dosya kilitleri (fcntl F_SETLK ve flock)
 * File: kernel/fs/filelock.c
 * =============================================================================
 */
#include "filelock.h"
#include "cpu.h"
#include "kheap.h"
#include "wait.h"
#include "zerux/abi.h"

#define LOCKS_MAX 4096u
#define LOCKS_OWN 1024u                          /* tek sahibin en çok kilidi */

typedef struct lock {
    struct lock      *next;
    const vfs_node_t *node;
    uint8_t           whole;
    filelock_t        l;
} lock_t;

static lock_t *g_locks;
static uint32_t g_count;
static wait_queue_head_t g_waiters;

static int meets(const lock_t *k, uint64_t first, uint64_t last) { return k->l.first <= last && k->l.last >= first; }

static const lock_t *blocker(const vfs_node_t *node, int whole, uint32_t owner, int type, uint64_t first, uint64_t last) {
    for (const lock_t *k = g_locks; k; k = k->next)
        if (k->node == node && k->whole == whole && k->l.owner != owner && meets(k, first, last) && (type == FILELOCK_WRITE || k->l.type == FILELOCK_WRITE)) return k;
    return NULL;
}

static void add(lock_t *k) { k->next = g_locks; g_locks = k; g_count++; }

static void cut(lock_t **p) {
    lock_t *k = *p;
    *p = k->next;
    g_count--;
    kfree(k);
}

static int set_nl(const vfs_node_t *node, int whole, uint32_t owner, int type, uint64_t first, uint64_t last) {
    if (type != FILELOCK_NONE && blocker(node, whole, owner, type, first, last)) return -ZX_EAGAIN;
    uint32_t own = 0;
    for (const lock_t *k = g_locks; k; k = k->next) own += k->l.owner == owner;
    if (type != FILELOCK_NONE && (g_count >= LOCKS_MAX || own >= LOCKS_OWN)) return -ZX_ENOLCK;
    lock_t *fresh = kzalloc(sizeof(*fresh)), *tail = kzalloc(sizeof(*tail));      /* baştan: yarıda kalmasın */
    if (!fresh || !tail) { kfree(fresh); kfree(tail); return -ZX_ENOMEM; }

    for (lock_t **p = &g_locks; *p; ) {
        lock_t *k = *p;
        int mine = k->node == node && k->whole == whole && k->l.owner == owner;
        int joins = mine && k->l.type == type && (last == FILELOCK_END || k->l.first <= last + 1) && (!first || k->l.last >= first - 1);
        if (joins) {                             /* aynı türden komşu: tek kilit olur */
            if (k->l.first < first) first = k->l.first;
            if (k->l.last > last) last = k->l.last;
            cut(p);
        } else if (!mine || !meets(k, first, last)) {
            p = &k->next;
        } else if (k->l.first < first) {
            if (k->l.last > last) { *tail = *k; tail->l.first = last + 1; add(tail); tail = NULL; }      /* ortası kesildi */
            k->l.last = first - 1;
            p = &k->next;
        } else if (k->l.last > last) {
            k->l.first = last + 1;
            p = &k->next;
        } else cut(p);
    }
    if (type != FILELOCK_NONE) {
        *fresh = (lock_t){ .node = node, .whole = (uint8_t)whole, .l = { type, owner, first, last } };
        add(fresh);
    } else kfree(fresh);
    if (tail) kfree(tail);
    wake_up_all(&g_waiters);                     /* bırakılmış ya da yazmadan okumaya inmiş olabilir */
    return 0;
}

int filelock_set(const vfs_node_t *node, int whole, uint32_t owner, int type, uint64_t first, uint64_t last) {
    uint32_t fl = irq_save();
    int r = set_nl(node, whole, owner, type, first, last);
    irq_restore(fl);
    return r;
}

int filelock_wait(const vfs_node_t *node, int whole, uint32_t owner, int type, uint64_t first, uint64_t last) {
    uint32_t fl = irq_save();
    int r;
    while ((r = set_nl(node, whole, owner, type, first, last)) == -ZX_EAGAIN)
        if (wait_event_signal(&g_waiters, WAIT_FOREVER) < 0) { r = -ZX_EINTR; break; }
    irq_restore(fl);
    return r;
}

int filelock_test(const vfs_node_t *node, uint32_t owner, filelock_t *l) {
    uint32_t fl = irq_save();
    const lock_t *k = blocker(node, 0, owner, l->type, l->first, l->last);
    if (k) *l = k->l;
    irq_restore(fl);
    return k != NULL;
}

void filelock_drop(const vfs_node_t *node, uint32_t owner) {
    uint32_t fl = irq_save(), before = g_count;
    for (lock_t **p = &g_locks; *p; ) {
        if ((*p)->node == node && (*p)->l.owner == owner) cut(p);
        else p = &(*p)->next;
    }
    if (g_count != before) wake_up_all(&g_waiters);
    irq_restore(fl);
}

uint32_t filelock_count(void) { return g_count; }
