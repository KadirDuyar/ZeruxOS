/* =============================================================================
 * eject — USB belleği güvenle çıkarır: bekleyen yazmalar iner, bellek ayrılır
 * =============================================================================
 *   eject                 tek bellek takılıysa onu çıkarır, birden çoksa listeler
 *   eject usb0            (ya da /disk/usb0)
 *   eject test            denetim (systest çağırır)
 *
 * Çıkış kodu: 0 çıkarıldı, EJECT_BUSY kullanımda, 1 başka hata.
 */
#include "apptest.h"
#include "errno.h"
#include "lang.h"
#include "string.h"
#include "syscall.h"
#include "sysinfo.h"

static int list(const int *n, int count) {
    printf("%s\n", count ? tr("Several USB drives are connected. Choose one:") : tr("No USB drive is connected."));
    for (int i = 0; i < count; i++) printf("  eject usb%d\n", n[i]);
    return 1;
}

static int eject(const char *name) {
    char path[ZX_PATH_MAX];
    if (strlen(name) > 32) { printf("eject: %s\n", strerror(ENAMETOOLONG)); return 1; }
    snprintf(path, sizeof(path), "%s%s", name[0] == '/' ? "" : "/disk/", name);
    int n = strlen(path);
    if (n > 1 && path[n - 1] == '/') path[n - 1] = '\0';
    if (strncmp(path, "/disk/usb", 9)) { printf(tr("eject: %s is not a USB drive\n"), path); return 1; }
    if (umount(path) == 0) { printf(tr("%s can be removed.\n"), path); return 0; }
    if (errno == EBUSY) { printf(tr("eject: %s is in use: close its open files\n"), path); return EJECT_BUSY; }
    printf("eject: %s: %s\n", path, errno == EINVAL ? tr("no such USB drive") : strerror(errno));
    return 1;
}

int main(int argc, char **argv) {
    int n[USB_DRIVES], count = usb_drives(n);
    char only[8];
    if (argc > 2) { printf(tr("usage: eject [usb0]\n")); return 1; }
    if (argc == 2 && !strcmp(argv[1], "test")) {
        app_check(eject("fat0") == 1 && eject("/disk/fat0") == 1 && eject("/") == 1, "eject: sistem diski cikarilamaz");
        app_check(eject("usb9") == 1 && eject("/disk/usb7/") == 1, "eject: takili olmayan bellek bildirilir");
        return g_apptest_fail != 0;
    }
    if (argc == 2) return eject(argv[1]);
    if (count != 1) return list(n, count);
    snprintf(only, sizeof(only), "usb%d", n[0]);
    return eject(only);
}
