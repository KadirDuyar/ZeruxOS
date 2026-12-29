#ifndef _USER_SYS_EVENTFD_H
#define _USER_SYS_EVENTFD_H

#include <stdint.h>
#include <zerux/abi.h>

#define EFD_SEMAPHORE ZX_EFD_SEMAPHORE
#define EFD_NONBLOCK  ZX_EFD_NONBLOCK
#define EFD_CLOEXEC   ZX_O_CLOEXEC

int eventfd(unsigned count, int flags);                   /* read/write: 8 baytlık sayı */

#endif
