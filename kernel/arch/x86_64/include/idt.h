/* ZeruX OS — IDT (x86_64): 256 kapı, her biri 16 bayt */
#ifndef IDT_H
#define IDT_H

#include <stdint.h>

#define IDT_FLAGS_KERNEL_INT 0x8E       /* var, halka 0, kesme kapısı (IF kapanır) */
#define IDT_FLAGS_USER_INT   0xEE       /* aynısı, halka 3 de çağırabilir */

void idt_init(void);
void idt_load_cpu(void);
void idt_set_gate(uint8_t num, uintptr_t base, uint16_t sel, uint8_t flags);
void idt_set_ist(uint8_t num, uint8_t ist);     /* kapı TSS'teki ayrı yığını kullansın (1..7) */

#endif
