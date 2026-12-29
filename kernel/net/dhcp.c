/* =============================================================================
 * ZeruX OS - DHCP (Dynamic Host Configuration Protocol) Client
 * File: kernel/net/dhcp.c
 * =============================================================================
 */

#include "klog.h"
#include "dhcp.h"
#include "udp.h"
#include "net.h"
#include "random.h"
#include "serial.h"
#include "kheap.h"
#include "timer.h"

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68

#define DHCP_OP_REQUEST 1
#define DHCP_OP_REPLY   2

#define DHCP_MAGIC_COOKIE 0x63825363

#pragma pack(push, 1)
typedef struct {
    uint8_t  op;
    uint8_t  htype;
    uint8_t  hlen;
    uint8_t  hops;
    uint32_t xid;
    uint16_t secs;
    uint16_t flags;
    uint32_t ciaddr;
    uint32_t yiaddr;
    uint32_t siaddr;
    uint32_t giaddr;
    uint8_t  chaddr[16];
    uint8_t  sname[64];
    uint8_t  file[128];
    uint32_t magic_cookie;
    uint8_t  options[0];
} dhcp_packet_t;
#pragma pack(pop)

/* Yalnızca beklenen yanıt işlenir: istenmemiş bir ACK ağ ayarlarını değiştirememeli */
static enum { DHCP_IDLE, DHCP_DISCOVERING, DHCP_REQUESTING, DHCP_BOUND } g_dhcp_state = DHCP_IDLE;
static uint32_t g_dhcp_xid     = 0;
static uint32_t g_dhcp_offered = 0;      /* istediğimiz adres (ağ sırası) */

/* Yanıtsız kalan istek 2, 4, 8 ... en çok 64 sn arayla yinelenir. Gerçek donanımda
 * hat (link) açılıştan birkaç saniye sonra kurulur; ilk DISCOVER kaybolabilir. */
static uint32_t g_dhcp_sent_ms = 0;
static uint32_t g_dhcp_tries   = 0;

static uint32_t opt_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* DISCOVER/REQUEST ortak gövdesi: opts, "255 = son" işaretini de içerir */
static void dhcp_send(const uint8_t *opts, uint32_t opts_len) {
    g_dhcp_sent_ms = timer_get_uptime_ms();
    uint32_t req_len = sizeof(dhcp_packet_t) + opts_len;
    uint8_t *req = kzalloc(req_len);
    if (!req) return;

    dhcp_packet_t *pkt = (dhcp_packet_t*)req;
    pkt->op = DHCP_OP_REQUEST;
    pkt->htype = 1;                      /* Ethernet */
    pkt->hlen = 6;
    pkt->xid = htonl(g_dhcp_xid);
    pkt->flags = htons(0x8000);          /* yanıt yayınla gelsin */
    pkt->magic_cookie = htonl(DHCP_MAGIC_COOKIE);
    net_get_mac(pkt->chaddr);
    kmemcpy(pkt->options, opts, opts_len);

    uint8_t broadcast[4] = {255, 255, 255, 255};
    udp_send(broadcast, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, req, req_len);
    kfree(req);
}

static void dhcp_receive(const uint8_t *data, uint32_t len, uint8_t src_ip[4], uint16_t src_port) {
    (void)src_ip;
    if (len < sizeof(dhcp_packet_t) || src_port != DHCP_SERVER_PORT) return;

    const dhcp_packet_t *dhcp = (const dhcp_packet_t*)data;
    if (dhcp->op != DHCP_OP_REPLY) return;
    if (ntohl(dhcp->magic_cookie) != DHCP_MAGIC_COOKIE) return;
    if (dhcp->xid != htonl(g_dhcp_xid)) return;

    uint8_t  msg_type = 0, server_id[4];
    bool     have_server = false;
    uint32_t subnet_mask = 0, router_ip = 0, dns_ip = 0;

    const uint8_t *opt = dhcp->options;
    uint32_t opt_len = len - sizeof(dhcp_packet_t), i = 0;
    while (i < opt_len && opt[i] != 255) {           /* 255 = son */
        if (opt[i] == 0) { i++; continue; }          /* dolgu */
        if (i + 1 >= opt_len || opt[i + 1] > opt_len - i - 2) return;   /* paket dışına taşan seçenek */
        uint8_t type = opt[i], length = opt[i + 1];
        const uint8_t *val = &opt[i + 2];

        if (type == 53 && length == 1)      msg_type = val[0];
        else if (type == 1 && length == 4)  subnet_mask = opt_u32(val);
        else if (type == 3 && length >= 4)  router_ip = opt_u32(val);
        else if (type == 6 && length >= 4)  dns_ip = opt_u32(val);
        else if (type == 54 && length == 4) { kmemcpy(server_id, val, 4); have_server = true; }
        i += 2u + length;
    }

    if (msg_type == 2 && g_dhcp_state == DHCP_DISCOVERING && dhcp->yiaddr) {   /* OFFER */
        g_dhcp_offered = dhcp->yiaddr;
        g_dhcp_state = DHCP_REQUESTING;

        uint8_t opts[3 + 6 + 6 + 1];
        uint32_t n = 0;
        opts[n++] = 53; opts[n++] = 1; opts[n++] = 3;            /* DHCPREQUEST */
        opts[n++] = 50; opts[n++] = 4;                           /* istenen adres */
        kmemcpy(&opts[n], &g_dhcp_offered, 4); n += 4;
        if (have_server) {                                       /* hangi sunucunun teklifi */
            opts[n++] = 54; opts[n++] = 4;
            kmemcpy(&opts[n], server_id, 4); n += 4;
        }
        opts[n++] = 255;
        dhcp_send(opts, n);

    } else if (msg_type == 5 && g_dhcp_state == DHCP_REQUESTING && dhcp->yiaddr == g_dhcp_offered) {  /* ACK */
        g_local_ip = ntohl(dhcp->yiaddr);
        if (subnet_mask) g_subnet_mask = subnet_mask;
        if (router_ip) g_gateway_ip = router_ip;
        if (dns_ip) g_dns_ip = dns_ip;
        g_dhcp_state = DHCP_BOUND;

        kinfo("dhcp", "lease %d.%d.%d.%d  gw %d.%d.%d.%d  dns %d.%d.%d.%d",
              (g_local_ip >> 24) & 0xFF, (g_local_ip >> 16) & 0xFF, (g_local_ip >> 8) & 0xFF, g_local_ip & 0xFF,
              (g_gateway_ip >> 24) & 0xFF, (g_gateway_ip >> 16) & 0xFF, (g_gateway_ip >> 8) & 0xFF, g_gateway_ip & 0xFF,
              (g_dns_ip >> 24) & 0xFF, (g_dns_ip >> 16) & 0xFF, (g_dns_ip >> 8) & 0xFF, g_dns_ip & 0xFF);

    } else if (msg_type == 6 && g_dhcp_state == DHCP_REQUESTING) {   /* NAK */
        kwarn("dhcp", "server refused the address; trying again");
        g_dhcp_state = DHCP_DISCOVERING;     /* dhcp_poll() yeniden ister */
    }
}

void dhcp_init(void) {
    udp_register_listener(DHCP_CLIENT_PORT, dhcp_receive);
    kdbg("dhcp", "Client Initialized on UDP Port 68.");
}

static void dhcp_send_discover(void) {
    static const uint8_t opts[] = { 53, 1, 1, 255 };             /* DHCPDISCOVER */
    g_dhcp_xid = random_u32();
    g_dhcp_state = DHCP_DISCOVERING;
    kdbg("dhcp", "Sending DISCOVER broadcast...");
    dhcp_send(opts, sizeof(opts));
}

void dhcp_discover(void) {
    g_dhcp_tries = 0;
    dhcp_send_discover();
}

void dhcp_stop(void) { g_dhcp_state = DHCP_IDLE; }

void dhcp_poll(void) {
    if (g_dhcp_state != DHCP_DISCOVERING && g_dhcp_state != DHCP_REQUESTING) return;
    /* Kablo yeni takıldıysa uzamış beklemeyi (64 sn'ye kadar) bitir */
    static bool had_link = false;
    bool link = net_link_up();
    if (link && !had_link && g_dhcp_tries > 0) { had_link = true; dhcp_discover(); return; }
    had_link = link;
    uint32_t wait = 2000u << (g_dhcp_tries < 5 ? g_dhcp_tries : 5);
    if (timer_get_uptime_ms() - g_dhcp_sent_ms < wait) return;
    if (++g_dhcp_tries == 3) kwarn("dhcp", "no answer from a DHCP server; still trying");
    dhcp_send_discover();
}

bool dhcp_is_bound(void) {
    return g_dhcp_state == DHCP_BOUND;
}
