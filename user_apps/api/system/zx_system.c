#include "zx_time.h"
#include "zx_system.h"
#include "zx_env.h"
#include "../core/zx_error.h"

#define SYS_TIME    30
#define SYS_INFO    31
#define SYS_ENV     32

extern int syscall2(int sys_num, int arg1, int arg2);
extern int syscall1(int sys_num, int arg1);
extern int syscall0(int sys_num);

/* Time API */
DWORD GetTickCount(void) {
    return (DWORD)syscall1(SYS_TIME, 0 /* GET_TICK_COUNT */);
}

BOOL GetSystemTime(SYSTEMTIME *time) {
    int res = syscall2(SYS_TIME, 1 /* GET_SYSTEM_TIME */, (uint32_t)time);
    if (res < 0) { SetLastError((DWORD)(-res)); return FALSE; }
    return TRUE;
}

BOOL GetLocalTime(SYSTEMTIME *time) {
    return GetSystemTime(time); /* Simdilik ayni */
}

/* System API */
BOOL GetSystemInfo(SYSTEM_INFO *info) {
    int res = syscall2(SYS_INFO, 0 /* GET_SYS_INFO */, (uint32_t)info);
    if (res < 0) { SetLastError((DWORD)(-res)); return FALSE; }
    return TRUE;
}

/* Environment API — POSIX libc üzerine ince katman (ortam libc'de: environ) */
extern char *getenv(const char *name);
extern int   setenv(const char *name, const char *value, int overwrite);
extern int   unsetenv(const char *name);
extern char *getcwd(char *buf, int size);
extern int   chdir(const char *path);

LPCSTR GetEnvironmentVariable(LPCSTR name) {
    return getenv(name);
}
BOOL SetEnvironmentVariable(LPCSTR name, LPCSTR value) {
    int r = value ? setenv(name, value, 1) : unsetenv(name);
    if (r < 0) { SetLastError(ZX_ERROR_INVALID_PARAMETER); return FALSE; }
    return TRUE;
}
LPCSTR GetCurrentDirectory(void) {
    static char cwd[256];
    if (!getcwd(cwd, sizeof(cwd))) return "/";
    return cwd;
}
BOOL SetCurrentDirectory(LPCSTR path) {
    if (chdir(path) < 0) { SetLastError(ZX_ERROR_INVALID_PARAMETER); return FALSE; }
    return TRUE;
}
LPCSTR GetCommandLine(void) {
    return "";
}
