/* =============================================================================
 * host — alan adını IPv4 adresine çevirir
 * =============================================================================
 * Kullanım:  host <ad> [sunucu[:port]]     sunucu verilmezse DHCP'nin verdiği
 */
#include "net.h"
#include "lang.h"
#include "stdio.h"
#include "string.h"
#include <errno.h>

int main(int argc, char **argv) {
    char text[NET_IP_TEXT], server_text[32];
    uint32_t addr, server;
    int r;
    if (argc < 2 || argc > 3) {
        dprintf(STDERR, tr("usage: host <name> [server[:port]]\n"));
        return 2;
    }
    if (argc == 3) {
        int port = DNS_PORT;
        strncpy(server_text, argv[2], sizeof(server_text));
        char *colon = strchr(server_text, ':');
        if (colon) { *colon = '\0'; port = atoi(colon + 1); }
        if (net_parse_ip(server_text, &server) < 0 || port < 1 || port > 65535) {
            dprintf(STDERR, tr("host: invalid server: %s\n"), argv[2]);
            return 2;
        }
        r = dns_query(argv[1], server, port, 2000, &addr);
    } else {
        r = net_resolve(argv[1], &addr);
    }
    if (r < 0) {
        dprintf(STDERR, "host: %s: %s\n", argv[1], errno == ENOENT ? tr("not found") : strerror(errno));
        return 1;
    }
    printf("%s has address %s\n", argv[1], net_format_ip(addr, text));
    return 0;
}
