#include "zx_thread.h"
#include "../core/zx_error.h"

#define SYS_GETPID   2
#define SYS_YIELD    3
#define SYS_EXIT     5
#define SYS_SLEEP    4
#define SYS_THREAD   25 /* Expanded thread syscalls */

extern intptr_t syscall0(intptr_t sys_num);
extern intptr_t syscall1(intptr_t sys_num, intptr_t arg1);
extern intptr_t syscall4(intptr_t sys_num, intptr_t arg1, intptr_t arg2, intptr_t arg3, intptr_t arg4);

HANDLE CreateThread(ZX_THREAD_START_ROUTINE start_address, void* parameter, DWORD creation_flags, DWORD* thread_id) {
    int res = syscall4(SYS_THREAD, 0 /* action: create */, (uintptr_t)start_address, (uintptr_t)parameter, creation_flags);
    if (res < 0) {
        SetLastError((DWORD)(-res));
        return NULL_HANDLE;
    }
    if (thread_id) {
        *thread_id = (DWORD)res;
    }
    return (HANDLE)res;
}

void ExitThread(DWORD exit_code) {
    syscall1(SYS_EXIT, (int)exit_code);   /* tek thread'li işlem: thread'in sonu işlemin sonudur */
    while(1);
}

DWORD GetCurrentThreadId(void) {
    return (DWORD)syscall0(SYS_GETPID);   /* işlem başına tek thread: kimliği pid'dir */
}

HANDLE GetCurrentThread(void) {
    return (HANDLE)GetCurrentThreadId();
}

BOOL SuspendThread(HANDLE thread) {
    int res = syscall4(SYS_THREAD, 2 /* action: suspend */, (uint32_t)thread, 0, 0);
    if (res < 0) { SetLastError((DWORD)(-res)); return FALSE; }
    return TRUE;
}

BOOL ResumeThread(HANDLE thread) {
    int res = syscall4(SYS_THREAD, 3 /* action: resume */, (uint32_t)thread, 0, 0);
    if (res < 0) { SetLastError((DWORD)(-res)); return FALSE; }
    return TRUE;
}

void Sleep(DWORD ms) {
    syscall1(SYS_SLEEP, ms);
}

void YieldProcessor(void) {
    syscall0(SYS_YIELD);
}
