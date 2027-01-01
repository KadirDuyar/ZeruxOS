/* ZeruX OS — TSS (x86_64): yalnızca yığın adreslerini tutar, görev geçişi yapmaz */
#ifndef TSS_H
#define TSS_H

#include <stdint.h>

#define TSS_IST_DOUBLE_FAULT 1
#define TSS_IST_NMI          2

void tss_init(void);
void tss_set_kernel_stack(int cpu, uintptr_t sp);        /* halka 3'ten gelen kesmenin yığını */
void tss_init_double_fault(uintptr_t cr3);      /* #DF ayrı yığınla: yığın taşsa bile rapor alınır */
void tss_load_ap(int cpu);

#endif
