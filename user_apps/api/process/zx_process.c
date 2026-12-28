#include "zx_process.h"
#include "../core/zx_error.h"

/* Mevcut/Yeni Syscall Numaralari */
#define SYS_GETPID      2
#define SYS_EXIT        5
#define SYS_SPAWN       6   /* ZX_SYS_SPAWN */
#define SYS_WAITPID     7   /* ZX_SYS_WAITPID */
#define SYS_PROCESS_EXT 24 /* Expanded process syscalls */

extern intptr_t syscall0(intptr_t sys_num);
extern intptr_t syscall1(intptr_t sys_num, intptr_t arg1);
extern intptr_t syscall2(intptr_t sys_num, intptr_t arg1, intptr_t arg2);
extern intptr_t syscall3(intptr_t sys_num, intptr_t arg1, intptr_t arg2, intptr_t arg3);

HANDLE CreateProcess(LPCSTR path, LPCSTR args) {
    /* Mevcut spawn() kernel'de PID donuyor. İleride Object Manager icinde HANDLE donecek.
       Simdilik pid'i donduren spawn syscall'unu kullaniyoruz, ancak Handle Manager aktif
       oldugunda bu syscall (veya kernel kodu) Process objesi olusturup handle donecek. */
    const char *argv[3];
    argv[0] = path;
    argv[1] = args;
    argv[2] = NULL;
    
    int res = syscall2(SYS_SPAWN, (uintptr_t)path, (uintptr_t)argv);
    if (res < 0) {
        SetLastError((DWORD)(-res));
        return NULL_HANDLE;
    }
    return (HANDLE)res; /* Gecici: Handle yerine pid donuluyor */
}

BOOL TerminateProcess(HANDLE process, int exit_code) {
    int res = syscall3(SYS_PROCESS_EXT, 1 /* action = terminate */, (uint32_t)process, exit_code);
    if (res < 0) {
        SetLastError((DWORD)(-res));
        return FALSE;
    }
    return TRUE;
}

DWORD GetCurrentProcessId(void) {
    return (DWORD)syscall0(SYS_GETPID);
}

HANDLE GetCurrentProcess(void) {
    /* Gecici: Kernel henuz GetCurrentProcess() handle donmuyor. */
    return (HANDLE)GetCurrentProcessId();
}

DWORD GetProcessId(HANDLE process) {
    /* Eger process objesi gercek bir Handle ise SYS_PROCESS_EXT ile ID istenir.
       Simdilik handle'in dogrudan pid oldugunu varsayiyoruz (gecis evresi). */
    return (DWORD)process;
}

BOOL WaitForProcess(HANDLE process) {
    int res = syscall1(SYS_WAITPID, (uint32_t)process);
    if (res < 0) {
        SetLastError(ZX_ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

void ExitProcess(int exit_code) {
    syscall1(SYS_EXIT, exit_code);
    while (1);
}
