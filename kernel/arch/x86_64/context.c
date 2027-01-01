/* =============================================================================
 * ZeruX OS — Görevlerin ve diğer çekirdeklerin ilk çerçevesi (x86_64)
 * File: kernel/arch/x86_64/context.c
 * ============================================================================= */
#include "arch.h"
#include "cpu.h"
#include "gdt.h"
#include "vmm.h"

/* arch_switch'in geri yüklediği sıra */
typedef struct { uint64_t r15, r14, r13, r12, rbx, rbp, rflags, rip; } frame_t;

extern void fork_return(void);
extern void enter_usermode_asm(void);                 /* entry_asm.asm: yığındaki iretq çerçevesiyle halka 3'e iner */

static uintptr_t frame(uintptr_t sp, uintptr_t ip) {
    sp -= sizeof(frame_t);
    *(frame_t *)sp = (frame_t){ .rflags = 0x202, .rip = ip };                /* IF açık */
    return sp;
}

uintptr_t arch_thread_frame(uintptr_t stack_top, void (*entry)(void), void (*on_return)(void)) {
    uint64_t *sp = (uint64_t *)(stack_top & ~(uintptr_t)15);
    *--sp = (uintptr_t)on_return;                                            /* işlev girişindeki hizalama */
    return frame((uintptr_t)sp, (uintptr_t)entry);
}

uintptr_t arch_user_frame(uintptr_t stack_top, uintptr_t entry, uintptr_t user_sp) {
    uint64_t *sp = (uint64_t *)(stack_top & ~(uintptr_t)15);
    *--sp = GDT_USER_DATA_SEL | 3;
    *--sp = user_sp;
    *--sp = 0x202;
    *--sp = GDT_USER_CODE_SEL | 3;
    *--sp = entry;
    return frame((uintptr_t)sp, (uintptr_t)enter_usermode_asm);
}

/* Görev, regs'teki yerden ama sonucu 0 olarak sürer */
uintptr_t arch_fork_frame(uintptr_t stack_top, const registers_t *regs, uintptr_t user_sp) {
    registers_t *r = (registers_t *)(stack_top & ~(uintptr_t)15) - 1;
    *r = *regs;
    r->rax = 0;
    r->rsp = user_sp;
    return frame((uintptr_t)r, (uintptr_t)fork_return);
}

void arch_fpu_init(void) {
    static const struct { uint16_t fcw, fsw, ftw, fop; uint64_t rip, rdp; uint32_t mxcsr, mask; uint8_t regs[480]; }
        __attribute__((aligned(16))) clean = { .fcw = 0x37F, .mxcsr = 0x1F80 };
    _Static_assert(sizeof(clean) == 512, "fxsave alani");
    __asm__ volatile ("fxrstor64 %0" : : "m"(clean));
}

/* ── Diğer çekirdekler ──────────────────────────────────────────────────── */

#define AP_TRAMP_PHYS 0x6000u            /* smp_asm.asm: AP_BASE */
#define MSR_EFER      0xC0000080u
extern uint8_t ap_tramp_start[], ap_tramp_params[], ap_tramp_end[];

uint32_t arch_ap_prepare(uintptr_t stack_top, void (*entry)(void)) {
    volatile uint8_t *dst = (volatile uint8_t *)AP_TRAMP_PHYS;
    for (uint32_t i = 0; i < (uint32_t)(ap_tramp_end - ap_tramp_start); i++) dst[i] = ap_tramp_start[i];

    volatile uint64_t *param = (volatile uint64_t *)(uintptr_t)(AP_TRAMP_PHYS + (uint32_t)(ap_tramp_params - ap_tramp_start));
    uint64_t cr4;
    uint32_t lo, hi;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(MSR_EFER));
    param[0] = (uintptr_t)vmm_get_kernel_page_directory();
    param[1] = cr4;
    param[2] = cpu_read_cr0();
    param[3] = lo & 0x900u;                                                  /* LME ve NXE */
    param[4] = (stack_top & ~(uintptr_t)15) - 8;
    param[5] = (uintptr_t)entry;
    __sync_synchronize();
    return AP_TRAMP_PHYS >> 12;
}
