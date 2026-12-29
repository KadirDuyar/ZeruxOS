/* =============================================================================
 * ZeruX libc — malloc / free / calloc / realloc
 * =============================================================================
 * sbrk() üzerine basit ilk-uygun (first-fit) ayırıcı. Bloklar bölünür ve
 * serbest bırakılınca sonraki serbest blokla birleştirilir. Heap'in sonunda
 * kalan büyük boşluk (ör. çözülmüş bir resmin çalışma alanı) sisteme geri verilir.
 */
#include "syscall.h"
#include "string.h"
#include "stdlib.h"
#include <pthread.h>

typedef struct mblk {
    uint32_t     size;     /* yük boyutu (başlık hariç), 8'in katı */
    uint32_t     free;
    struct mblk *next;
    uint32_t     magic;
} mblk_t;

#define MBLK_MAGIC 0x4D414C43u   /* "MALC" */
#define ALIGN8(n)  (((n) + 7u) & ~7u)

static mblk_t *g_head = 0;
static mblk_t *g_tail = 0;
static int g_lock;                 /* blok listesini aynı anda tek thread değiştirir */

void *sbrk(int increment) {
    intptr_t r = syscall1(SYS_SBRK, increment);
    if (r == -1) { errno = ENOMEM; return (void *)-1; }
    return (void *)r;
}

static void *take(size_t n) {
    uint32_t need = ALIGN8((uint32_t)n);

    for (mblk_t *b = g_head; b; b = b->next) {
        if (b->free && b->size >= need) {
            if (b->size >= need + sizeof(mblk_t) + 16) {   /* böl */
                mblk_t *rest = (mblk_t *)((uint8_t *)(b + 1) + need);
                rest->size  = b->size - need - sizeof(mblk_t);
                rest->free  = 1;
                rest->next  = b->next;
                rest->magic = MBLK_MAGIC;
                b->next = rest;
                b->size = need;
                if (g_tail == b) g_tail = rest;
            }
            b->free = 0;
            return b + 1;
        }
    }

    mblk_t *b = (mblk_t *)sbrk((int)(sizeof(mblk_t) + need));
    if (b == (void *)-1) return 0;
    b->size = need;
    b->free = 0;
    b->next = 0;
    b->magic = MBLK_MAGIC;
    if (g_tail) g_tail->next = b; else g_head = b;
    g_tail = b;
    return b + 1;
}

void *malloc(size_t n) {
    if (n == 0) return 0;
    __lock(&g_lock);
    void *p = take(n);
    __unlock(&g_lock);
    return p;
}

#define TRIM_MIN  (256u * 1024u)     /* bundan küçüğü için sistem çağrısına değmez */
#define TRIM_KEEP (64u * 1024u)

/* Bitişik boş blokları birleştirir ve sondaki büyük boşluğu geri verir */
static void trim(void) {
    mblk_t *b = g_head;
    while (b->next) {
        mblk_t *n = b->next;
        if (b->free && n->free && (uint8_t *)(b + 1) + b->size == (uint8_t *)n) {
            b->size += sizeof(mblk_t) + n->size;
            b->next = n->next;
        } else {
            b = n;
        }
    }
    g_tail = b;
    /* Program sbrk'yi kendisi de kullanmışsa sonraki alan bizim değildir: dokunma */
    if (!b->free || b->size < TRIM_MIN || (uint8_t *)(b + 1) + b->size != (uint8_t *)sbrk(0)) return;
    if (sbrk(-(int)(b->size - TRIM_KEEP)) != (void *)-1) b->size = TRIM_KEEP;
}

static void give(void *p) {
    mblk_t *b = (mblk_t *)p - 1;
    if (b->magic != MBLK_MAGIC || b->free) return;   /* bozuk veya çift free: yok say */
    b->free = 1;
    /* sonraki serbest bloklarla birleştir (bitişikler; sbrk sırayla büyür) */
    while (b->next && b->next->free &&
           (uint8_t *)(b + 1) + b->size == (uint8_t *)b->next) {
        mblk_t *n = b->next;
        b->size += sizeof(mblk_t) + n->size;
        b->next = n->next;
        if (g_tail == n) g_tail = b;
    }
    if (!b->next && b->size >= TRIM_MIN) trim();
}

void free(void *p) {
    if (!p) return;
    __lock(&g_lock);
    give(p);
    __unlock(&g_lock);
}

void *calloc(size_t count, size_t size) {
    size_t n = count * size;
    if (size && n / size != count) return 0;
    void *p = malloc(n);
    if (p) memset(p, 0, n);
    return p;
}

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    if (n == 0) { free(p); return 0; }
    mblk_t *b = (mblk_t *)p - 1;
    if (b->magic != MBLK_MAGIC) return 0;
    if (b->size >= n) return p;
    void *q = malloc(n);
    if (!q) return 0;
    memcpy(q, p, b->size);
    free(p);
    return q;
}
