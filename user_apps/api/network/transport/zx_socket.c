#include "zx_socket.h"
#include "../../core/zx_error.h"
#include "../../core/zx_handle.h"

#define SYS_WRITE   1
#define SYS_READ    9   /* ZX_SYS_READ */
#define SYS_SOCKET  14
#define SYS_CONNECT 18

extern intptr_t syscall3(intptr_t sys_num, intptr_t arg1, intptr_t arg2, intptr_t arg3);
extern intptr_t syscall1(intptr_t sys_num, intptr_t arg1);

static WORD host_to_net_short(WORD v) { return (WORD)((v >> 8) | (v << 8)); }

/* "192.168.1.10" -> ağ bayt sırası. Dönüş: 0 | -1 (geçersiz) */
static int parse_ip(const char *s, DWORD *out) {
    BYTE part[4];
    if (!s) return -1;
    for (int i = 0; i < 4; i++) {
        int v = 0, digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { v = v * 10 + (*s++ - '0'); digits++; }
        if (!digits || v > 255) return -1;
        if (*s != (i < 3 ? '.' : '\0')) return -1;
        s++;
        part[i] = (BYTE)v;
    }
    *out = (DWORD)part[0] | ((DWORD)part[1] << 8) | ((DWORD)part[2] << 16) | ((DWORD)part[3] << 24);
    return 0;
}

HANDLE SocketCreate(DWORD socket_type) {
    int domain = 2; /* AF_INET */
    int type = 1;   /* SOCK_STREAM (TCP default) */
    
    if (socket_type == ZX_SOCKET_UDP) type = 2; /* SOCK_DGRAM */
    
    int res = syscall3(SYS_SOCKET, domain, type, 0);
    if (res < 0) { SetLastError((DWORD)(-res)); return NULL_HANDLE; }
    
    /* İleride Handle Manager'a gececek. Simdilik dogrudan fd id'si dönüyor. */
    return (HANDLE)res; 
}

BOOL SocketConnect(HANDLE socket, LPCSTR ip, WORD port) {
    /* sockaddr_in (16 byte) */
    struct {
        WORD sin_family;
        WORD sin_port;
        DWORD sin_addr;
        char sin_zero[8];
    } addr;
    
    addr.sin_family = 2; /* AF_INET */
    addr.sin_port = host_to_net_short(port);
    if (parse_ip(ip, &addr.sin_addr) < 0) { SetLastError(ZX_ERROR_INVALID_PARAMETER); return FALSE; }
    for (int i = 0; i < 8; i++) addr.sin_zero[i] = 0;
    
    int res = syscall3(SYS_CONNECT, (uint32_t)socket, (uintptr_t)&addr, 16);
    if (res < 0) { SetLastError((DWORD)(-res)); return FALSE; }
    return TRUE;
}

BOOL SocketSend(HANDLE socket, const void* data, DWORD size, DWORD* bytes_sent) {
    int res = syscall3(SYS_WRITE, (uint32_t)socket, (uintptr_t)data, size);
    if (res < 0) { SetLastError((DWORD)(-res)); return FALSE; }
    if (bytes_sent) *bytes_sent = (DWORD)res;
    return TRUE;
}

BOOL SocketRecv(HANDLE socket, void* buffer, DWORD size, DWORD* bytes_received) {
    int res = syscall3(SYS_READ, (uint32_t)socket, (uintptr_t)buffer, size);
    if (res < 0) { SetLastError((DWORD)(-res)); return FALSE; }
    if (bytes_received) *bytes_received = (DWORD)res;
    return TRUE;
}

BOOL SocketClose(HANDLE socket) {
    return CloseHandle(socket);
}
