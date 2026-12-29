#ifndef _USER_FCNTL_H
#define _USER_FCNTL_H

/* POSIX adı; O_* bayrakları ve open() syscall.h'tedir. */
#include "syscall.h"

#define F_DUPFD         ZX_F_DUPFD
#define F_DUPFD_CLOEXEC ZX_F_DUPFD_CLOEXEC
#define F_GETFD         ZX_F_GETFD
#define F_SETFD         ZX_F_SETFD
#define F_GETFL         ZX_F_GETFL
#define F_SETFL         ZX_F_SETFL
#define FD_CLOEXEC      ZX_FD_CLOEXEC

int fcntl(int fd, int cmd, ...);

#endif
