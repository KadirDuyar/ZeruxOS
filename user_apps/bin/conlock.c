/* =============================================================================
 * conlock — seri konsolun kilidi
 * =============================================================================
 * Kernel konsolu, cfg/console.cfg "LOCK=1" ise komut kabul etmeden önce bunu çalıştırır ve yalnızca
 * çıkış kodu 0 olursa açılır. Parola system'indir. Ayar bu sırada kapatılırsa Enter yeter.
 */
#include "hesap.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

int main(void) {
    char pass[HESAP_PASS_MAX];
    for (;;) {
        if (hesap_ask("Konsol kilitli. system parolasi: ", pass) < 0) { sleep(1000); continue; }
        if (console_lock() == 0 || !hesap_has_password(HESAP_SYSTEM)) return 0;
        int r = hesap_try(HESAP_SYSTEM, pass);
        memset(pass, 0, sizeof(pass));
        if (r == 1) return 0;
        sleep(1000);
        if (r < 0) printf("Cok fazla deneme; %d saniye bekleyin.\n", -r);
        else       printf("Parola yanlis.\n");
    }
}
