/* =============================================================================
 * ZeruX OS — Linux programlarının gördüğü /proc ve /dev (bkz. linuxfs.h)
 * File: kernel/fs/linuxfs.c
 * =============================================================================
 *  - Her dosya ve dizin g_rows tablosunun bir satırıdır; numaralı olanlar (işlem, thread, açık
 *    dosya) ve /dev/shm'dekiler step() içinde bulunur.
 *  - Düğüm görev işaretçisi tutmaz, numara tutar: işlem bitince arama onu bulamaz.
 *  - ZeruX'un ölçmediği değer, biçimin "bilinmiyor" dediği değerdir (çoğunlukla 0). Uydurulmaz.
 *  - Bellek haritası yalnızca program alanını gezer: kernel adresi görünmez.
 * =============================================================================
 */
#include "filemap.h"
#include "linuxfs.h"
#include "cpu.h"
#include "kheap.h"
#include "libc.h"
#include "net.h"
#include "pmm.h"
#include "poll.h"
#include "random.h"
#include "rtc.h"
#include "shm.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include "version.h"
#include "vmm.h"

/* ── Metin ──────────────────────────────────────────────────────────────── */

#define TEXT_MAX (1u << 20)          /* bir dosya */
#define TEXT_ALL (4u << 20)          /* açık dosyaların hepsi: kernel heap'i 32 MB */
static uint32_t g_text;

typedef struct { char *p; uint32_t len, cap; uint8_t fixed, bad; } text_t;      /* fixed: p çağıranın, büyümez */

static void text_free(text_t *b) {
    if (!b->p) return;
    kfree(b->p);
    g_text -= b->cap;
    *b = (text_t){ 0 };
}

static void put(text_t *b, const char *s, uint32_t n) {
    if (b->len + n > b->cap && !b->fixed) {
        uint32_t cap = b->cap ? b->cap * 2 : 1024;
        char *p = cap <= TEXT_MAX && g_text + cap - b->cap <= TEXT_ALL ? kmalloc(cap) : NULL;      /* n < 1024 */
        if (p) {
            if (b->len) kmemcpy(p, b->p, b->len);
            if (b->p) kfree(b->p);
            g_text += cap - b->cap;
            b->p = p;
            b->cap = cap;
        }
    }
    if (b->len + n > b->cap) { b->bad = 1; return; }
    kmemcpy(b->p + b->len, s, n);
    b->len += n;
}

static void put_s(text_t *b, const char *s) { put(b, s, (uint32_t)kstrlen(s)); }

/* En az width hane; boşluk ya da (hex) 0 ile dolar */
static void put_num(text_t *b, uintptr_t v, uint32_t base, int width) {
    char t[24];
    int n = sizeof(t);
    do { t[--n] = "0123456789abcdef"[v % base]; v /= base; } while (v);
    while ((int)sizeof(t) - n < width) t[--n] = base == 16 ? '0' : ' ';
    put(b, t + n, (uint32_t)((int)sizeof(t) - n));
}
static void put_u(text_t *b, uintptr_t v) { put_num(b, v, 10, 0); }

static void put_line(text_t *b, const char *name, uintptr_t v) { put_s(b, name); put_u(b, v); put_s(b, "\n"); }

/* ── İşlemler ───────────────────────────────────────────────────────────── */
/* Buradan sonrası kesmeler kapalı çalışır: bulunan görev kullanılırken bitemez */

static const char *me(void) {
    const task_t *t = task_get_current();
    return t && t->is_user ? t->proc->user : NULL;
}

static int visible(const task_t *t) {
    const char *u = me();
    return u && t->is_user && !kstrcmp(t->proc->user, u);
}

/* Görünen işlemin ilk thread'i | NULL */
static const task_t *proc_of(uint32_t pid) {
    const task_t *head = task_get_list_head(), *t = head;
    if (t) do {
        if (t->pid == pid && t == t->proc->leader) return visible(t) ? t : NULL;
        t = t->next;
    } while (t != head);
    return NULL;
}

static const task_t *thread_of(uint32_t pid, uint32_t tid) {
    const task_t *head = proc_of(pid), *t = head;
    if (t) do {
        if (t->pid == tid && t->proc == head->proc) return t;
        t = t->next;
    } while (t != head);
    return NULL;
}

/* Linux programına görünen yol: kökü çıkarılır */
static const char *shown(const char *path) {
    uint32_t n = sizeof(LINUXFS_ROOT) - 1;
    if (kstrncmp(path, LINUXFS_ROOT, n) || (path[n] && path[n] != '/')) return NULL;
    return path[n] ? path + n : "/";
}

/* ── Ağaç ───────────────────────────────────────────────────────────────── */

enum { D_NONE, D_ROOT, D_PROC, D_PID, D_FD, D_TASK, D_TID, D_SYS, D_KERNEL, D_VM, D_DEV, D_SHM };
#define LINK 0                       /* row_t.type: bağ; ötekiler VFS_* */

typedef struct shm_file { struct shm_file *next; vfs_node_t *node; const char *user; } shm_file_t;
typedef struct { const struct row *row; uint32_t pid, tid, fd; shm_file_t *file; } loc_t;
typedef struct row {
    uint8_t         in, dir;         /* hangi dizinde; kendisi dizinse hangisi */
    uint8_t         type;
    uint16_t        mode;
    const char     *name;
    void          (*make)(text_t *b, const loc_t *l);
    const char     *link;            /* hedefi sabit bağ */
    vfs_node_ops_t *ops;             /* aygıt */
    uint16_t        rdev;
} row_t;

/* ── /proc/<pid> ────────────────────────────────────────────────────────── */

typedef struct { uintptr_t size, rss, shared, text, data, stack; } mem_t;      /* sayfa */

enum { P_READ = 1, P_WRITE = 2, P_EXEC = 4, P_SHARED = 8 };

static uint32_t access_of(uint32_t f) {
    if (!(f & VMM_FLAG_USER)) return 0;
    /* PRESENT ile LAZY birlikteyse sayfa fork'tan beri ortaktır: yazma hakkı durur */
    int cow = (f & VMM_FLAG_PRESENT) && (f & VMM_FLAG_LAZY);
    return P_READ | ((f & VMM_FLAG_WRITABLE) || cow ? P_WRITE : 0) | (f & VMM_FLAG_NOEXEC ? 0 : P_EXEC) | (f & (VMM_FLAG_SHARED | VMM_FLAG_COMMON) ? P_SHARED : 0);
}

static const char *area_name(const process_t *p, uintptr_t va) {
    return va >= p->heap_start && va < p->heap_end ? "[heap]" : va >= USER_STACK_LIMIT && va < USER_STACK_TOP ? "[stack]" : "";
}

typedef struct { uintptr_t start, end; uint32_t access; const char *name; } area_t;

/* Sayfaların hangi dosyadan geldiği tutulmaz: konum, aygıt ve inode 0'dır */
static void put_area(text_t *b, const area_t *a) {
    uint32_t from = b->len;
    if (a->start == a->end) return;
    put_num(b, a->start, 16, 8);
    put_s(b, "-");
    put_num(b, a->end, 16, 8);
    char acc[] = { ' ', a->access & P_READ ? 'r' : '-', a->access & P_WRITE ? 'w' : '-', a->access & P_EXEC ? 'x' : '-',
                   a->access & P_SHARED ? 's' : 'p', '\0' };
    put_s(b, acc);
    put_s(b, " 00000000 00:00 0");
    if (*a->name) {
        do put_s(b, " "); while (b->len - from < 73 && !b->bad);
        put_s(b, a->name);
    }
    put_s(b, "\n");
}

/* Program alanını bir kez gezer: toplamlar m'ye, satırlar (b varsa) b'ye */
static void scan_memory(const task_t *t, mem_t *m, text_t *b) {
    const process_t *p = t->proc;
    const vm_regions_t *g = &p->regions;
    page_directory_t *pdir = t->page_directory;
    const uintptr_t low = VMM_MMAP_BASE > VMM_USER_END ? VMM_MMAP_BASE : VMM_USER_END;
    const uintptr_t range[2][2] = { { VMM_USER_BASE, VMM_USER_END }, { low, VMM_MMAP_END } };
    area_t a = { 0, 0, 0, "" };
    uint32_t ri = 0;
    *m = (mem_t){ 0 };
    if (!p->threads) return;                             /* bitti: bellek bırakılıyor */
    for (int k = 0; k < 2; k++) {
        for (uintptr_t va = range[k][0], next; va < range[k][1] && !(b && b->bad); va = next) {
            const arch_dir_entry_t *d = vmm_dir_entry(pdir, va);
            uint32_t flags = 0;
            next = va + VMM_PAGE_SIZE;
            if (d && (*d & VMM_FLAG_PRESENT)) vmm_page(pdir, va, &flags);
            else {                                       /* tablosu yok: bütün alanı geç */
                uintptr_t span = d ? ARCH_TABLE_SPAN : ARCH_DIR_SPAN;
                next = (va & ~(span - 1)) + span;
            }
            if (next > range[k][1]) next = range[k][1];
            if (!flags) {
                while (ri < g->count && g->r[ri].end <= va) ri++;
                int inside = ri < g->count && g->r[ri].start <= va;      /* ayrılmış ama erişimi kapalı */
                uintptr_t edge = ri == g->count ? range[k][1] : inside ? g->r[ri].end : g->r[ri].start;
                if (edge < next || (k && !inside)) next = edge;          /* mmap alanında bölge dışında sayfa yoktur */
                if (next > range[k][1]) next = range[k][1];
                if (!inside) continue;
            }
            uint32_t acc = access_of(flags);
            uintptr_t pages = (next - va) / VMM_PAGE_SIZE;
            const char *name = area_name(p, va);
            m->size += pages;
            if (flags & VMM_FLAG_PRESENT) m->rss += pages;
            if ((flags & VMM_FLAG_PRESENT) && (acc & P_SHARED)) m->shared += pages;
            if (acc & P_EXEC) m->text += pages;
            if (name[0] == '[' && name[1] == 's') m->stack += pages;
            else if (acc & P_WRITE) m->data += pages;
            if (a.end == va && a.access == acc && a.name == name) { a.end = next; continue; }
            if (b) put_area(b, &a);
            a = (area_t){ va, next, acc, name };
        }
    }
    if (b) put_area(b, &a);
}

static void make_maps(text_t *b, const loc_t *l) { mem_t m; scan_memory(proc_of(l->pid), &m, b); }

static void make_statm(text_t *b, const loc_t *l) {
    mem_t m;
    scan_memory(proc_of(l->pid), &m, NULL);
    const uintptr_t v[] = { m.size, m.rss, m.shared, m.text, 0, m.data + m.stack, 0 };
    for (int i = 0; i < 7; i++) { if (i) put_s(b, " "); put_u(b, v[i]); }
    put_s(b, "\n");
}

static const task_t *task_of(const loc_t *l) { return l->tid ? thread_of(l->pid, l->tid) : proc_of(l->pid); }

static char state_of(const task_t *t) {
    return t->state == TASK_STATE_ZOMBIE ? 'Z' : t->state == TASK_STATE_READY || t->state == TASK_STATE_RUNNING ? 'R' : 'S';
}

/* Linux'ta ad en çok 15 bayttır. escape: satır sonu yeni bir alan gibi okunmasın */
static void put_comm(text_t *b, const task_t *t, int escape) {
    for (int i = 0; i < 15 && t->name[i]; i++) {
        if (escape && (t->name[i] == '\n' || t->name[i] == '\\')) put_s(b, t->name[i] == '\n' ? "\\n" : "\\\\");
        else put(b, &t->name[i], 1);
    }
}

static void make_comm(text_t *b, const loc_t *l) { put_comm(b, task_of(l), 0); put_s(b, "\n"); }

/* Başka kullanıcının ya da kernel'in işlemi 0 görünür */
static uint32_t parent_of(const task_t *t) {
    uint32_t pid = t->proc->leader->parent_pid;
    return proc_of(pid) ? pid : 0;
}

static void make_stat(text_t *b, const loc_t *l) {
    const task_t *t = task_of(l);
    mem_t m;
    scan_memory(t, &m, NULL);
    char st[] = { ')', ' ', state_of(t), ' ', '\0' };
    put_u(b, t->pid);
    put_s(b, " (");
    put_comm(b, t, 0);
    put_s(b, st);
    put_u(b, parent_of(t));
    put_s(b, " ");
    put_u(b, proc_group(t->proc));
    put_s(b, " ");
    put_u(b, proc_session(t->proc));
    /* 7-19: terminal (yok), onun grubu (-1), bayraklar, sayfa hataları, işlemci süreleri, öncelik, nice */
    put_s(b, " 0 -1 0 0 0 0 0 0 0 0 0 20 0 ");
    put_u(b, t->proc->threads);
    put_s(b, " 0 0 ");                                   /* 21, 22: zamanlayıcı, başlama anı */
    put_u(b, m.size * VMM_PAGE_SIZE);
    put_s(b, " ");
    put_u(b, m.rss);
    put_s(b, " ");
    put_u(b, ~(uintptr_t)0);                             /* RSS sınırı yok */
    put_s(b, " 0 0 0 0 0 0 0 0 0 0 0 0 0 ");             /* 26-38: adresler, sinyaller */
    put_u(b, t->cpu);
    put_s(b, " 0 0 0 0 0 0 0 ");                         /* 40-46 */
    put_u(b, t->proc->heap_start);
    put_s(b, " 0 0 0 0 0\n");                            /* 48-52 */
}

static void make_status(text_t *b, const loc_t *l) {
    const task_t *t = task_of(l);
    const char st = state_of(t);
    mem_t m;
    scan_memory(t, &m, NULL);
    put_s(b, "Name:\t");
    put_comm(b, t, 1);
    put_s(b, st == 'R' ? "\nState:\tR (running)" : st == 'Z' ? "\nState:\tZ (zombie)" : "\nState:\tS (sleeping)");
    put_line(b, "\nTgid:\t", t->proc->pid);
    put_line(b, "Pid:\t", t->pid);
    put_line(b, "PPid:\t", parent_of(t));
    put_s(b, "TracerPid:\t0\n");
    for (int k = 0; k < 2; k++) {
        put_s(b, k ? "Gid:" : "Uid:");
        for (int i = 0; i < 4; i++) { put_s(b, "\t"); put_u(b, LINUXFS_UID); }
        put_s(b, "\n");
    }
    put_line(b, "FDSize:\t", t->proc->fd_cap);
    const struct { const char *name; uintptr_t pages; } mem[] = {
        { "VmSize:\t", m.size }, { "VmRSS:\t", m.rss }, { "VmData:\t", m.data }, { "VmStk:\t", m.stack }, { "VmExe:\t", m.text },
    };
    for (uint32_t i = 0; t->proc->threads && i < sizeof(mem) / sizeof(mem[0]); i++) {
        put_s(b, mem[i].name);
        put_num(b, mem[i].pages * (VMM_PAGE_SIZE / 1024), 10, 8);
        put_s(b, " kB\n");
    }
    put_line(b, "Threads:\t", t->proc->threads);
    put_s(b, "CapInh:\t0000000000000000\nCapPrm:\t0000000000000000\nCapEff:\t0000000000000000\nSeccomp:\t0\n");
}

/* Linux'ta da argümanı bilinmeyen işlemin dosyası boştur. process_t argümanları saklamaz */
static void make_cmdline(text_t *b, const loc_t *l) { (void)b; (void)l; }

static void make_cgroup(text_t *b, const loc_t *l)    { (void)l; put_s(b, "0::/\n"); }
static void make_oom(text_t *b, const loc_t *l)       { (void)l; put_s(b, "0\n"); }

static void make_mountinfo(text_t *b, const loc_t *l) {
    const char *path;
    (void)l;
    for (uint32_t i = 0; vfs_get_mount_info(i, &path); i++)
        if (!kstrcmp(path, LINUXFS_ROOT)) put_s(b, "1 1 0:1 / / rw - ext2 none rw\n");
    put_s(b, "2 1 0:2 / /proc ro - proc proc ro\n3 1 0:3 / /dev rw - devtmpfs devtmpfs rw\n4 3 0:4 / /dev/shm rw - tmpfs tmpfs rw\n");
}

/* ── /proc ──────────────────────────────────────────────────────────────── */

static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile ("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}

/* Bit sırasıyla adlar; "-": adı yok */
static void put_flags(text_t *b, uint32_t bits, const char *names) {
    for (; *names; bits >>= 1) {
        uint32_t n = 0;
        while (names[n] && names[n] != ' ') n++;
        if ((bits & 1) && *names != '-') { put_s(b, " "); put(b, names, n); }
        names += n + (names[n] == ' ');
    }
}

static void make_cpuinfo(text_t *b, const loc_t *l) {
    uint32_t id[4], one[4], seven[4] = { 0 }, ext[4], more[4] = { 0 }, brand[13] = { 0 };
    (void)l;
    cpuid(0, id);
    cpuid(1, one);
    if (id[0] >= 7) cpuid(7, seven);
    cpuid(0x80000000u, ext);
    if (ext[0] >= 0x80000001u) cpuid(0x80000001u, more);
    for (uint32_t i = 0; ext[0] >= 0x80000004u && i < 3; i++) cpuid(0x80000002u + i, brand + i * 4);

    const uint32_t vendor[4] = { id[1], id[3], id[2], 0 };
    uint32_t family = one[0] >> 8 & 15, model = one[0] >> 4 & 15;
    if (family == 6 || family == 15) model |= one[0] >> 12 & 0xF0;
    if (family == 15) family += one[0] >> 20 & 0xFF;
    const char *name = (const char *)brand;
    while (*name == ' ') name++;

    /* Kernel açmadıysa program kullanamaz: AVX ailesi OSXSAVE'e, FSGSBASE CR4'e bağlı */
    uintptr_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    if (!(one[2] & 1u << 27)) {
        one[2]   &= ~(1u << 12 | 1u << 26 | 1u << 28 | 1u << 29);
        more[2]  &= ~(1u << 11 | 1u << 15 | 1u << 16);
        seven[1] &= ~(1u << 5 | 1u << 14 | 1u << 16);
    }
    if (!(cr4 & 1u << 16)) seven[1] &= ~1u;

    for (int i = 0; i < smp_cpu_online(); i++) {
        put_line(b, "processor\t: ", (uintptr_t)i);
        put_s(b, "vendor_id\t: ");      put_s(b, (const char *)vendor);
        put_line(b, "\ncpu family\t: ", family);
        put_line(b, "model\t\t: ", model);
        put_s(b, "model name\t: ");     put_s(b, *name ? name : "unknown");
        put_line(b, "\nstepping\t: ", one[0] & 15);
        put_s(b, "flags\t\t:");
        put_flags(b, one[3], "fpu vme de pse tsc msr pae mce cx8 apic - sep mtrr pge mca cmov pat pse36 pn clflush - dts acpi mmx fxsr sse sse2 ss ht tm ia64 pbe");
        put_flags(b, more[3], "- - - - - - - - - - - syscall - - - - - - - mp nx - mmxext - - fxsr_opt pdpe1gb rdtscp - lm 3dnowext 3dnow");
        put_flags(b, one[2], "pni pclmulqdq dtes64 monitor ds_cpl vmx smx est tm2 ssse3 cid sdbg fma cx16 xtpr pdcm - pcid dca sse4_1 sse4_2 x2apic movbe popcnt tsc_deadline_timer aes xsave - avx f16c rdrand hypervisor");
        put_flags(b, more[2], "lahf_lm cmp_legacy svm extapic cr8_legacy abm sse4a misalignsse 3dnowprefetch osvw ibs xop skinit wdt - lwp fma4");
        put_flags(b, seven[1], "fsgsbase tsc_adjust - bmi1 hle avx2 - smep bmi2 erms invpcid rtm - - mpx - avx512f - rdseed adx smap - - clflushopt clwb - - - - sha_ni");
        put_s(b, "\n\n");
    }
}

static uint32_t shm_pages(void);

static void make_meminfo(text_t *b, const loc_t *l) {
    (void)l;
    /* Takas alanı yoktur; Linux /dev/shm'i Cached'e de yazar */
    uint32_t files = filemap_pages();
    const struct { const char *name; uint32_t pages; } v[] = {
        { "MemTotal:       ", pmm_get_total_blocks() }, { "MemFree:        ", pmm_get_free_blocks() },
        { "MemAvailable:   ", vmm_pages_available() + files },  { "Buffers:        ", 0 }, { "Cached:         ", shm_pages() + files },
        { "SwapTotal:      ", 0 }, { "SwapFree:       ", 0 }, { "Shmem:          ", shm_pages() },
    };
    for (uint32_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        put_s(b, v[i].name);
        put_num(b, (uintptr_t)v[i].pages * (PMM_PAGE_SIZE / 1024), 10, 8);
        put_s(b, " kB\n");
    }
}

static void make_filesystems(text_t *b, const loc_t *l) { (void)l; put_s(b, "nodev\tproc\nnodev\ttmpfs\nnodev\tdevtmpfs\n\text2\n"); }

/* Açılış anı, 1970'ten beri saniye. Saat sonradan ayarlansa da değişmesin diye bir kez hesaplanır */
static uint32_t boot_time(void) {
    static uint32_t at;
    rtc_time_t t;
    if (at) return at;
    rtc_read_time(&t);
    uint32_t a = t.month < 3, y = t.year - a, m = t.month + 12u * a - 3;        /* yıl Mart'ta başlar: artık gün sonda */
    uint32_t days = 365 * y + y / 4 - y / 100 + y / 400 + (153 * m + 2) / 5 + t.day - 719469u;
    return at = days * 86400u + t.hour * 3600u + t.minute * 60u + t.second - timer_get_ticks() / KERNEL_HERTZ;
}

/* Görünen thread'ler: toplam, çalışan, en büyük işlem numarası */
static void count_tasks(uint32_t *all, uint32_t *run, uint32_t *last) {
    const task_t *head = task_get_list_head(), *t = head;
    *all = *run = *last = 0;
    if (t) do {
        if (visible(t)) {
            ++*all;
            *run += state_of(t) == 'R';
            if (t->pid > *last) *last = t->pid;
        }
        t = t->next;
    } while (t != head);
}

static void make_cpu_stat(text_t *b, const loc_t *l) {
    uint32_t all, run, last;
    (void)l;
    count_tasks(&all, &run, &last);
    put_s(b, "cpu  0 0 0 0 0 0 0 0 0 0\n");              /* süreler ölçülmüyor */
    for (int i = 0; i < smp_cpu_online(); i++) { put_s(b, "cpu"); put_u(b, (uintptr_t)i); put_s(b, " 0 0 0 0 0 0 0 0 0 0\n"); }
    put_line(b, "intr 0\nctxt 0\nbtime ", boot_time());
    put_line(b, "processes 0\nprocs_running ", run);
    put_s(b, "procs_blocked 0\n");
}

static void make_uptime(text_t *b, const loc_t *l) {
    uint32_t t = timer_get_ticks(), part = t % KERNEL_HERTZ * 100 / KERNEL_HERTZ;
    (void)l;
    put_u(b, t / KERNEL_HERTZ);
    put_s(b, part < 10 ? ".0" : ".");
    put_u(b, part);
    put_s(b, " 0.00\n");                                 /* boşta geçen süre ölçülmüyor */
}

static void make_loadavg(text_t *b, const loc_t *l) {
    uint32_t all, run, last;
    (void)l;
    count_tasks(&all, &run, &last);
    put_s(b, "0.00 0.00 0.00 ");                         /* yük ölçülmüyor */
    put_u(b, run);
    put_s(b, "/");
    put_u(b, all);
    put_line(b, " ", last);
}

static void make_version(text_t *b, const loc_t *l)   { (void)l; put_s(b, "Linux version " LINUXFS_RELEASE " (ZeruX " ZERUX_VERSION ") #1 ZeruX\n"); }
static void make_osrelease(text_t *b, const loc_t *l) { (void)l; put_s(b, LINUXFS_RELEASE "\n"); }
static void make_pid_max(text_t *b, const loc_t *l)   { (void)l; put_s(b, "4194304\n"); }
/* 2: RAM'den fazla söz verilmez (vmm_pages_available) */
static void make_overcommit(text_t *b, const loc_t *l) { (void)l; put_s(b, "2\n"); }

/* ── /dev ───────────────────────────────────────────────────────────────── */

static int32_t null_read(vfs_node_t *n, uint32_t off, uint32_t size, uint8_t *buf) { (void)n; (void)off; (void)size; (void)buf; return 0; }
static int32_t sink_write(vfs_node_t *n, uint32_t off, uint32_t size, const uint8_t *buf) { (void)n; (void)off; (void)buf; return (int32_t)size; }
static int32_t zero_read(vfs_node_t *n, uint32_t off, uint32_t size, uint8_t *buf) { (void)n; (void)off; kmemset(buf, 0, size); return (int32_t)size; }
static int32_t full_write(vfs_node_t *n, uint32_t off, uint32_t size, const uint8_t *buf) { (void)n; (void)off; (void)buf; return size ? -ZX_ENOSPC : 0; }

static int32_t random_read(vfs_node_t *n, uint32_t off, uint32_t size, uint8_t *buf) {
    (void)n; (void)off;
    random_wait();
    for (uint32_t done = 0; done < size; done += 256) random_bytes(buf + done, size - done < 256 ? size - done : 256);
    return (int32_t)size;
}
static int random_poll(vfs_node_t *n, short events) { (void)n; return events & (POLLOUT | (random_ready() ? POLLIN : 0)); }

static void node_close(vfs_node_t *n);
static vfs_node_ops_t g_null_ops   = { .read = null_read,   .write = sink_write, .close = node_close };
static vfs_node_ops_t g_zero_ops   = { .read = zero_read,   .write = sink_write, .close = node_close };
static vfs_node_ops_t g_full_ops   = { .read = zero_read,   .write = full_write, .close = node_close };
static vfs_node_ops_t g_random_ops = { .read = random_read, .write = sink_write, .close = node_close, .poll = random_poll };
static vfs_node_ops_t g_tty_ops    = { .close = node_close };      /* yalnızca stat: açılışı -ENXIO */

/* ── /dev/shm: adı olan memfd'ler ───────────────────────────────────────────
 * Her kullanıcı yalnızca kendi dosyalarını görür. Adın kendisi bir sahiptir: silinen dosya son
 * fd kapanana dek yaşar. */
#define SHM_USERS 16
static struct { char user[ZX_USER_MAX]; shm_quota_t q; } g_shm_users[SHM_USERS];      /* q.files 0: boş */
static shm_file_t *g_shm_files;
static uint32_t    g_shm_ino;
uint32_t           g_linuxfs_shm_pages;

static uint32_t shm_pages(void) {
    uint32_t n = 0;
    for (int i = 0; i < SHM_USERS; i++) n += g_shm_users[i].q.pages;
    return n;
}

static shm_file_t *shm_find(const char *name) {
    const char *u = me();
    for (shm_file_t *f = g_shm_files; f && u; f = f->next) if (!kstrcmp(f->user, u) && !kstrcmp(f->node->name, name)) return f;
    return NULL;
}

static int shm_add_nl(const char *name) {
    const char *u = me();
    uint32_t len = (uint32_t)kstrlen(name);
    if (!u) return -ZX_EPERM;
    if (!len || !kstrcmp(name, ".") || !kstrcmp(name, "..")) return -ZX_EINVAL;
    if (len >= VFS_MAX_NAME_LEN) return -ZX_ENAMETOOLONG;
    for (uint32_t i = 0; i < len; i++) if (name[i] == '/') return -ZX_EINVAL;
    if (shm_find(name)) return -ZX_EEXIST;

    int slot = -1;
    for (int i = 0; i < SHM_USERS; i++) {
        if (!g_shm_users[i].q.files) { if (slot < 0) slot = i; }
        else if (!kstrcmp(g_shm_users[i].user, u)) { slot = i; break; }
    }
    if (slot < 0 || g_shm_users[slot].q.files >= LINUXFS_SHM_FILES) return -ZX_ENOSPC;
    shm_file_t *f = kzalloc(sizeof(*f));
    vfs_node_t *n = f ? shm_new() : NULL;
    if (!n) { if (f) kfree(f); return -ZX_ENOMEM; }
    if (!g_shm_users[slot].q.files) kstrcpy(g_shm_users[slot].user, u);
    g_shm_users[slot].q.max = g_linuxfs_shm_pages ? g_linuxfs_shm_pages : pmm_get_total_blocks() / 4;
    shm_set_quota(n, &g_shm_users[slot].q);
    kstrcpy(n->name, name);
    n->inode = ++g_shm_ino;
    *f = (shm_file_t){ g_shm_files, n, g_shm_users[slot].user };
    g_shm_files = f;
    return 0;
}

static int shm_add(vfs_node_t *dir, const char *name) {
    (void)dir;
    uint32_t fl = irq_save();
    int r = shm_add_nl(name);
    irq_restore(fl);
    return r;
}

static int shm_remove(vfs_node_t *dir, const char *name) {
    (void)dir;
    uint32_t fl = irq_save();
    shm_file_t *f = shm_find(name), **at = &g_shm_files;
    if (f) {
        while (*at != f) at = &(*at)->next;
        *at = f->next;
        linuxfs_release(f->node);
        kfree(f);
    }
    irq_restore(fl);
    return f ? 0 : -ZX_ENOENT;
}

/* ── Tablo ──────────────────────────────────────────────────────────────── */

enum { R_ROOT, R_PID, R_TID, R_FD, R_SHM };              /* adı değişenler: step() verir */
static const row_t g_rows[] = {
    [R_ROOT] = { .dir = D_ROOT, .type = VFS_DIRECTORY, .mode = 0555, .name = "" },
    [R_PID]  = { .dir = D_PID,  .type = VFS_DIRECTORY, .mode = 0555, .name = "" },
    [R_TID]  = { .dir = D_TID,  .type = VFS_DIRECTORY, .mode = 0555, .name = "" },
    [R_FD]   = { .type = LINK, .mode = 0777, .name = "" },
    [R_SHM]  = { .type = VFS_FILE, .mode = 0600, .name = "" },

    { .in = D_ROOT, .dir = D_PROC, .type = VFS_DIRECTORY, .mode = 0555, .name = "proc" },
    { .in = D_ROOT, .dir = D_DEV,  .type = VFS_DIRECTORY, .mode = 0755, .name = "dev" },

    { .in = D_PROC, .type = LINK, .mode = 0777, .name = "self" },
#define TEXT(d, n, fn) { .in = d, .type = VFS_FILE, .mode = 0444, .name = n, .make = fn }
    TEXT(D_PROC, "cpuinfo",     make_cpuinfo),
    TEXT(D_PROC, "filesystems", make_filesystems),
    TEXT(D_PROC, "loadavg",     make_loadavg),
    TEXT(D_PROC, "meminfo",     make_meminfo),
    TEXT(D_PROC, "stat",        make_cpu_stat),
    TEXT(D_PROC, "uptime",      make_uptime),
    TEXT(D_PROC, "version",     make_version),
    { .in = D_PROC, .dir = D_SYS,    .type = VFS_DIRECTORY, .mode = 0555, .name = "sys" },
    { .in = D_SYS,  .dir = D_KERNEL, .type = VFS_DIRECTORY, .mode = 0555, .name = "kernel" },
    { .in = D_SYS,  .dir = D_VM,     .type = VFS_DIRECTORY, .mode = 0555, .name = "vm" },
    TEXT(D_KERNEL, "osrelease", make_osrelease),
    TEXT(D_KERNEL, "pid_max",   make_pid_max),
    TEXT(D_VM, "overcommit_memory", make_overcommit),

    TEXT(D_PID, "cgroup",        make_cgroup),
    TEXT(D_PID, "cmdline",       make_cmdline),
    TEXT(D_PID, "comm",          make_comm),
    { .in = D_PID, .type = LINK, .mode = 0777, .name = "cwd" },
    { .in = D_PID, .type = LINK, .mode = 0777, .name = "exe" },
    { .in = D_PID, .dir = D_FD,  .type = VFS_DIRECTORY, .mode = 0500, .name = "fd" },
    TEXT(D_PID, "maps",          make_maps),
    TEXT(D_PID, "mountinfo",     make_mountinfo),
    TEXT(D_PID, "oom_score_adj", make_oom),
    TEXT(D_PID, "stat",          make_stat),
    TEXT(D_PID, "statm",         make_statm),
    TEXT(D_PID, "status",        make_status),
    { .in = D_PID, .dir = D_TASK, .type = VFS_DIRECTORY, .mode = 0555, .name = "task" },
    TEXT(D_TID, "comm",   make_comm),
    TEXT(D_TID, "stat",   make_stat),
    TEXT(D_TID, "status", make_status),
#undef TEXT

    { .in = D_DEV, .type = LINK, .mode = 0777, .name = "fd",     .link = "/proc/self/fd" },
    { .in = D_DEV, .type = LINK, .mode = 0777, .name = "stdin",  .link = "/proc/self/fd/0" },
    { .in = D_DEV, .type = LINK, .mode = 0777, .name = "stdout", .link = "/proc/self/fd/1" },
    { .in = D_DEV, .type = LINK, .mode = 0777, .name = "stderr", .link = "/proc/self/fd/2" },
#define DEVICE(n, o, major, minor) { .in = D_DEV, .type = VFS_CHARDEVICE, .mode = 0666, .name = n, .ops = o, .rdev = (major) << 8 | (minor) }
    DEVICE("null",    &g_null_ops,   1, 3),
    DEVICE("zero",    &g_zero_ops,   1, 5),
    DEVICE("full",    &g_full_ops,   1, 7),
    DEVICE("random",  &g_random_ops, 1, 8),
    DEVICE("urandom", &g_random_ops, 1, 9),
    DEVICE("tty",     &g_tty_ops,    5, 0),
#undef DEVICE
    { .in = D_DEV, .dir = D_SHM, .type = VFS_DIRECTORY, .mode = 01777, .name = "shm" },
};
#define ROWS (sizeof(g_rows) / sizeof(g_rows[0]))

static const row_t *row_in(int dir, const char *name) {
    for (uint32_t i = 0; i < ROWS; i++) if (g_rows[i].in == dir && !kstrcmp(g_rows[i].name, name)) return &g_rows[i];
    return NULL;
}

static int parse_num(const char *s, uint32_t *out) {
    uint64_t v = 0;
    if (!*s || (*s == '0' && s[1])) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10 + (uint32_t)(*s - '0');
        if (v >> 32) return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

static int is_proc(const loc_t *l) { return l->row->dir == D_PID || l->row->dir == D_TASK || l->row->dir == D_FD || l->row->dir == D_TID; }

/* l dizinindeki name'e geçer; bağ izlenmez. 0 | -errno: l olduğu yerde kalır */
static int step(loc_t *l, const char *name) {
    uint32_t n, dir = l->row->dir;
    if (!dir) return l->row->type == LINK ? -ZX_ELOOP : -ZX_ENOTDIR;
    if (is_proc(l) && !(l->tid ? thread_of(l->pid, l->tid) : proc_of(l->pid))) return -ZX_ENOENT;      /* bitti */
    const row_t *row = row_in((int)dir, name);
    if (row) { l->row = row; return 0; }
    if (dir == D_SHM) {
        if (!(l->file = shm_find(name))) return -ZX_ENOENT;
        l->row = &g_rows[R_SHM];
        return 0;
    }
    if (!parse_num(name, &n)) return -ZX_ENOENT;
    if (dir == D_PROC && proc_of(n))              { l->pid = n; l->row = &g_rows[R_PID]; return 0; }
    if (dir == D_TASK && thread_of(l->pid, n))    { l->tid = n; l->row = &g_rows[R_TID]; return 0; }
    if (dir == D_FD && proc_fd(proc_of(l->pid)->proc, n) != TASK_FD_FREE) { l->fd = n; l->row = &g_rows[R_FD]; return 0; }
    return -ZX_ENOENT;
}

/* "self" ve "/dev/fd" dizin gibi de kullanılır. 0 | -errno */
static int follow(loc_t *l) {
    if (l->row->type != LINK || l->row->dir) return 0;
    int self = l->row->in == D_PROC, fds = l->row->in == D_DEV && !kstrcmp(l->row->name, "fd");
    if (!self && !fds) return 0;
    const task_t *t = task_get_current();
    if (!t || !proc_of(t->proc->pid)) return -ZX_ENOENT;
    l->pid = t->proc->pid;
    l->row = self ? &g_rows[R_PID] : row_in(D_PID, "fd");
    return 0;
}

/* path sadeleşmiş olmalı. *last: bulunamayan son parça (dizini bulunduysa), yoksa NULL */
static int resolve(const char *path, loc_t *l, const char **last) {
    char name[VFS_MAX_NAME_LEN];
    *l = (loc_t){ .row = &g_rows[R_ROOT] };
    *last = NULL;
    for (path++; *path; ) {
        const char *from = path;
        uint32_t n = 0;
        while (*path && *path != '/') name[n++] = *path++;      /* uzunluğu vfs_path_normalize sınar */
        name[n] = '\0';
        if (*path) path++;
        int r = follow(l);
        if (r == 0) r = step(l, name);
        if (r == -ZX_ENOENT && !*path) *last = from;
        if (r < 0) return r;
    }
    return l->row == &g_rows[R_ROOT] ? -ZX_ENOENT : 0;
}

static int find(const char *path, char clean[ZX_PATH_MAX], loc_t *l, const char **last) {
    if (!path || path[0] != '/') return -ZX_ENOENT;
    int r = vfs_path_normalize("/", path, clean, ZX_PATH_MAX);
    return r < 0 ? r : resolve(clean, l, last);
}

int linuxfs_owns(const char *path) {
    char clean[ZX_PATH_MAX];
    if (!path || path[0] != '/' || vfs_path_normalize("/", path, clean, sizeof(clean)) < 0) return 0;
    uint32_t n = !kstrncmp(clean, "/proc", 5) ? 5 : !kstrncmp(clean, "/dev", 4) ? 4 : 0;
    return n && (!clean[n] || clean[n] == '/');
}

/* ── Düğümler ───────────────────────────────────────────────────────────── */

typedef struct {
    vfs_node_t    node;              /* ilk alan */
    loc_t         at;
    text_t        text;              /* dosyanın içeriği; dizinde '\0' ile ayrılmış adlar */
    struct dirent ent;
} lnode_t;

static int mine(const vfs_node_t *n) { return n && n->ops && n->ops->close == node_close; }

static void node_close(vfs_node_t *n) {
    text_free(&((lnode_t *)n)->text);
    kfree(n);
}

static uint32_t inode_of(const loc_t *l) {
    if (l->row == &g_rows[R_SHM]) return l->file->node->inode;
    return (uint32_t)(l->row - g_rows) + ROWS * ((l->tid ? l->tid : l->pid) + (l->row == &g_rows[R_FD] ? (l->fd + 1) << 20 : 0));
}

/* İçerik düğüm kapanana dek sabittir: kesmeler açıkken de okunabilir */
static int32_t text_read(vfs_node_t *n, uint32_t off, uint32_t size, uint8_t *buf) {
    const text_t *t = &((lnode_t *)n)->text;
    if (off >= t->len) return 0;
    if (size > t->len - off) size = t->len - off;
    kmemcpy(buf, t->p + off, size);
    return (int32_t)size;
}

static void put_entry(text_t *b, uint32_t v) { put_u(b, v); put(b, "", 1); }

static void list_dir(text_t *b, const loc_t *l) {
    int dir = l->row->dir;
    const task_t *lead = is_proc(l) ? l->tid ? thread_of(l->pid, l->tid) : proc_of(l->pid) : NULL;
    if (is_proc(l) && !lead) return;
    for (uint32_t i = 0; i < ROWS; i++) if (g_rows[i].in == dir) put(b, g_rows[i].name, (uint32_t)kstrlen(g_rows[i].name) + 1);
    if (dir == D_FD) for (uint32_t i = 0; i < lead->proc->fd_cap; i++) if (proc_fd(lead->proc, i) != TASK_FD_FREE) put_entry(b, i);
    if (dir == D_SHM) for (shm_file_t *f = g_shm_files; f; f = f->next) if (me() && !kstrcmp(f->user, me())) put(b, f->node->name, (uint32_t)kstrlen(f->node->name) + 1);
    if (dir != D_PROC && dir != D_TASK) return;
    const task_t *head = task_get_list_head(), *t = head;
    do {
        if (dir == D_PROC ? t == t->proc->leader && visible(t) : t->proc == lead->proc) put_entry(b, t->pid);
        t = t->next;
    } while (t != head);
}

/* Liste 0. sırada alınır ve sonuna dek değişmez: gezerken fd kapatan program hiçbirini atlamaz */
static struct dirent *dir_read(vfs_node_t *n, uint32_t index) {
    lnode_t *x = (lnode_t *)n;
    uint32_t fl = irq_save(), at = 0;
    if (!index || !x->text.p) {
        text_free(&x->text);
        list_dir(&x->text, &x->at);
        if (x->text.bad) text_free(&x->text);
    }
    while (index && at < x->text.len) if (!x->text.p[at++]) index--;
    struct dirent *e = at < x->text.len ? &x->ent : NULL;
    if (e) {
        loc_t l = x->at;
        kstrcpy(e->name, x->text.p + at);
        e->ino = step(&l, e->name) == 0 ? inode_of(&l) : 1;      /* bu arada silindiyse 1: 0 "boş kayıt" demektir */
    }
    irq_restore(fl);
    return e;
}

static vfs_node_t *dir_find(vfs_node_t *n, const char *name);
static vfs_node_ops_t g_text_ops = { .read = text_read, .close = node_close };
static vfs_node_ops_t g_dir_ops  = { .readdir = dir_read, .finddir = dir_find, .close = node_close };
static vfs_node_ops_t g_shm_ops  = { .readdir = dir_read, .finddir = dir_find, .close = node_close, .create = shm_add, .unlink = shm_remove };

/* 0 | -errno */
static int make_node(loc_t *l, vfs_node_t **out) {
    const row_t *row;
    int r = follow(l);
    if (r < 0) return r;
    row = l->row;
    if (row->type == LINK) return -ZX_ELOOP;
    if (row == &g_rows[R_SHM]) {
        shm_ref(l->file->node);
        *out = l->file->node;
        return 0;
    }
    lnode_t *x = kzalloc(sizeof(*x));
    if (!x) return -ZX_ENOMEM;
    x->at = *l;
    x->node.flags = row->type;
    x->node.inode = inode_of(l);
    x->node.ops = row->ops ? row->ops : row->dir == D_SHM ? &g_shm_ops : row->dir ? &g_dir_ops : &g_text_ops;
    kstrcpy(x->node.name, row->name);
    if (row->make) row->make(&x->text, l);
    if (x->text.bad) { node_close(&x->node); return -ZX_ENOMEM; }
    *out = &x->node;
    return 0;
}

static vfs_node_t *dir_find(vfs_node_t *n, const char *name) {
    loc_t l = ((lnode_t *)n)->at;
    vfs_node_t *out = NULL;
    uint32_t fl = irq_save();
    int r = step(&l, name);
    if (r == 0) r = make_node(&l, &out);
    irq_restore(fl);
    if (r < 0) vfs_set_lookup_error(r);
    return out;
}

vfs_node_t *linuxfs_lookup(const char *path) {
    char clean[ZX_PATH_MAX];
    const char *last;
    vfs_node_t *out = NULL;
    loc_t l;
    uint32_t fl = irq_save();
    int r = find(path, clean, &l, &last);
    if (r == 0) r = make_node(&l, &out);
    irq_restore(fl);
    if (r < 0) vfs_set_lookup_error(r);
    return out;
}

void linuxfs_release(vfs_node_t *n) {
    uint32_t fl = irq_save();
    n->ops->close(n);
    irq_restore(fl);
}

static int32_t open_nl(const char *path, uint32_t flags) {
    char clean[ZX_PATH_MAX];
    const char *last;
    vfs_node_t *n;
    loc_t l;
    uint32_t acc = flags & ZX_O_ACCMODE;
    int r = find(path, clean, &l, &last), made = 0;
    if (r == -ZX_ENOENT && last && (flags & ZX_O_CREAT) && l.row->dir == D_SHM) {
        r = shm_add_nl(last);
        if (r == 0) r = step(&l, last);
        made = 1;
    }
    if (r == 0 && !made && (flags & ZX_O_CREAT) && (flags & ZX_O_EXCL)) r = -ZX_EEXIST;
    if (r == 0) r = follow(&l);
    if (r < 0) return r;
    if (l.row->dir && acc != ZX_O_RDONLY) return -ZX_EISDIR;
    if (acc != ZX_O_RDONLY && l.row->type != LINK && !(l.row->mode & 0222)) return -ZX_EACCES;
    if (l.row->ops == &g_tty_ops) return -ZX_ENXIO;      /* Linux programının denetleyen terminali yok */
    r = make_node(&l, &n);
    if (r < 0) return r;
    int32_t fd = vfs_alloc_fd(n, flags);
    if (fd < 0) {
        linuxfs_release(n);
        if (made) shm_remove(NULL, last);
        return -ZX_ENFILE;
    }
    if ((flags & ZX_O_TRUNC) && acc != ZX_O_RDONLY && shm_is(n)) shm_resize(n, 0);
    return fd;
}

int32_t linuxfs_open(const char *path, uint32_t flags) {
    uint32_t fl = irq_save();
    int32_t r = open_nl(path, flags);
    irq_restore(fl);
    return r;
}

int linuxfs_unlink(const char *path) {
    char clean[ZX_PATH_MAX];
    const char *last;
    loc_t l;
    uint32_t fl = irq_save();
    int r = find(path, clean, &l, &last);
    if (r == 0) r = l.row != &g_rows[R_SHM] ? -ZX_EPERM : shm_remove(NULL, l.file->node->name);
    irq_restore(fl);
    return r;
}

/* ── Bağlar ─────────────────────────────────────────────────────────────── */

static void put_path(text_t *b, const loc_t *l) {
    int in = l->row == &g_rows[R_PID] ? D_PROC : l->row == &g_rows[R_TID] ? D_TASK : l->row->in;
    put_s(b, in == D_DEV || in == D_SHM ? "/dev/" : in == D_ROOT ? "/" : "/proc/");
    if (in == D_PID || in == D_TASK || in == D_TID) { put_u(b, l->pid); put_s(b, "/"); }
    if (in == D_TASK || in == D_TID) put_s(b, "task/");
    if (in == D_TID) { put_u(b, l->tid); put_s(b, "/"); }
    if (in == D_SYS || in == D_KERNEL || in == D_VM) put_s(b, in == D_KERNEL ? "sys/kernel/" : in == D_VM ? "sys/vm/" : "sys/");
    if (l->row == &g_rows[R_PID] || l->row == &g_rows[R_TID]) put_u(b, l->tid ? l->tid : l->pid);
    else put_s(b, l->row->name);
}

/* Açık dosyanın yolu. ZeruX'ta diskteki dosyanın düğümü yolunu tutmaz: -ENOENT */
static int put_fd(text_t *b, int32_t kfd) {
    if (kfd == TASK_FD_CONSOLE_IN || kfd == TASK_FD_CONSOLE_OUT || kfd == TASK_FD_CONSOLE_ERR) { put_s(b, "/dev/console"); return 0; }
    const vfs_node_t *n = vfs_get_node(kfd);
    if (!n) return -ZX_ENOENT;
    const char *kind = vfs_node_type(n) == VFS_PIPE ? "pipe:[" : !vfs_node_type(n) && !kstrncmp(n->name, "socket", 6) ? "socket:[" : NULL;
    int chr = vfs_node_type(n) == VFS_CHARDEVICE;
    const char *disk = vfs_fd_path(kfd) ? shown(vfs_fd_path(kfd)) : NULL;
    if (mine(n)) put_path(b, &((const lnode_t *)n)->at);
    else if (shm_is(n)) {
        int named = 0;
        for (shm_file_t *f = g_shm_files; f; f = f->next) named |= f->node == n;
        put_s(b, n->inode ? "/dev/shm/" : "/memfd:");
        if (n->inode) put_s(b, n->name);
        if (!named) put_s(b, " (deleted)");
    }
    else if (kind) { put_s(b, kind); put_u(b, n->inode); put_s(b, "]"); }
    else if (chr && !kstrcmp(n->name, "epoll"))   put_s(b, "anon_inode:[eventpoll]");
    else if (chr && !kstrcmp(n->name, "eventfd")) put_s(b, "anon_inode:[eventfd]");
    else if (disk) put_s(b, disk);                       /* açılırken verilen yol: dosyanın adı sonra değişmiş olabilir */
    else return -ZX_ENOENT;
    return 0;
}

static int put_target(text_t *b, const loc_t *l) {
    if (l->row->type != LINK) return -ZX_EINVAL;
    if (l->row->link) { put_s(b, l->row->link); return 0; }
    if (l->row->in == D_PROC) {                          /* self */
        loc_t to = *l;
        int r = follow(&to);
        if (r == 0) put_u(b, to.pid);
        return r;
    }
    const process_t *p = proc_of(l->pid)->proc;
    if (l->row == &g_rows[R_FD]) return put_fd(b, proc_fd(p, l->fd));
    int exe = l->row->name[0] == 'e';
    const char *path = shown(exe ? p->app : p->cwd);
    put_s(b, path ? path : exe ? p->app : "/");          /* kökün dışından başlatılan program */
    return 0;
}

int linuxfs_readlink(const char *path, char out[ZX_PATH_MAX]) {
    char clean[ZX_PATH_MAX];
    const char *last;
    loc_t l;
    text_t b = { .p = out, .cap = ZX_PATH_MAX - 1, .fixed = 1 };
    uint32_t fl = irq_save();
    int r = find(path, clean, &l, &last);
    if (r == 0) r = put_target(&b, &l);
    irq_restore(fl);
    if (r < 0) return r;
    if (b.bad) return -ZX_ENAMETOOLONG;
    out[b.len] = '\0';
    return (int)b.len;
}

int linuxfs_fd(const char *path) {
    char clean[ZX_PATH_MAX];
    const char *last;
    loc_t l;
    uint32_t fl = irq_save();
    const task_t *t = task_get_current();
    int r = find(path, clean, &l, &last);
    if (r == 0 && l.row->link) r = resolve(l.row->link, &l, &last);      /* /dev/stdin */
    r = r == 0 && l.row == &g_rows[R_FD] && l.pid == t->proc->pid ? (int)l.fd : -1;
    irq_restore(fl);
    return r;
}

int linuxfs_stat(const vfs_node_t *n, struct zx_stat *st, uint32_t *uid, uint32_t *rdev) {
    const row_t *row = mine(n) ? ((const lnode_t *)n)->at.row : shm_is(n) && n->inode ? &g_rows[R_SHM] : NULL;
    if (!row) return -1;
    const loc_t *at = row == &g_rows[R_SHM] ? NULL : &((const lnode_t *)n)->at;
    uint32_t type = row->type == VFS_DIRECTORY ? ZX_S_IFDIR : row->type == VFS_CHARDEVICE ? ZX_S_IFCHR : ZX_S_IFREG;
    *st = (struct zx_stat){ .st_ino = n->inode, .st_mode = type | row->mode, .st_size = n->length, .st_nlink = 1 };      /* /proc dosyaları Linux'ta da 0 bayt görünür */
    *uid = !at || at->pid ? LINUXFS_UID : 0;
    *rdev = row->rdev;
    return 0;
}
