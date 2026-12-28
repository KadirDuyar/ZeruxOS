/* =============================================================================
 * ZeruX OS — Görevlerin ve diğer çekirdeklerin ilk çerçevesi
 * File: kernel/arch/x86/context.c
 * ============================================================================= */
#include "arch.h"
#include "cpu.h"
#include "vmm.h"

/* arch_switch'in geri yüklediği sıra: popad, popfd, ret */
typedef struct {
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t eflags, eip;
} frame_t;

extern void enter_usermode_asm(uint32_t entry, uint32_t user_sp);     /* usermode_asm.asm */

static uintptr_t frame(uintptr_t sp, uintptr_t ip) {
    sp -= sizeof(frame_t);
    frame_t *f = (frame_t *)sp;
    *f = (frame_t){ .ebp = sp, .esp = sp, .eflags = 0x202, .eip = ip };    /* IF açık */
    return sp;
}

uintptr_t arch_thread_frame(uintptr_t stack_top, void (*entry)(void), void (*on_return)(void)) {
    uint32_t *sp = (uint32_t *)stack_top;
    *--sp = (uint32_t)on_return;
    return frame((uintptr_t)sp, (uintptr_t)entry);
}

uintptr_t arch_user_frame(uintptr_t stack_top, uintptr_t entry, uintptr_t user_sp) {
    uint32_t *sp = (uint32_t *)stack_top;
    *--sp = user_sp;
    *--sp = entry;
    *--sp = 0;                                                       /* geri dönülmez */
    return frame((uintptr_t)sp, (uintptr_t)enter_usermode_asm);
}

/* ── Diğer çekirdekler ──────────────────────────────────────────────────── */

#define AP_TRAMP_PHYS 0x6000u            /* smp_asm.asm: AP_BASE */
extern uint8_t ap_tramp_start[], ap_tramp_params[], ap_tramp_end[];

uint32_t arch_ap_prepare(uintptr_t stack_top, void (*entry)(void)) {
    volatile uint8_t *dst = (volatile uint8_t *)AP_TRAMP_PHYS;
    for (uint32_t i = 0; i < (uint32_t)(ap_tramp_end - ap_tramp_start); i++) dst[i] = ap_tramp_start[i];

    volatile uint32_t *param = (volatile uint32_t *)(AP_TRAMP_PHYS + (uint32_t)(ap_tramp_params - ap_tramp_start));
    uint32_t cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    param[0] = (uint32_t)vmm_get_kernel_page_directory();
    param[1] = cr4;
    param[2] = cpu_read_cr0();
    param[3] = stack_top & ~15u;
    param[4] = (uint32_t)entry;
    __sync_synchronize();
    return AP_TRAMP_PHYS >> 12;
}
