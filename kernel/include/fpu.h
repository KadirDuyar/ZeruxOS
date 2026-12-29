/* ZeruX OS — x87 durumunun görevler arasında ayrılması (tembel kayıt) */
#ifndef FPU_H
#define FPU_H
#include "task.h"
void fpu_on_switch(task_t *next);   /* görev değişiminde: CR0.TS'yi ayarla */
int  fpu_handle_nm(void);           /* #NM (vektör 7): durumu yükle. 1 = çözüldü */
void fpu_take_out(task_t *t);       /* görev başka çekirdeğe gidiyor: yazmaçları t->fpu'ya yazılır */
void fpu_release(task_t *t);        /* görev siliniyor */
void fpu_reset(task_t *t);          /* execve: yeni program temiz başlar (t = çalışan görev) */
#endif
