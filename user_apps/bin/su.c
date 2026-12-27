/* su — system terminali açar ("sudo -s"). Parolayı ve yetkiyi sudo denetler; bu programın hiçbir gücü yoktur. */
#include "errno.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

int main(int argc, char **argv) {
    const char *av[] = { "sudo", "-s", 0 };
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "system"))) { printf(tr("Usage: su [system]. To switch to another account, sign out.\n")); return 2; }
    execv("/disk/fat0/bin/sudo.elf", av);
    printf("su: %s\n", strerror(errno));
    return 1;
}
