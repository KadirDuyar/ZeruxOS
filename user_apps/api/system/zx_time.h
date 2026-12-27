#ifndef _ZX_TIME_H
#define _ZX_TIME_H

#include "../core/zx_types.h"

typedef struct {
    WORD year;
    WORD month;
    WORD day;
    WORD hour;
    WORD minute;
    WORD second;
    WORD millisecond;
} SYSTEMTIME;

DWORD GetTickCount(void);   /* açılıştan beri geçen tick; 1 tick = 10 ms */
BOOL  GetSystemTime(SYSTEMTIME *time);
BOOL  GetLocalTime(SYSTEMTIME *time);
void  Sleep(DWORD ms); /* Already in zx_thread.h, duplicated here optionally or just re-include */

#endif /* _ZX_TIME_H */
