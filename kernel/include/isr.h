/* =============================================================================
 * ZeruX OS — Interrupt Service Routines (ISR) Header
 * File: kernel/include/isr.h
 * =============================================================================
 *
 * ISR'ler CPU'nun ürettiği istisnaları (Exceptions, Vektör 0–31) yakalayıp işleyen
 * alt seviye yazılım bileşenleridir.
 *
 * x86 CPU EXCEPTION LİSTESİ (Vektör 0–31):
 *   0: #DE  Divide-by-Zero Error
 *   1: #DB  Debug Exception
 *   2: NMI  Non-Maskable Interrupt
 *   3: #BP  Breakpoint Exception (int 3)
 *   4: #OF  Overflow Exception (into)
 *   5: #BR  BOUND Range Exceeded
 *   6: #UD  Invalid Opcode Exception (ud2)
 *   7: #NM  Device Not Available (No Math Coprocessor)
 *   8: #DF  Double Fault  (Error Code Pushed)
 *   9:      Coprocessor Segment Overrun
 *  10: #TS  Invalid TSS  (Error Code Pushed)
 *  11: #NP  Segment Not Present  (Error Code Pushed)
 *  12: #SS  Stack-Segment Fault  (Error Code Pushed)
 *  13: #GP  General Protection Fault  (Error Code Pushed)
 *  14: #PF  Page Fault  (Error Code Pushed + CR2 Linear Address)
 *  15:      Reserved
 *  16: #MF  x87 Floating-Point Exception
 *  17: #AC  Alignment Check Exception  (Error Code Pushed)
 *  18: #MC  Machine Check Exception
 *  19: #XM  SIMD Floating-Point Exception
 *  20: #VE  Virtualization Exception
 *  21–31:   Reserved by Intel
 * =============================================================================
 */

#ifndef ISR_H
#define ISR_H

#include "arch.h"      /* registers_t */
#include "task.h"

/* =============================================================================
 * Public ISR API Bildirimleri
 * =============================================================================
 */

/* 0–31 arası tüm CPU exception stub'larını IDT kapılarına kaydeder */
void isr_init(void);

/* Assembly stub'lar tarafından çağrılan ana C dispatcher */
void isr_handler(registers_t *regs);

/* UART'a yazılan hata raporu */
void isr_report(const char *kind, const char *reason, const registers_t *regs, const task_t *t);

/*
 * Birleşik Kernel Panic Handler:
 * Hata detaylarını seri porta yazar, VGA'da panik ekranı çizer ve CPU'yu durdurur.
 */
void kernel_panic(const char *reason, registers_t *regs);

#endif /* ISR_H */
