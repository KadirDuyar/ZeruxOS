/* =============================================================================
 * ZeruX OS — User Mode (Ring 3) Transition Driver
 * File: kernel/arch/usermode.c
 * =============================================================================
 *
 * `enter_usermode` fonksiyonu `iret` stack hilesi ile işlemcinin ayrıcalık
 * seviyesini Ring 0 (Kernel) -> Ring 3 (User Mode) seviyesine düşürür.
 * =============================================================================
 */

#include "usermode.h"
#include "kheap.h"
#include "serial.h"
#include "cpu.h"

extern void enter_usermode_asm(uint32_t entry_point, uint32_t user_stack_top);

void enter_usermode(void (*entry_point)(void), uint32_t user_stack_top) {
    if (!entry_point || !user_stack_top) return;
    enter_usermode_asm((uint32_t)entry_point, user_stack_top);
}
