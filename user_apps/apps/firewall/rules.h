/* =============================================================================
 * ZeruX OS — Güvenlik Duvarı: kurallar ve sayaçlar
 * File: user_apps/apps/firewall/rules.h
 * =============================================================================
 */
#ifndef FW_RULES_H
#define FW_RULES_H

#define FW_MAX 64

typedef struct {
    int  id;                   /* kernel'deki yuva numarası */
    char text[128];            /* kernel'in yazdığı satır   */
} fw_line_t;

typedef struct {
    char     policy[8];        /* allow | drop */
    unsigned rules, in, out, dropped_in, dropped_out, logged;
} fw_status_t;

int              rules_refresh(void);              /* kural sayısı | -1 */
int              rules_count(void);
const fw_line_t *rules_at(int i);
int              rules_index(int id);              /* yoksa -1 */
int              rules_status(fw_status_t *st);    /* 0 | -1 */

/* "firewall <args>" komutunu çalıştırır; msg tek satırlık yanıt. 0 | -1 */
int              rules_command(const char *args, char *msg, int cap);

#endif /* FW_RULES_H */
