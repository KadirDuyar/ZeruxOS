/* hostname [AD] — makinenin adı; değiştirmek için: sudo hostname yeni-ad */
#include "stdio.h"
#include "lang.h"
#include "sysinfo.h"

int main(int argc, char **argv) {
    char ad[HOST_MAX];
    const char *bad = argc > 1 ? host_set(argv[1]) : 0;
    if (argc > 2 || bad) { printf("hostname: %s\n", bad ? bad : tr("usage: hostname [NAME]")); return 1; }
    host_name(ad);
    printf("%s\n", ad);
    return 0;
}
