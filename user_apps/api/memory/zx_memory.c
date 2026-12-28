#include "zx_memory.h"
#include "../core/zx_error.h"

#define SYS_VIRTUAL_ALLOC   21
#define SYS_VIRTUAL_FREE    22
#define SYS_VIRTUAL_PROTECT 23

extern intptr_t syscall3(intptr_t sys_num, intptr_t arg1, intptr_t arg2, intptr_t arg3);

void* VirtualAlloc(void* addr, uint32_t size, DWORD alloc_type, DWORD protect) {
    if (size == 0) {
        SetLastError(ZX_ERROR_INVALID_PARAMETER);
        return NULL;
    }

    uint32_t flags = (alloc_type << 16) | (protect & 0xFFFF);
    intptr_t res = syscall3(SYS_VIRTUAL_ALLOC, (uintptr_t)addr, size, flags);
    if (res < 0) {
        SetLastError((DWORD)(-res));
        return NULL;
    }
    
    return (void*)(uintptr_t)res;
}

BOOL VirtualFree(void* addr, uint32_t size, DWORD free_type) {
    if (!addr) {
        SetLastError(ZX_ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    int res = syscall3(SYS_VIRTUAL_FREE, (uintptr_t)addr, size, free_type);
    if (res < 0) {
        SetLastError((DWORD)(-res));
        return FALSE;
    }
    
    return TRUE;
}

BOOL VirtualProtect(void* addr, uint32_t size, DWORD new_protect, DWORD* old_protect) {
    /* Pack new_protect and old_protect_ptr? old_protect is a pointer.
       We can pass addr, size, and a struct pointer.
       For now, just pass new_protect and ignore old_protect on kernel side. */
    int res = syscall3(SYS_VIRTUAL_PROTECT, (uintptr_t)addr, size, new_protect);
    if (res < 0) {
        SetLastError((DWORD)(-res));
        return FALSE;
    }
    if (old_protect) *old_protect = ZX_MEM_READWRITE; /* Fake old protect */
    return TRUE;
}
