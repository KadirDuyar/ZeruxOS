/* =============================================================================
 * ZeruX OS — IDT (x86_64)
 * File: kernel/arch/x86_64/idt.c
 * ============================================================================= */
#include "idt.h"
#include "klog.h"

typedef struct {
    uint16_t low, selector;
    uint8_t  ist, flags;
    uint16_t mid;
    uint32_t high, reserved;
} __attribute__((packed)) gate_t;
_Static_assert(sizeof(gate_t) == 16, "IDT kapisi");

static gate_t g_idt[256];

void idt_set_gate(uint8_t num, uintptr_t base, uint16_t sel, uint8_t flags) {
    g_idt[num] = (gate_t){ .low = (uint16_t)base, .selector = sel, .flags = flags,
                           .mid = (uint16_t)(base >> 16), .high = (uint32_t)((uint64_t)base >> 32) };
}

void idt_set_ist(uint8_t num, uint8_t ist) { g_idt[num].ist = ist & 7; }

void idt_load_cpu(void) {
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) ptr = { sizeof(g_idt) - 1, (uintptr_t)g_idt };
    __asm__ volatile ("lidt %0" : : "m"(ptr));
}

void idt_init(void) {
    idt_load_cpu();
    kdbg("cpu", "IDT: 256 gates at %p", (void *)g_idt);
}
