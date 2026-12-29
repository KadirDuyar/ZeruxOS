/* =============================================================================
 * ZeruX OS — GDT (x86_64)
 * File: kernel/arch/x86_64/gdt.c
 * ============================================================================= */
#include "gdt.h"
#include "klog.h"
#include "smp.h"
#include "tss.h"

#define FIXED (GDT_TSS_FIRST / 8)
static uint64_t g_gdt[FIXED + 2 * SMP_MAX_CPUS] = {
    0,
    0x00AF9A000000FFFFull,              /* kernel kodu (L = 1: 64 bit) */
    0x00CF92000000FFFFull,              /* kernel verisi */
    0x00AFFA000000FFFFull,              /* kullanıcı kodu */
    0x00CFF2000000FFFFull,              /* kullanıcı verisi */
};

void gdt_set_tss(int cpu, uintptr_t base, uint32_t size) {
    uint64_t *d = &g_gdt[FIXED + 2 * cpu];
    d[0] = (uint64_t)(size - 1) | (uint64_t)(base & 0xFFFFFFu) << 16 | 0x89ull << 40 | (uint64_t)((base >> 24) & 0xFFu) << 56;
    d[1] = (uint64_t)base >> 32;
}

int smp_cpu_index(void) {
    uint32_t tr;
    __asm__ volatile ("str %0" : "=r"(tr));
    return tr < GDT_TSS_FIRST ? 0 : (int)((tr - GDT_TSS_FIRST) / 16);        /* TSS yüklenmeden önce 0 */
}

void gdt_load_cpu(int cpu) {
    (void)cpu;                                                               /* tablo ortak, yalnızca TSS girdisi ayrıdır */
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) ptr = { sizeof(g_gdt) - 1, (uintptr_t)g_gdt };
    uint64_t t;
    __asm__ volatile (
        "lgdt %1\n"
        "pushq %2\n"
        "leaq 1f(%%rip), %0\n"
        "pushq %0\n"
        "lretq\n"
        "1: movl %3, %%ds\n" "movl %3, %%es\n" "movl %3, %%ss\n"
        "movl %4, %%fs\n" "movl %4, %%gs\n"         /* boş seçici: ring 3'te yalnızca FS tabanı geçerlidir */
        : "=&r"(t) : "m"(ptr), "i"(GDT_KERNEL_CODE_SEL), "r"(GDT_KERNEL_DATA_SEL), "r"(0) : "memory");
}

void gdt_init(void) {
    gdt_load_cpu(0);
    tss_init();
    kdbg("cpu", "GDT: 64-bit segments, TSS at 0x%x", GDT_TSS_FIRST);
}
