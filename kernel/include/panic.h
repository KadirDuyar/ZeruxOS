/* =============================================================================
 * ZeruX OS — Panik ekranı
 * File: kernel/include/panic.h
 * =============================================================================
 * Siyah ekranda ":(", kısa açıklama ve hatanın yeri. Klavyenin üç ışığı (USB ve PS/2) yanıp söner.
 */
#ifndef PANIC_H
#define PANIC_H

#include "isr.h"
#include "task.h"

/* Panik anında disk okunamaz: dil önceden öğrenilir (açılışta cfg/lang.cfg, değişince "paniclang tr").
 * code "tr" ya da "en"; başkası etkisiz. Seçili dili döndürür */
const char *panic_language(const char *code);
void        panic_load_language(void);

/* Kesmeler kapalı çağrılır, dönmez. boot.cfg: panic_reboot=N -> N saniye sonra yeniden başlatır */
__attribute__((noreturn)) void panic_show(const char *reason, const registers_t *regs, const task_t *t, uintptr_t cr2);

#endif /* PANIC_H */
