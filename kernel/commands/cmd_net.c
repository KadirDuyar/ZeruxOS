/* =============================================================================
 * ZeruX OS — Network Shell Commands
 * File: kernel/commands/cmd_net.c
 * =============================================================================
 */

#include "shell_cmd.h"
#include "net.h"
#include "tcp.h"
#include "udp.h"
#include "socket.h"
#include "task.h"
#include "dhcp.h"
#include "dns.h"
#include "firewall.h"
#include "kheap.h"
#include "libc.h"

#define FTP_PORT 2121                /* denetim bağlantısı; user_apps/include/ftp_common.h */

int cmd_ifconfig(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    extern uint32_t g_local_ip;
    extern uint32_t g_subnet_mask;
    extern uint32_t g_gateway_ip;
    extern uint32_t g_dns_ip;

    uint8_t mac[6];
    net_get_mac(mac);
    uint32_t bcast = g_local_ip | ~g_subnet_mask;

    cmd_printf(out, max, "eth0: flags=4163<UP,BROADCAST,RUNNING,MULTICAST>  mtu 1500\n");
    cmd_printf(out, max, "        inet %d.%d.%d.%d  netmask %d.%d.%d.%d  broadcast %d.%d.%d.%d\n",
               (g_local_ip >> 24) & 0xFF, (g_local_ip >> 16) & 0xFF,
               (g_local_ip >> 8) & 0xFF, g_local_ip & 0xFF,
               (g_subnet_mask >> 24) & 0xFF, (g_subnet_mask >> 16) & 0xFF,
               (g_subnet_mask >> 8) & 0xFF, g_subnet_mask & 0xFF,
               (bcast >> 24) & 0xFF, (bcast >> 16) & 0xFF, (bcast >> 8) & 0xFF, bcast & 0xFF);
    cmd_printf(out, max, "        gateway %d.%d.%d.%d  dns %d.%d.%d.%d\n",
               (g_gateway_ip >> 24) & 0xFF, (g_gateway_ip >> 16) & 0xFF,
               (g_gateway_ip >> 8) & 0xFF, g_gateway_ip & 0xFF,
               (g_dns_ip >> 24) & 0xFF, (g_dns_ip >> 16) & 0xFF,
               (g_dns_ip >> 8) & 0xFF, g_dns_ip & 0xFF);
    cmd_printf(out, max, "        ether %02x:%02x:%02x:%02x:%02x:%02x  txqueuelen 1000  (Ethernet)\n\n",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return 0;
}

int cmd_dhcp(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    if (!net_uses_dhcp()) { cmd_printf(out, max, "dhcp: static address in use (" NET_CONFIG ")\n"); return -1; }
    cmd_printf(out, max, "[DHCP] Sending DHCP Discover broadcast...\n");
    dhcp_discover();
    return 0;
}

typedef struct { const uint8_t *ip; char *out; uint32_t max; } ping_out_t;

static void ping_line(void *ctx, const ping_reply_t *r) {
    const ping_out_t *p = ctx;
    if (!r->bytes) { cmd_printf(p->out, p->max, "Request timeout for icmp_seq=%u\n", r->seq); return; }
    cmd_printf(p->out, p->max, "%u bytes from %d.%d.%d.%d: icmp_seq=%u ttl=%u time=%u ms\n", r->bytes,
               p->ip[0], p->ip[1], p->ip[2], p->ip[3], r->seq, r->ttl, r->ms);
}

int cmd_ping(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) {
        cmd_printf(out, max, "Usage: ping <ip or hostname> [count]\n");
        return -1;
    }

    const char *target_str = argv[1];
    uint8_t ip[4];

    if (!net_parse_ip(target_str, ip)) {
        if (!dns_resolve(target_str, ip)) {
            cmd_printf(out, max, "ping: unknown host %s\n", target_str);
            return -1;
        }
    }

    cmd_printf(out, max, "PING %d.%d.%d.%d 56(84) bytes of data.\n", ip[0], ip[1], ip[2], ip[3]);

    /* Her zaman sınırlı: yanıt vermeyen bir adres konsolu kilitlemesin */
    uint32_t count = 4, n = 0, sent, received;
    if (argc > 2) {
        for (const char *p = argv[2]; *p >= '0' && *p <= '9' && n < 1000; p++) n = n * 10 + (uint32_t)(*p - '0');
        if (n > 0) count = n;
    }
    ping_out_t to = { ip, out, max };
    if (!net_ping(ip, count, &sent, &received, ping_line, &to)) {
        cmd_printf(out, max, "Destination Host Unreachable\n");
        return -1;
    }
    uint32_t loss = (sent && received < sent) ? (sent - received) * 100 / sent : 0;
    cmd_printf(out, max, "\n%u packets transmitted, %u received, %u%% packet loss\n", sent, received, loss);
    return received ? 0 : -1;
}

/* Metni doldurarak yazar: sütunlar hizalı kalsın */
static void print_col(char *out, uint32_t max, const char *s, int width) {
    int n = (int)kstrlen(s);
    cmd_printf(out, max, " %s", s);
    for (; n < width; n++) cmd_printf(out, max, " ");
}

static void print_endpoint(char *out, uint32_t max, uint32_t ip, uint16_t port) {
    char text[32] = "";
    if (!ip && !port) kstrcpy(text, "*");
    else if (!ip) cmd_printf(text, sizeof(text), "*:%u", port);
    else cmd_printf(text, sizeof(text), "%d.%d.%d.%d:%u", (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF, port);
    print_col(out, max, text, 21);
}

/* Soketi açık tutan program; birden çoksa en eskisi (servis, oturumdan önce başlar) */
static const task_t *socket_owner(int type, int index) {
    task_t *head = task_get_list_head(), *t = head;
    const task_t *found = NULL;
    if (t) do {
        for (uint32_t i = 0; task_is_process(t) && i < t->proc->fd_cap; i++) {
            int kind = 0;
            if (t->proc->fds[i] < 0 || socket_index(t->proc->fds[i], &kind) != index || kind != type) continue;
            if (!found || t->pid < found->pid) found = t;
        }
        t = t->next;
    } while (t != head);
    return found;
}

static const char *program_name(const task_t *t) {
    const char *name = t->proc->app;
    for (const char *p = t->proc->app; *p; p++) if (*p == '/') name = p + 1;
    return *name ? name : t->name;
}

static void print_owner(char *out, uint32_t max, int type, int index) {
    const task_t *t = socket_owner(type, index);
    if (t) cmd_printf(out, max, " %s/%u  %s", program_name(t), t->pid, t->proc->client[0] ? t->proc->client : t->proc->user);
    cmd_printf(out, max, "\n");
}

/* ss: dinleyen ve bağlı soketler, sahibi olan program ve kullanıcı */
int cmd_ss(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    static const char *const state[] = {
        "CLOSED", "LISTEN", "SYN_SENT", "SYN_RECV", "ESTABLISHED", "FIN_WAIT1", "FIN_WAIT2",
        "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT"
    };
    cmd_printf(out, max, "Net  State       Recv-Q Local address         Remote address        Program/pid  User\n");
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        const tcp_socket_t *s = &g_tcp_sockets[i];
        if (!s->active || s->state == TCP_STATE_CLOSED) continue;
        cmd_printf(out, max, "tcp ");
        print_col(out, max, (uint32_t)s->state < sizeof(state) / sizeof(state[0]) ? state[s->state] : "?", 11);
        cmd_printf(out, max, " %6u", (uint32_t)s->rx_len);
        print_endpoint(out, max, s->state == TCP_STATE_LISTEN ? 0 : g_local_ip, s->local_port);
        print_endpoint(out, max, s->remote_ip, s->remote_port);
        print_owner(out, max, SOCK_STREAM, i);
    }
    uint16_t port, peer_port;
    uint32_t peer;
    for (int i = 0; i < MAX_UDP_SOCKETS; i++) {
        if (!udp_sock_info(i, &port, &peer, &peer_port)) continue;
        cmd_printf(out, max, "udp  -                -");
        print_endpoint(out, max, 0, port);
        print_endpoint(out, max, peer, peer_port);
        print_owner(out, max, SOCK_DGRAM, i);
    }
    return 0;
}

/* who: bilgisayarın başındaki oturum ve uzaktan bağlananlar */
int cmd_who(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    cmd_printf(out, max, " User            Service      From\n");
    task_t *head = task_get_list_head(), *t = head;
    if (t) do {
        if (task_is_process(t) && !kstrcmp(program_name(t), "desktop.elf")) {
            print_col(out, max, t->proc->user, 15);
            print_col(out, max, "desktop", 12);
            cmd_printf(out, max, " this computer\n");
        }
        t = t->next;
    } while (t != head);
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        const tcp_socket_t *s = &g_tcp_sockets[i];
        const task_t *o = s->active && s->state == TCP_STATE_ESTABLISHED ? socket_owner(SOCK_STREAM, i) : NULL;
        if (!o) continue;
        const char *name = program_name(o);
        bool ftp = !kstrcmp(name, "ftpd.elf") && s->local_port == FTP_PORT;
        if (!ftp && kstrcmp(name, "telnetd.elf")) continue;
        print_col(out, max, o->proc->client[0] ? o->proc->client : "(signing in)", 15);
        print_col(out, max, ftp ? "ftp" : "telnet", 12);
        print_endpoint(out, max, s->remote_ip, s->remote_port);
        cmd_printf(out, max, "\n");
    }
    return 0;
}

int cmd_netstat(int argc, char **argv, char *out, uint32_t max) {
    cmd_ss(argc, argv, out, max);
    cmd_printf(out, max, "\nNetwork Statistics:\n");
    extern uint32_t g_net_rx_packets, g_net_rx_bytes, g_net_tx_packets, g_net_tx_bytes, g_net_rx_dropped;
    cmd_printf(out, max, "  RX packets: %u  bytes: %u  dropped: %u\n", g_net_rx_packets, g_net_rx_bytes, g_net_rx_dropped);
    cmd_printf(out, max, "  TX packets: %u  bytes: %u\n", g_net_tx_packets, g_net_tx_bytes);
    return 0;
}

int cmd_tcp(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 3) {
        cmd_printf(out, max, "Usage: tcp <ip> <port>\n");
        return -1;
    }

    uint8_t ip[4];
    if (!net_parse_ip(argv[1], ip)) {
        cmd_printf(out, max, "Invalid IP format.\n");
        return -1;
    }

    uint32_t target = (ip[0] << 24) | (ip[1] << 16) | (ip[2] << 8) | ip[3];
    uint16_t port = (uint16_t)katoi(argv[2]);

    int sock = tcp_socket_open();
    if (sock >= 0) {
        bool ok = tcp_connect(sock, target, port) == 0;
        tcp_close(sock);
        cmd_printf(out, max, "[TCP] %s:%u %s\n", argv[1], port, ok ? "acik (baglanti kuruldu)" : "baglanilamadi");
        return ok ? 0 : -1;
    }
    cmd_printf(out, max, "[TCP] Connect failed: No free sockets.\n");
    return -1;
}

int cmd_tcpdump(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    cmd_printf(out, max, "tcpdump: listening on eth0, capture size 1514 bytes\n");
    extern uint32_t g_pcap_head, g_pcap_count;
    extern pcap_packet_t g_pcap_buffer[];

    if (g_pcap_count == 0) {
        cmd_printf(out, max, "0 packets captured.\n");
    } else {
        uint32_t h = g_pcap_head;
        uint32_t dumped = 0;
        while (dumped < g_pcap_count && dumped < 10) {
            pcap_packet_t *p = &g_pcap_buffer[h];
            cmd_printf(out, max, "[%04u.%03u] IP packet, length %u\n    ",
                       p->timestamp_sec, p->timestamp_msec, p->len);
            for (uint32_t i = 0; i < 16 && i < p->len; i++) {
                cmd_printf(out, max, "%02x ", p->data[i]);
            }
            cmd_printf(out, max, "\n");
            h = (h + 1) % PCAP_MAX_PACKETS;
            dumped++;
        }
        cmd_printf(out, max, "\n%u packets total in ring buffer.\n", g_pcap_count);
    }
    return 0;
}

/* firewall add <ip[/bit]|any> [seçenekler, sırası önemsiz]. Tanınmayan sözcük hatadır:
 * yanlış yazılmış bir seçenek sessizce daha geniş bir kurala dönüşmesin. */
#define FW_ADD_USAGE "       firewall add <ip[/bits]|any> [drop|allow|log] [in|out|both] [any|icmp|tcp|udp]\n" \
                     "                    [port=N[-M]] [mac=AA:BB:CC:DD:EE:FF] [name=TEXT]\n"

/* "123" → 123; rakam yoksa veya sınır aşılırsa -1. *s okunan yerin sonuna ilerler */
static int32_t fw_num(const char **s, uint32_t limit) {
    uint32_t v = 0;
    const char *p = *s;
    if (*p < '0' || *p > '9') return -1;
    for (; *p >= '0' && *p <= '9'; p++) {
        v = v * 10 + (uint32_t)(*p - '0');
        if (v > limit) return -1;
    }
    *s = p;
    return (int32_t)v;
}

static bool fw_mac(const char *s, uint8_t mac[6]) {
    for (int i = 0; i < 6; i++) {
        uint32_t v = 0;
        for (int k = 0; k < 2; k++, s++) {
            char c = *s;
            if (c >= '0' && c <= '9')      v = v * 16 + (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v = v * 16 + (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v = v * 16 + (uint32_t)(c - 'A' + 10);
            else return false;
        }
        mac[i] = (uint8_t)v;
        if (*s != (i < 5 ? ':' : '\0')) return false;
        s++;
    }
    return true;
}

static int fw_cmd_add(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 3) { cmd_printf(out, max, "Usage:\n" FW_ADD_USAGE); return -1; }

    uint32_t ip = 0, mask = 0;
    if (kstrcmp(argv[2], "any") != 0) {
        const char *p = argv[2];
        for (int i = 0; i < 4; i++) {
            int32_t b = fw_num(&p, 255);
            if (b < 0 || (i < 3 && *p++ != '.')) goto bad_ip;
            ip = (ip << 8) | (uint32_t)b;
        }
        mask = 0xFFFFFFFFu;
        if (*p == '/') {
            p++;
            int32_t bits = fw_num(&p, 32);
            if (bits < 0) goto bad_ip;
            mask = bits ? 0xFFFFFFFFu << (32 - bits) : 0;
        }
        if (*p) goto bad_ip;
        ip &= mask;
    }

    static const struct { const char *w; uint8_t kind, val; } OPT[] = {
        { "drop", 0, FW_ACTION_DROP }, { "allow", 0, FW_ACTION_ALLOW }, { "log", 0, FW_ACTION_LOG },
        { "in", 1, FW_DIR_IN }, { "out", 1, FW_DIR_OUT }, { "both", 1, FW_DIR_BOTH },
        { "any", 2, 0 }, { "icmp", 2, 1 }, { "tcp", 2, 6 }, { "udp", 2, 17 },
    };
    uint8_t opt[3] = { FW_ACTION_DROP, FW_DIR_BOTH, 0 }, mac[6];
    bool has_mac = false;
    int32_t pmin = 0, pmax = 0;
    const char *name = "rule";
    for (int a = 3; a < argc; a++) {
        const char *s = argv[a];
        bool ok = false;
        for (uint32_t i = 0; i < sizeof(OPT) / sizeof(OPT[0]); i++)
            if (kstrcmp(s, OPT[i].w) == 0) { opt[OPT[i].kind] = OPT[i].val; ok = true; }
        if (kstrncmp(s, "port=", 5) == 0) {
            s += 5;
            pmin = pmax = fw_num(&s, 65535);
            if (*s == '-') { s++; pmax = fw_num(&s, 65535); }
            ok = pmin > 0 && pmax >= pmin && *s == '\0';
        } else if (kstrncmp(s, "mac=", 4) == 0) {
            ok = has_mac = fw_mac(s + 4, mac);
        } else if (kstrncmp(s, "name=", 5) == 0 && s[5]) {
            name = s + 5;
            ok = true;
        }
        if (!ok) { cmd_printf(out, max, "firewall: invalid option '%s'\n", argv[a]); return -1; }
    }

    int id = fw_add_rule_full((fw_action_t)opt[0], (fw_direction_t)opt[1], ip, mask, has_mac ? mac : NULL,
                              opt[2], (uint16_t)pmin, (uint16_t)pmax, name);
    if (id < 0) { cmd_printf(out, max, "firewall: rule table full\n"); return -1; }
    cmd_printf(out, max, "firewall: added rule %d to %s %s\n", id,
               opt[0] == FW_ACTION_DROP ? "DROP" : opt[0] == FW_ACTION_ALLOW ? "ALLOW" : "LOG", argv[2]);
    return 0;

bad_ip:
    cmd_printf(out, max, "firewall: invalid address '%s'\n", argv[2]);
    return -1;
}

int cmd_firewall(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2 || kstrcmp(argv[1], "list") == 0) {
        char *buf = (char*)kmalloc(8192);
        if (buf) {
            fw_list(buf, 8192);
            cmd_printf(out, max, "%s", buf);
            kfree(buf);
            return 0;
        }
        cmd_printf(out, max, "firewall: out of memory\n");
        return -1;
    }

    if (kstrcmp(argv[1], "add") == 0) return fw_cmd_add(argc, argv, out, max);

    if (kstrcmp(argv[1], "status") == 0) {
        const fw_stats_t *st = fw_get_stats();
        int n = 0;
        for (int i = 0; i < fw_get_max_rules(); i++) n += fw_get_rule(i) != NULL;
        cmd_printf(out, max, "policy %s\nrules %d\nin %u\nout %u\ndropped-in %u\ndropped-out %u\nlogged %u\nsaved %s\n",
                   fw_get_default_policy() == FW_ACTION_DROP ? "drop" : "allow", n,
                   st->total_in, st->total_out, st->dropped_in, st->dropped_out, st->logged_count,
                   fw_config_saved() ? "yes" : "no");
        return 0;
    }
    if (kstrcmp(argv[1], "policy") == 0 && argc > 2 &&
        (kstrcmp(argv[2], "allow") == 0 || kstrcmp(argv[2], "drop") == 0)) {
        fw_set_default_policy(argv[2][0] == 'd' ? FW_ACTION_DROP : FW_ACTION_ALLOW);
        cmd_printf(out, max, "firewall: default policy is %s\n", argv[2]);
        return 0;
    }
    if (kstrcmp(argv[1], "flush") == 0) {
        fw_flush();
        cmd_printf(out, max, "firewall: all rules deleted\n");
        return 0;
    }
    if (kstrcmp(argv[1], "reset") == 0) {
        fw_reset_stats();
        cmd_printf(out, max, "firewall: counters cleared\n");
        return 0;
    }

    if (kstrcmp(argv[1], "del") == 0) {
        if (argc < 3) {
            cmd_printf(out, max, "Usage: firewall del <id>\n");
            return -1;
        }
        int id = katoi(argv[2]);
        if (fw_del_rule(id)) cmd_printf(out, max, "firewall: deleted rule %d\n", id);
        else                 cmd_printf(out, max, "firewall: failed to delete rule %d\n", id);
        return 0;
    }

    cmd_printf(out, max, "Usage: firewall list | status | del <id> | flush | reset | policy allow|drop\n" FW_ADD_USAGE);
    return -1;
}
