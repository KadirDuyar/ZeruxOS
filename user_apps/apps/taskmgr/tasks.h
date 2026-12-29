/* =============================================================================
 * ZeruX OS — Görev Yöneticisi: görev listesi
 * File: user_apps/apps/taskmgr/tasks.h
 * =============================================================================
 */
#ifndef TM_TASKS_H
#define TM_TASKS_H

#define TM_MAX_TASKS 64

typedef struct {
    int  pid;
    char name[32];
    char state[16];
    char user[32];                              /* kernel görevinde boş */
} tm_task_t;

int              tasks_refresh(void);           /* görev sayısı; okunamazsa -1 */
int              tasks_count(void);
const tm_task_t *tasks_at(int i);               /* PID sırasıyla */
int              tasks_index(int pid);          /* yoksa -1 */
int              tasks_kill(int pid, char *err, int cap);   /* 0 | -1, err açıklama */
/* init servisleri ayakta tutar: sonlandırmak iki ayrı istek ister. 1: sonlandır, 0: önce uyar.
 * İkinci istek 0,5-10 sn sonra gelmeli; basılı tutulan tuş ya da çift tıklama onay sayılmaz. */
int              tasks_confirm(int pid, const char *name, int now_ms);
int              tasks_confirm_pending(int pid, int now_ms);
int              tasks_temperature(void);       /* işlemci, °C; algılayıcı yoksa -1 */
int              tasks_parse_temperature(const char *cpus);     /* /live/cpus metninden */
void             tasks_memory(char *out, int cap);          /* tek satır bellek özeti */

#endif /* TM_TASKS_H */
