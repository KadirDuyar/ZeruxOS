#ifndef _USER_ERRNO_H
#define _USER_ERRNO_H

#include <zerux/abi.h>

extern __thread int errno;      /* her thread'in kendisininki */

#define EPERM        ZX_EPERM
#define ENOENT       ZX_ENOENT
#define ESRCH        ZX_ESRCH
#define EINTR        ZX_EINTR
#define EIO          ZX_EIO
#define E2BIG        ZX_E2BIG
#define ENOEXEC      ZX_ENOEXEC
#define EBADF        ZX_EBADF
#define ECHILD       ZX_ECHILD
#define EAGAIN       ZX_EAGAIN
#define ENOMEM       ZX_ENOMEM
#define EACCES       ZX_EACCES
#define EFAULT       ZX_EFAULT
#define EBUSY        ZX_EBUSY
#define EEXIST       ZX_EEXIST
#define EXDEV        ZX_EXDEV
#define ENODEV       ZX_ENODEV
#define ENOTDIR      ZX_ENOTDIR
#define EISDIR       ZX_EISDIR
#define EINVAL       ZX_EINVAL
#define ENFILE       ZX_ENFILE
#define EMFILE       ZX_EMFILE
#define ENOSPC       ZX_ENOSPC
#define ESPIPE       ZX_ESPIPE
#define EROFS        ZX_EROFS
#define EPIPE        ZX_EPIPE
#define ERANGE       ZX_ERANGE
#define ENAMETOOLONG ZX_ENAMETOOLONG
#define ENOSYS       ZX_ENOSYS
#define ENOTEMPTY    ZX_ENOTEMPTY
#define EPROTO       ZX_EPROTO
#define EOVERFLOW    ZX_EOVERFLOW
#define EMSGSIZE     ZX_EMSGSIZE
#define EPROTONOSUPPORT ZX_EPROTONOSUPPORT
#define EOPNOTSUPP   ZX_EOPNOTSUPP
#define EADDRINUSE   ZX_EADDRINUSE
#define ENOPROTOOPT  ZX_ENOPROTOOPT
#define ECONNRESET   ZX_ECONNRESET
#define EISCONN      ZX_EISCONN
#define ENOTCONN     ZX_ENOTCONN
#define ETIMEDOUT    ZX_ETIMEDOUT
#define ECONNREFUSED ZX_ECONNREFUSED
#define EALREADY     ZX_EALREADY
#define EINPROGRESS  ZX_EINPROGRESS
#define EWOULDBLOCK  EAGAIN

#endif
