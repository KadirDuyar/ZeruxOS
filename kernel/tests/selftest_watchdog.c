/* =============================================================================
 * ZeruX OS — Bekçi testleri
 * File: kernel/tests/selftest_watchdog.c
 * =============================================================================
 * Gerçek kilitlenme burada denenmez: make test-fault FAULT=11 ve 12.
 */
#include "watchdog.h"
#include "smp.h"
#include "task.h"
#include <stdbool.h>
#include <stddef.h>

void selftest_watchdog(bool (*check)(bool cond, const char *what)) {
    int limit = 0;
    /* i3-540'ta beklenen biçim: bit 31 geçerli, 22:16 sınırın altındaki derece */
    check(thermal_decode(0x80000000u | (40u << 16), 105u << 16, &limit) == 65 && limit == 105, "sicaklik: sinirdan 40 derece asagi");
    check(thermal_decode(40u << 16, 105u << 16, &limit) == -1, "sicaklik: gecersiz okuma kullanilmaz");
    check(thermal_decode(0x80000000u | (30u << 16), 0, &limit) == 70 && limit == 100, "sicaklik: sinir yazilmamissa 100 sayilir");

    const char *why = NULL;
    check(watchdog_nmi(&why) == 0 && !why, "donanim NMI'si kilitlenme sayilmaz");

    int found = 0;
    static const char *const names[] = { "klogd", "flushd", "watchdogd" };
    task_t *h = task_get_list_head(), *t = h;
    do {
        for (int i = 0; i < 3; i++) {
            int k = 0;
            while (names[i][k] && t->name[k] == names[i][k]) k++;
            if (!names[i][k] && !t->name[k] && t->state != TASK_STATE_ZOMBIE) found |= 1 << i;
        }
        t = t->next;
    } while (t != h);
    check(found == 7, "klogd, flushd ve watchdogd calisiyor");
}
