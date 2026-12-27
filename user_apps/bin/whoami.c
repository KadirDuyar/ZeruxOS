/* whoami — bu işlemin kullanıcısı (kernel'den sorulur, $USER'dan değil) */
#include "stdio.h"
#include "syscall.h"

int main(void) {
    char ad[ZX_USER_MAX];
    if (sec_user(ad, sizeof(ad)) < 0) return 1;
    printf("%s\n", ad);
    return 0;
}
