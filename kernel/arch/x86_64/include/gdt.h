/* ZeruX OS — GDT (x86_64): uzun kipte yalnızca halka, kod türü ve TSS'in yeri için gereklidir */
#ifndef GDT_H
#define GDT_H

#include <stdint.h>

#define GDT_KERNEL_CODE_SEL 0x08
#define GDT_KERNEL_DATA_SEL 0x10
#define GDT_USER_CODE_SEL   0x18        /* RPL 3 ile 0x1B */
#define GDT_USER_DATA_SEL   0x20        /* RPL 3 ile 0x23 */
#define GDT_TSS_FIRST       0x28        /* çekirdek başına 16 bayt */

void gdt_init(void);
void gdt_load_cpu(int cpu);                /* hazır GDT'yi bu çekirdeğe yükler (TSS'siz) */
void gdt_set_tss(int cpu, uintptr_t base, uint32_t size);

#endif
