/* =============================================================================
 * ZeruX OS — x87 durumunun görevler arasında ayrılması
 * File: kernel/arch/fpu.c
 * =============================================================================
 * Görev değişiminde yalnızca CR0.TS kurulur. Görev ilk x87 komutunda #NM alır;
 * eski sahibin yazmaçları o zaman kaydedilir. Ondalıklı sayı kullanmayan
 * görevler hiçbir bedel ödemez. Bu yalnızca ilk çekirdek içindir; ötekiler her devirde
 * tam kaydeder ve yükler (smp.c).
 */
#include "fpu.h"
#include "cpu.h"

static task_t *g_owner = NULL;      /* x87 yazmaçları kimin */

static void write_cr0(uint32_t v) { __asm__ volatile ("mov %0, %%cr0" : : "r"((uintptr_t)v) : "memory"); }

void fpu_on_switch(task_t *next) {
    uint32_t cr0 = cpu_read_cr0();
    uint32_t want = (next == g_owner) ? (cr0 & ~CR0_TS) : (cr0 | CR0_TS);
    if (want != cr0) write_cr0(want);
}

int fpu_handle_nm(void) {
    task_t *t = task_get_current();
    if (!t || !(cpu_read_cr0() & CR0_TS)) return 0;
    __asm__ volatile ("clts");
    if (g_owner == t) return 1;
    if (g_owner) {
        arch_fpu_save(g_owner->fpu);
        g_owner->fpu_used = 1;
    }
    if (t->fpu_used) arch_fpu_load(t->fpu);
    else             arch_fpu_init();
    g_owner = t;
    return 1;
}

void fpu_take_out(task_t *t) {
    if (g_owner != t) return;
    __asm__ volatile ("clts");
    arch_fpu_save(t->fpu);
    t->fpu_used = 1;
    g_owner = NULL;
    write_cr0(cpu_read_cr0() | CR0_TS);
}

void fpu_release(task_t *t) {
    uint32_t fl = irq_save();
    if (g_owner == t) g_owner = NULL;
    irq_restore(fl);
}

void fpu_reset(task_t *t) {
    uint32_t fl = irq_save();
    fpu_release(t);
    t->fpu_used = 0;
    fpu_on_switch(t);                /* sahibi yok: ilk x87 komutu yeniden #NM versin */
    irq_restore(fl);
}
