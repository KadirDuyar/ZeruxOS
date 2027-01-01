/* =============================================================================
 * ZeruX OS - TCP (Transmission Control Protocol) Implementation
 * File: kernel/net/tcp.c
 * =============================================================================
 */

#include "klog.h"
#include "cpu.h"
#include <stdbool.h>
#include "net.h"
#include "random.h"
#include "wait.h"
#include "fcntl.h"
#include "timer.h"
#include "kheap.h"
#include "pmm.h"
#include "task.h"
#include "tcp.h"
#include "serial.h"
#include "poll.h"
#include "zerux/abi.h"

#define MAX_TCP_SOCKETS 64
tcp_socket_t g_tcp_sockets[MAX_TCP_SOCKETS];

#define RCV_SCALE  3             /* pencere 8 baytlık birimlerle bildirilir: en çok 512 KB */
#define OUR_MSS    1460          /* 1500 - IP ve TCP başlığı. Söylenmezse karşı taraf 536 kullanır */
#define OOO_MAX    512u          /* soket başına sırası gelmemiş segment */
#define OOO_TOTAL  4096u
static uint32_t g_ooo;

/* Sıra numaraları 2^32'de sarar: karşılaştırma farkın işaretiyle yapılır (RFC 793 3.3) */
static inline bool seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static inline bool seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

void tcp_get_peer(int socket_id, uint32_t *ip, uint16_t *port) {
    bool ok = socket_id >= 0 && socket_id < MAX_TCP_SOCKETS;
    *ip   = ok ? g_tcp_sockets[socket_id].remote_ip : 0;
    *port = ok ? g_tcp_sockets[socket_id].remote_port : 0;
}

bool tcp_is_connected(uint32_t ip, uint16_t port, uint16_t local_port) {
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        const tcp_socket_t *s = &g_tcp_sockets[i];
        if (s->active && s->state != TCP_STATE_LISTEN && s->state != TCP_STATE_CLOSED &&
            s->local_port == local_port && s->remote_port == port && s->remote_ip == ip) return true;
    }
    return false;
}

/* Dynamic port allocation starts here */
static uint16_t g_next_local_port = 49152; 

static uint16_t tcp_get_ephemeral_port(void) {
    uint16_t start_port = g_next_local_port;
    while (1) {
        uint16_t port = g_next_local_port++;
        if (g_next_local_port > 65000) g_next_local_port = 49152;
        
        bool in_use = false;
        for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
            if (g_tcp_sockets[i].active && g_tcp_sockets[i].local_port == port) {
                in_use = true;
                break;
            }
        }
        if (!in_use) return port;
        
        if (g_next_local_port == start_port) return 0; /* All ephemeral ports in use! */
    }
}

#define TCP_CONNECT_MS 5000      /* connect() yanıtı en çok bu kadar bekler */

void tcp_init(void) {
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        g_tcp_sockets[i].active = false;
        g_tcp_sockets[i].state  = TCP_STATE_CLOSED;
    }
    kdbg("tcp", "Transmission Control Protocol Initialized.");
}

/* Alış tamponu: karşı taraf bir gidiş-dönüşte en çok bu kadar yollayabilir, yani hız = boy / gecikme */
uint32_t tcp_rx_size(void) { return pmm_get_total_blocks() >= 131072u ? 262144u : 65536u; }      /* 512 MB RAM'den sonra 256 KB */

static bool rx_alloc(tcp_socket_t *sock) {
    for (uint32_t size = tcp_rx_size(); !sock->rx_buffer && size >= 2 * PMM_PAGE_SIZE; size /= 2)
        if ((sock->rx_buffer = pmm_alloc_blocks(size / PMM_PAGE_SIZE))) sock->rx_cap = size;
    sock->window = sock->rx_cap;
    return sock->rx_buffer != NULL;
}

static void rx_free(tcp_socket_t *sock) {
    if (sock->rx_buffer) pmm_free_blocks(sock->rx_buffer, sock->rx_cap / PMM_PAGE_SIZE);
    sock->rx_buffer = NULL;
    sock->rx_cap = sock->rx_head = sock->rx_len = 0;
}

/* Yer olduğuna çağıran baktı */
static void rx_put(tcp_socket_t *sock, const uint8_t *data, uint32_t n) {
    uint32_t at = (sock->rx_head + sock->rx_len) % sock->rx_cap, first = sock->rx_cap - at < n ? sock->rx_cap - at : n;
    kmemcpy(sock->rx_buffer + at, data, first);
    kmemcpy(sock->rx_buffer, data + first, n - first);
    sock->rx_len  += n;
    sock->rcv_nxt += n;
}

static void ooo_drop(tcp_socket_t *sock) {
    tcp_segment_t *seg = sock->rx_ooo_queue_head;
    sock->rx_ooo_queue_head = seg->next;
    sock->rx_ooo--;
    g_ooo--;
    kfree(seg->payload);
    kfree(seg);
}

/* Helper to free transmission queue and deactivate socket */
void tcp_destroy_socket(tcp_socket_t *sock) {
    sock->state = TCP_STATE_CLOSED;
    /* Sahibi olan soketin slotu boşa çıkmaz: aksi halde RST'den sonra aynı
     * numara yeni bir bağlantıya verilir ve eski fd onu okur/kapatırdı. */
    sock->closed_by_peer = true;
    if (!sock->owned) sock->active = false;
    
    tcp_segment_t *seg = sock->tx_queue_head;
    while (seg) {
        tcp_segment_t *next = seg->next;
        if (seg->payload) kfree(seg->payload);
        kfree(seg);
        seg = next;
    }
    sock->tx_queue_head = NULL;
    sock->tx_queue_tail = NULL;
    sock->tx_inflight_bytes = 0;
    
    /* Free Out-Of-Order RX Queue */
    while (sock->rx_ooo_queue_head) ooo_drop(sock);
    if (!sock->owned) rx_free(sock);      /* sahibi varsa gelmiş veriyi hâlâ okuyabilir */
    
    wake_up_all(&sock->tx_wait_queue);
    wake_up_all(&sock->rx_wait_queue);
    wake_up_all(&sock->accept_wait_queue);
}

/* Internal helper: calculates checksum over Pseudo Header + TCP Header + Data */
static uint16_t tcp_checksum(uint32_t src_ip, uint32_t dest_ip, const uint8_t *tcp_payload, uint16_t tcp_len) {
    uint32_t sum = 0;
    
    /* 1. Sum pseudo header manually to avoid strict aliasing bugs (-O2) */
    uint32_t src = htonl(src_ip);
    uint32_t dst = htonl(dest_ip);
    
    sum += (src & 0xFFFF);
    sum += (src >> 16);
    sum += (dst & 0xFFFF);
    sum += (dst >> 16);
    sum += htons(6); /* Protocol 6 (TCP) */
    sum += htons(tcp_len);
    
    /* 2. Sum TCP payload (Header + Data) */
    const uint16_t *ptr = (const uint16_t*)tcp_payload;
    for (uint32_t i = 0; i < tcp_len / 2; i++) {
        sum += ptr[i];
    }
    
    /* 3. Handle odd length */
    if (tcp_len % 2) {
        sum += ((uint8_t*)tcp_payload)[tcp_len - 1]; /* Little Endian pad: byte is at even offset, goes to lower 8 bits */
    }
    
    /* 4. Fold 32-bit sum into 16 bits */
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    
    return (uint16_t)(~sum);
}

/* Internal helper: build and transmit a TCP segment */
void tcp_send_segment(tcp_socket_t *sock, uint32_t seq, uint8_t flags, const uint8_t *data, uint16_t data_len) {
    /* SYN'in seçenekleri: MSS ve, karşı taraf da biliyorsa, pencere ölçeği */
    uint8_t opt[8] = { 2, 4, OUR_MSS >> 8, OUR_MSS & 0xFF, 1, 3, 3, RCV_SCALE };
    uint32_t opt_len = !(flags & TCP_SYN) ? 0 : sock->rcv_wscale ? 8 : 4, hdr_len = sizeof(tcp_hdr_t) + opt_len;
    uint32_t tcp_total_len = hdr_len + data_len;
    uint8_t *tcp_packet = kmalloc(tcp_total_len);
    if (!tcp_packet) return;
    
    tcp_hdr_t *hdr = (tcp_hdr_t*)tcp_packet;
    hdr->src_port = htons(sock->local_port);
    hdr->dest_port = htons(sock->remote_port);
    hdr->seq_num = htonl(seq);
    
    if (flags & TCP_ACK) {
        hdr->ack_num = htonl(sock->rcv_nxt);
    } else {
        hdr->ack_num = 0;
    }
    
    /* SYN'deki pencere ölçeksizdir. window = karşı tarafın gördüğü değer */
    uint32_t shift = flags & TCP_SYN ? 0 : sock->rcv_wscale, room = (sock->rx_cap - sock->rx_len) >> shift;
    if (room > 65535) room = 65535;
    sock->window = room << shift;

    hdr->data_offset_flags = htons((uint16_t)((hdr_len / 4) << 12 | flags));
    hdr->window_size = htons((uint16_t)room);
    hdr->urgent_ptr = 0;
    hdr->checksum = 0;
    
    /* Copy payload if any */
    if (data_len > 0 && data) {
        kmemcpy(tcp_packet + hdr_len, data, data_len);
    }
    kmemcpy(tcp_packet + sizeof(tcp_hdr_t), opt, opt_len);
    
    /* Compute checksum */
    hdr->checksum = tcp_checksum(g_local_ip, sock->remote_ip, tcp_packet, tcp_total_len);
    
    /* Send via IPv4 */
    uint8_t target_ip[4];
    target_ip[0] = (sock->remote_ip >> 24) & 0xFF;
    target_ip[1] = (sock->remote_ip >> 16) & 0xFF;
    target_ip[2] = (sock->remote_ip >> 8) & 0xFF;
    target_ip[3] = sock->remote_ip & 0xFF;
    
    net_ipv4_send(target_ip, 6, tcp_packet, tcp_total_len);
    kfree(tcp_packet);
}

/* Posix-like Socket API */
static int tcp_socket_open_nl(void) {
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        if (!g_tcp_sockets[i].active) {
            tcp_socket_t *sock = &g_tcp_sockets[i];
            kmemset(sock, 0, sizeof(tcp_socket_t));
            sock->active = true;
            sock->owned  = true;    /* tcp_close() ile bırakılır */
            sock->state = TCP_STATE_CLOSED;
            sock->local_port = tcp_get_ephemeral_port();
            sock->snd_wnd = TCP_TX_BUF_SIZE;
            
            /* Congestion Control Init */
            sock->cwnd = 1024;        /* 1 MSS */
            sock->ssthresh = 65535;   /* Max threshold */
            sock->dup_acks = 0;
            
            /* TCP Options Init */
            sock->mss = 1024;
            sock->rcv_wscale = 0;     /* Default no scaling */
            sock->snd_wscale = 0;
            
            sock->rto = 1000; /* Default 1 second RTO */
            sock->smoothed_rtt = 0;
            sock->parent_socket = -1;
            sock->backlog = 0;
            
            init_waitqueue_head(&sock->tx_wait_queue);
            init_waitqueue_head(&sock->rx_wait_queue);
            init_waitqueue_head(&sock->accept_wait_queue);
            
            return i;
        }
    }
    return -1;
}

/* Tablo doluysa en eski TIME_WAIT soketini boşalt: kısa sürede çok bağlantı
 * açıp kapatan bir istemci 5 saniye boyunca yeni bağlantıları engellemesin. */
static bool tcp_recycle_time_wait(void) {
    tcp_socket_t *oldest = NULL;
    uint32_t now = timer_get_uptime_ms();
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        tcp_socket_t *s = &g_tcp_sockets[i];
        if (!s->active || s->owned || s->state != TCP_STATE_TIME_WAIT) continue;
        if (!oldest || now - s->last_activity_tick > now - oldest->last_activity_tick) oldest = s;
    }
    if (oldest) tcp_destroy_socket(oldest);
    return oldest != NULL;
}

int tcp_socket_open(void) {
    uint32_t fl = irq_save();
    int r = tcp_socket_open_nl();
    if (r < 0 && tcp_recycle_time_wait()) r = tcp_socket_open_nl();
    irq_restore(fl);
    return r;
}

static int tcp_bind_nl(int socket_id, uint16_t local_port) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return -1;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    if (!sock->active) return -1;
    
    /* Close existing socket on this port if it's TIME_WAIT or TIME_WAIT zombie */
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        if (i != socket_id && g_tcp_sockets[i].active && g_tcp_sockets[i].local_port == local_port) {
            /* Yalnızca dinleyen bir soket portu meşgul eder. Eski bağlantılar
             * 4'lü (IP+port çifti) ile ayırt edilir; kapanmalarını beklemek
             * yeniden başlayan bir sunucuyu engellerdi (SO_REUSEADDR). */
            if (g_tcp_sockets[i].state == TCP_STATE_LISTEN) return -ZX_EADDRINUSE;
        }
    }
    
    sock->local_port = local_port;
    sock->local_ip = g_local_ip;
    return 0;
}

int tcp_bind(int socket_id, uint16_t local_port) {
    uint32_t fl = irq_save();
    int r = tcp_bind_nl(socket_id, local_port);
    irq_restore(fl);
    return r;
}

int tcp_listen(int socket_id, int backlog) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return -1;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    if (!sock->active || sock->state != TCP_STATE_CLOSED) return -1;
    
    sock->state = TCP_STATE_LISTEN;
    sock->backlog = backlog;
    kdbg("tcp", "Socket %d LISTENING on port %d (backlog: %d)", socket_id, sock->local_port, backlog);
    return 0;
}

static int tcp_accept_nl(int socket_id) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return -1;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    if (!sock->active || sock->state != TCP_STATE_LISTEN) return -1;
    
    int child_id;
    for (;;) {
        while (sock->accept_head == sock->accept_tail) {
            /* No pending established connections, wait */
            if (wait_event_signal(&sock->accept_wait_queue, WAIT_FOREVER) < 0) return -ZX_EINTR;
            if (!sock->active || sock->state != TCP_STATE_LISTEN) return -1; /* dinleyici kapandı */
        }

        /* head/tail serbestçe artan sayaçlardır; yalnızca dizin alınırken sarılır */
        child_id = sock->accept_queue[sock->accept_head % 16];
        sock->accept_head++;

        /* Kuyrukta beklerken RST ile ölmüş (slotu belki yeniden kullanılmış) olabilir */
        tcp_socket_t *c = &g_tcp_sockets[child_id];
        if (c->active && c->parent_socket == socket_id && c->state != TCP_STATE_SYN_RECEIVED) break;
    }
    g_tcp_sockets[child_id].owned = true;
    
    /* Detach from parent */
    g_tcp_sockets[child_id].parent_socket = -1;
    
    kdbg("tcp", "Socket %d ACCEPTED child socket %d", socket_id, child_id);
    return child_id;
}

int tcp_accept(int socket_id) {
    uint32_t fl = irq_save();
    int r = tcp_accept_nl(socket_id);
    irq_restore(fl);
    return r;
}

static int take_error(tcp_socket_t *sock) {
    int e = sock->error;
    sock->error = 0;
    return e;
}

uint16_t tcp_local_port(int socket_id) { return socket_id >= 0 && socket_id < MAX_TCP_SOCKETS ? g_tcp_sockets[socket_id].local_port : 0; }
int tcp_waiting(int socket_id) { return socket_id >= 0 && socket_id < MAX_TCP_SOCKETS ? (int)g_tcp_sockets[socket_id].rx_len : 0; }

int tcp_take_error(int socket_id) {
    uint32_t fl = irq_save();
    int e = socket_id >= 0 && socket_id < MAX_TCP_SOCKETS ? take_error(&g_tcp_sockets[socket_id]) : 0;
    irq_restore(fl);
    return e;
}

static bool tcp_is_open(const tcp_socket_t *s) { return s->state == TCP_STATE_ESTABLISHED || s->state == TCP_STATE_CLOSE_WAIT; }

static int tcp_connect_start_nl(int socket_id, uint32_t remote_ip, uint16_t remote_port) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return -1;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    if (!sock->active) return -1;
    if (sock->state == TCP_STATE_SYN_SENT) return -ZX_EALREADY;
    if (tcp_is_open(sock)) return -ZX_EISCONN;
    if (sock->state != TCP_STATE_CLOSED) return -ZX_EINVAL;
    if (sock->error) return -take_error(sock);      /* önceki denemenin sonucu henüz okunmadı */

    /* 127.x.x.x kendi adresimizdir: yanıtlar g_local_ip'den geleceği için
     * bağlantı da o adresle kurulmalı, yoksa SYN|ACK eşleşmez. */
    if ((remote_ip >> 24) == 127) remote_ip = g_local_ip;
    sock->closed_by_peer = false;
    if (!rx_alloc(sock)) return -ZX_ENOMEM;
    sock->rcv_wscale = RCV_SCALE;            /* öneri; SYN|ACK'te yoksa sıfırlanır */

    sock->remote_ip = remote_ip;
    sock->remote_port = remote_port;
    sock->local_ip = g_local_ip;
    
    /* ISN tahmin edilememeli: bağlantıya dışarıdan veri sokulabilirdi */
    uint32_t isn = random_u32();
    sock->snd_nxt = isn;
    sock->snd_una = isn;

    sock->state = TCP_STATE_SYN_SENT;

    sock->last_send_tick = timer_get_uptime_ms();
    sock->connect_deadline = sock->last_send_tick + TCP_CONNECT_MS;

    /* Yanıt gelmezse SYN'i tcp_timer.c yineler, süre dolunca da o vazgeçer */
    sock->snd_nxt++; /* SYN consumes a sequence number */
    tcp_send_segment(sock, isn, TCP_SYN, NULL, 0);
    return tcp_is_open(sock) ? 0 : -ZX_EINPROGRESS;
}

int tcp_connect_start(int socket_id, uint32_t remote_ip, uint16_t remote_port) {
    uint32_t fl = irq_save();
    int r = tcp_connect_start_nl(socket_id, remote_ip, remote_port);
    irq_restore(fl);
    return r;
}

/* Bloklayan connect(): el sıkışma bitene, RST gelene ya da süre dolana dek bekler */
static int tcp_connect_nl(int socket_id, uint32_t remote_ip, uint16_t remote_port) {
    int r = tcp_connect_start_nl(socket_id, remote_ip, remote_port);
    if (r != -ZX_EINPROGRESS) return r;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    while (sock->active && sock->state == TCP_STATE_SYN_SENT) wait_event(&sock->tx_wait_queue);

    /* CLOSE_WAIT: bağlantı kuruldu, karşı taraf biz bakana kadar kendi yönünü kapattı */
    if (sock->active && tcp_is_open(sock)) return 0;
    r = take_error(sock);
    return r ? -r : -ZX_ECONNREFUSED;
}

int tcp_connect(int socket_id, uint32_t remote_ip, uint16_t remote_port) {
    uint32_t fl = irq_save();
    int r = tcp_connect_nl(socket_id, remote_ip, remote_port);
    irq_restore(fl);
    return r;
}

uint32_t tcp_rto(uint32_t rtt_ms) {
    if (!rtt_ms) return 1000;                /* daha ölçülmedi */
    return rtt_ms < 100 ? 200 : rtt_ms > 2500 ? 5000 : rtt_ms * 2;
}

static int tcp_send_nl(int socket_id, const uint8_t *data, uint32_t len, uint32_t flags) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return -1;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    uint32_t offset = 0;
    while (offset < len) {
        if (sock->active && sock->state == TCP_STATE_SYN_SENT && (flags & O_NONBLOCK)) return -ZX_EAGAIN;   /* daha bağlanmadı */
        /* Karşı taraf yalnızca kendi yönünü kapatmış olabilir (CLOSE_WAIT): yazmaya devam */
        if (!sock->active || (sock->state != TCP_STATE_ESTABLISHED && sock->state != TCP_STATE_CLOSE_WAIT)) {
            return offset > 0 ? (int)offset : -1;
        }
        uint32_t inflight = sock->snd_nxt - sock->snd_una;
        uint32_t eff_wnd = (sock->snd_wnd < sock->cwnd) ? sock->snd_wnd : sock->cwnd;
        
        /* Wait until there is space in our transmission buffer and Congestion window is open */
        while (inflight >= eff_wnd || sock->tx_inflight_bytes >= TCP_TX_BUF_SIZE) {
            if (!sock->active || (sock->state != TCP_STATE_ESTABLISHED && sock->state != TCP_STATE_CLOSE_WAIT)) return -1;
            
            if (flags & O_NONBLOCK) return offset > 0 ? (int)offset : -ZX_EAGAIN;
            
            if (wait_event_signal(&sock->tx_wait_queue, WAIT_FOREVER) < 0) return offset > 0 ? (int)offset : -ZX_EINTR;
        
        inflight = sock->snd_nxt - sock->snd_una;
        eff_wnd = (sock->snd_wnd < sock->cwnd) ? sock->snd_wnd : sock->cwnd;
    }
    
    uint32_t copy_len = len - offset;
    uint32_t usable_window = eff_wnd - inflight;
    
    if (copy_len > usable_window) copy_len = usable_window;
    if (copy_len > TCP_TX_BUF_SIZE - sock->tx_inflight_bytes) {
        copy_len = (uint32_t)(TCP_TX_BUF_SIZE - sock->tx_inflight_bytes);
    }
    
    if (!sock->tx_queue_head) sock->rto = tcp_rto(sock->smoothed_rtt);     /* yanıt beklenirken uzamış süre kısaltılmaz */
    
    sock->last_activity_tick = timer_get_uptime_ms();
    
    /* Send in MSS chunks to avoid exceeding Ethernet MTU */
    uint32_t chunk_offset = 0;
    while (chunk_offset < copy_len) {
        uint32_t chunk = copy_len - chunk_offset;
        if (chunk > 1024) chunk = 1024; /* Conservative MSS */
        
        uint8_t segment_flags = TCP_ACK;
        if (offset + chunk_offset + chunk == len) segment_flags |= TCP_PSH; /* Push on last chunk */
        
        /* Allocate Segment */
        tcp_segment_t *seg = kzalloc(sizeof(tcp_segment_t));
        uint8_t *seg_data = seg ? kmalloc(chunk) : NULL;
        if (!seg_data) {                     /* bellek yok: gönderilebileni bildir */
            if (seg) kfree(seg);
            offset += chunk_offset;
            return offset > 0 ? (int)offset : -1;
        }
        seg->seq = sock->snd_nxt;
        seg->len = chunk;
        seg->flags = segment_flags;
        seg->payload = seg_data;
        kmemcpy(seg->payload, data + offset + chunk_offset, chunk);
        seg->send_time = timer_get_uptime_ms();
        seg->retry_count = 0;
        seg->acked = false;
        seg->next = NULL;
        
        /* Append to tx_queue */
        if (!sock->tx_queue_head) {
            sock->tx_queue_head = seg;
        } else {
            sock->tx_queue_tail->next = seg;
        }
        sock->tx_queue_tail = seg;
        
        sock->tx_inflight_bytes += chunk;
        
        /* Transmit immediately since we know it's within snd_wnd */
        tcp_send_segment(sock, seg->seq, seg->flags, seg->payload, seg->len);
        
        sock->snd_nxt += chunk;
        chunk_offset += chunk;
    }
    offset += copy_len;
    }
    
    return offset;
}

int tcp_send(int socket_id, const uint8_t *data, uint32_t len, uint32_t flags) {
    uint32_t fl = irq_save();
    int r = tcp_send_nl(socket_id, data, len, flags);
    irq_restore(fl);
    return r;
}

/* Receive Data from Socket (Blocking or Non-Blocking) */
static int tcp_recv_nl(int socket_id, uint8_t *buffer, uint32_t max_len, uint32_t flags) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return -1;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    if (!sock->active) return -1;
    
    /* Blocking read */
    while (sock->rx_len == 0) {
        if (sock->state == TCP_STATE_CLOSED || sock->state == TCP_STATE_CLOSE_WAIT || sock->closed_by_peer) {
            break;
        }
        
        if (flags & O_NONBLOCK) return -ZX_EAGAIN;
        
        if (wait_event_signal(&sock->rx_wait_queue, WAIT_FOREVER) < 0) return -ZX_EINTR;
    }
    
    if (sock->rx_len == 0) return 0; /* EOF or Closed */
    
    uint32_t read_len = (uint32_t)sock->rx_len;
    if (read_len > max_len) read_len = max_len;
    
    uint32_t first = sock->rx_cap - sock->rx_head < read_len ? sock->rx_cap - sock->rx_head : read_len;
    kmemcpy(buffer, sock->rx_buffer + sock->rx_head, first);
    kmemcpy(buffer + first, sock->rx_buffer, read_len - first);
    if (flags & TCP_PEEK) return (int)read_len;
    
    sock->rx_head = (sock->rx_head + read_len) % sock->rx_cap;
    sock->rx_len -= read_len;

    /* Karşı tarafın bildiğinden epeyce fazla yer açıldıysa bildir: yeni veri gelmezse
     * gönderen, keep-alive'a kadar (10 sn) beklerdi. */
    if (sock->rx_cap - sock->rx_len >= sock->window + sock->rx_cap / 4 && sock->state == TCP_STATE_ESTABLISHED) {
        tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
    }
    
    return read_len;
}

int tcp_recv(int socket_id, uint8_t *buffer, uint32_t max_len, uint32_t flags) {
    uint32_t fl = irq_save();
    int r = tcp_recv_nl(socket_id, buffer, max_len, flags);
    irq_restore(fl);
    return r;
}

static void tcp_close_nl(int socket_id) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    if (!sock->active) return;

    sock->owned = false;                           /* slot artık geri verilebilir */
    while (sock->rx_ooo_queue_head) ooo_drop(sock);
    rx_free(sock);                                 /* bundan sonra gelen veri okunmaz, yalnızca onaylanır */
    sock->last_activity_tick = timer_get_uptime_ms();
    sock->last_send_tick     = sock->last_activity_tick;

    if (sock->state == TCP_STATE_LISTEN) {
        /* Henüz accept() edilmemiş çocukları da bırak */
        for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
            if (g_tcp_sockets[i].active && g_tcp_sockets[i].parent_socket == socket_id) {
                g_tcp_sockets[i].parent_socket = -1;
                tcp_destroy_socket(&g_tcp_sockets[i]);
            }
        }
    }

    if (sock->state == TCP_STATE_ESTABLISHED) {
        tcp_send_segment(sock, sock->snd_nxt, TCP_FIN | TCP_ACK, NULL, 0);
        sock->snd_nxt++; /* FIN consumes a sequence number */
        sock->state = TCP_STATE_FIN_WAIT_1;
    } else if (sock->state == TCP_STATE_CLOSE_WAIT) {
        tcp_send_segment(sock, sock->snd_nxt, TCP_FIN | TCP_ACK, NULL, 0);
        sock->snd_nxt++;
        sock->state = TCP_STATE_LAST_ACK;
    } else {
        tcp_destroy_socket(sock);
    }
}

void tcp_close(int socket_id) {
    uint32_t fl = irq_save();
    tcp_close_nl(socket_id);
    irq_restore(fl);
}

/* Safe TCP Options Parser */
static void tcp_parse_options(tcp_socket_t *sock, const uint8_t *options, uint32_t len) {
    uint32_t i = 0;
    while (i < len) {
        uint8_t kind = options[i];
        
        /* Kind 0: End of Option List */
        if (kind == 0) break;
        
        /* Kind 1: No-Operation (NOP) */
        if (kind == 1) {
            i++;
            continue;
        }
        
        /* For other options, read length */
        if (i + 1 >= len) break; /* Buffer overrun protection */
        uint8_t opt_len = options[i + 1];
        
        if (opt_len < 2 || i + opt_len > len) break; /* Invalid length or overrun */
        
        /* Process specific options */
        if (kind == 2 && opt_len == 4) {
            /* Maximum Segment Size (MSS) */
            uint16_t mss = (options[i + 2] << 8) | options[i + 3];
            if (mss > 0) {
                sock->mss = mss;
            }
        } else if (kind == 3 && opt_len == 3) {
            /* Window Scale */
            uint8_t scale = options[i + 2];
            if (scale > 14) scale = 14; /* RFC 1323 limit */
            /* RFC 7323: ölçekleme ancak İKİ taraf da seçeneği gönderirse geçerlidir.
             * Bizim SYN'imizde vardır, SYN|ACK'imize de bu yüzden konur. */
            sock->snd_wscale = scale;
            sock->rcv_wscale = RCV_SCALE;
        }
        
        i += opt_len;
    }
}

/* Soketi biz kapattıktan sonra gelen veri okunmayacak ama onaylanmalı; aksi
 * halde karşı taraf yeniden iletmeyi sürdürür ve FIN'i sıraya hiç girmez. */
static void tcp_discard_payload(tcp_socket_t *sock, uint32_t seq, uint32_t payload_len, uint16_t flags) {
    if (payload_len == 0) return;
    if (seq == sock->rcv_nxt) sock->rcv_nxt += payload_len;
    if (!(flags & TCP_FIN)) tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
}

/* Hiçbir sokete ait olmayan segmente RST ile yanıt ver (RFC 793 3.4): karşı
 * taraf zaman aşımını beklemeden "bağlantı reddedildi" alır. */
static void tcp_reply_rst(uint32_t remote_ip, uint16_t remote_port, uint16_t local_port,
                          uint32_t seq, uint32_t ack, uint16_t flags, uint32_t payload_len) {
    static tcp_socket_t tmp;      /* büyük: stack'e konmaz. Çağıran kesmelere kapalı; tcp_send_segment
                                   * alanları uyumadan önce okur. Tamponu yok: penceresi 0 */
    tmp.remote_ip   = remote_ip;
    tmp.remote_port = remote_port;
    tmp.local_port  = local_port;
    if (flags & TCP_ACK) {
        tmp.rcv_nxt = 0;
        tcp_send_segment(&tmp, ack, TCP_RST, NULL, 0);
    } else {
        tmp.rcv_nxt = seq + payload_len + ((flags & TCP_SYN) ? 1 : 0) + ((flags & TCP_FIN) ? 1 : 0);
        tcp_send_segment(&tmp, 0, TCP_RST | TCP_ACK, NULL, 0);
    }
}

/* Receive and Process incoming TCP Segments */
static void tcp_receive_nl(const uint8_t *packet, uint32_t len, uint32_t src_ip, uint32_t dest_ip) {
    if (len < sizeof(tcp_hdr_t)) return;
    /* Bozuk segment işlenmez (doğru toplam, sağlama alanı dahil 0 verir) */
    if (tcp_checksum(src_ip, dest_ip, packet, len) != 0) return;
    
    tcp_hdr_t *hdr = (tcp_hdr_t*)packet;
    uint16_t src_port = ntohs(hdr->src_port);
    uint16_t dest_port = ntohs(hdr->dest_port);
    uint32_t seq = ntohl(hdr->seq_num);
    uint32_t ack = ntohl(hdr->ack_num);
    
    uint16_t offset_words = (ntohs(hdr->data_offset_flags) >> 12) & 0x0F;
    uint16_t flags = ntohs(hdr->data_offset_flags) & 0x01FF;
    uint8_t hdr_len = offset_words * 4;
    
    if (hdr_len < sizeof(tcp_hdr_t) || len < hdr_len) return;
    uint32_t payload_len = len - hdr_len;
    const uint8_t *payload = packet + hdr_len;
    
    uint32_t wnd_unscaled = ntohs(hdr->window_size);
    tcp_socket_t *sock = NULL;
    for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
        if (g_tcp_sockets[i].active && 
            g_tcp_sockets[i].local_port == dest_port &&
            g_tcp_sockets[i].remote_port == src_port &&
            g_tcp_sockets[i].remote_ip == src_ip) {
            sock = &g_tcp_sockets[i];
            break;
        }
    }
    
    if (!sock) {
        /* Fallback: Look for a listening socket on this port */
        for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
            if (g_tcp_sockets[i].active && 
                g_tcp_sockets[i].state == TCP_STATE_LISTEN &&
                g_tcp_sockets[i].local_port == dest_port) {
                sock = &g_tcp_sockets[i];
                break;
            }
        }
    }
    
    if (!sock) {
        if (!(flags & TCP_RST) && dest_ip == g_local_ip) {
            tcp_reply_rst(src_ip, src_port, dest_port, seq, ack, flags, payload_len);
        }
        return;
    }
    
    /* Process incoming ACKs and Window */
    sock->snd_wnd = ntohs(hdr->window_size);
    
    if (flags & TCP_ACK) {
        if (seq_lt(sock->snd_una, ack) && seq_le(ack, sock->snd_nxt)) {
            sock->snd_una = ack;
            sock->snd_wnd = wnd_unscaled << sock->snd_wscale; /* Apply Window Scaling */
            
            /* Remove ACKed segments from tx_queue and sample RTT (Karn's Algorithm) */
            tcp_segment_t *seg = sock->tx_queue_head;
            while (seg && seq_le(seg->seq + seg->len, ack)) {
                /* Karn's Algorithm: Ignore retransmitted segments for RTT */
                if (seg->retry_count == 0) {
                    uint32_t rtt = timer_get_uptime_ms() - seg->send_time;
                    sock->smoothed_rtt = sock->smoothed_rtt ? (sock->smoothed_rtt * 7 + rtt) / 8 : rtt;
                    sock->rto = tcp_rto(sock->smoothed_rtt);
                }
                
                sock->tx_inflight_bytes -= seg->len;
                sock->tx_queue_head = seg->next;
                if (seg->payload) kfree(seg->payload);
                kfree(seg);
                seg = sock->tx_queue_head;
            }
            if (!sock->tx_queue_head) {
                sock->tx_queue_tail = NULL;
                sock->tx_inflight_bytes = 0;
            }
            
            /* Congestion Control: New ACK */
            sock->dup_acks = 0;
            if (sock->cwnd < sock->ssthresh) {
                sock->cwnd += 1024; /* Slow Start */
            } else {
                sock->cwnd += (1024 * 1024) / sock->cwnd; /* Congestion Avoidance */
            }
            if (sock->cwnd > 65535) sock->cwnd = 65535;
            
            wake_up_all(&sock->tx_wait_queue);
        } else if (ack == sock->snd_una && sock->tx_queue_head && payload_len == 0) {
            /* Congestion Control: Duplicate ACK */
            sock->dup_acks++;
            if (sock->dup_acks == 3) {
                /* Fast Retransmit (Tahoe/Reno) */
                sock->ssthresh = sock->cwnd / 2;
                if (sock->ssthresh < 1024) sock->ssthresh = 1024;
                sock->cwnd = sock->ssthresh; /* Reno-ish Fast Recovery start */
                
                tcp_segment_t *seg = sock->tx_queue_head;
                tcp_send_segment(sock, seg->seq, seg->flags, seg->payload, seg->len);
                seg->retry_count++;
            }
        } else if (sock->snd_wnd > 0) {
            /* Zero window probe or window update */
            wake_up_all(&sock->tx_wait_queue);
        }
    }
    
    /* Dynamic Window Calculation */
    if (sock->snd_wnd != (wnd_unscaled << sock->snd_wscale)) {
        sock->snd_wnd = wnd_unscaled << sock->snd_wscale;
    }
    
    /* Process incoming RST */
    if (flags & TCP_RST) {
        /* Eşleşmeyen paketler dinleyen sokete düşer: kapanmış bir bağlantıdan
         * gelen gecikmiş RST sunucunun dinleyicisini KAPATMAMALI. */
        if (sock->state == TCP_STATE_LISTEN) return;
        /* Yalnızca portları bilen biri bağlantıyı koparamasın (RFC 793 3.4):
         * SYN_SENT'te SYN'imizi onaylamalı, diğer durumlarda pencerede olmalı. */
        if (sock->state == TCP_STATE_SYN_SENT) {
            if (!(flags & TCP_ACK) || ack != sock->snd_nxt) return;
        } else if (seq != sock->rcv_nxt &&
                   !(seq_lt(sock->rcv_nxt, seq) && seq_lt(seq, sock->rcv_nxt + sock->window))) {
            return;
        }
        sock->error = sock->state == TCP_STATE_SYN_SENT ? ZX_ECONNREFUSED : ZX_ECONNRESET;
        tcp_destroy_socket(sock);
        return;
    }
    
    sock->last_activity_tick = timer_get_uptime_ms();
    
    /* State Machine */
    switch (sock->state) {
        case TCP_STATE_LISTEN:
            if (flags & TCP_SYN) {
                /* Check backlog limit */
                int pending = 0;
                for (int i = 0; i < MAX_TCP_SOCKETS; i++) {
                    if (g_tcp_sockets[i].active && g_tcp_sockets[i].parent_socket == (sock - g_tcp_sockets)) {
                        pending++;
                    }
                }
                if (sock->backlog > 0 && (pending >= sock->backlog || pending >= 16)) {
                    kdbg("tcp", "Listen backlog full, dropping SYN on port %d", sock->local_port);
                    return; /* Drop SYN if backlog full */
                }
                
                /* Clone socket */
                int child_id = tcp_socket_open();
                if (child_id >= 0 && !rx_alloc(&g_tcp_sockets[child_id])) tcp_close(child_id);
                else if (child_id >= 0) {
                    kdbg("tcp", "SYN received on Listen socket %d, created child %d in SYN_RCVD", sock - g_tcp_sockets, child_id);
                    tcp_socket_t *child = &g_tcp_sockets[child_id];
                    child->local_port = sock->local_port;
                    child->local_ip = sock->local_ip;
                    child->remote_port = src_port;
                    child->remote_ip = src_ip;
                    child->parent_socket = (int)(sock - g_tcp_sockets);
                    child->owned = false;          /* accept() edilene kadar sahipsiz */
                    child->last_activity_tick = child->last_send_tick = timer_get_uptime_ms();
                    
                    child->rcv_nxt = seq + 1;
                    child->snd_nxt = random_u32();
                    child->snd_una = child->snd_nxt;
                    child->state = TCP_STATE_SYN_RECEIVED;
                    
                    /* Parse TCP Options on SYN */
                    if (hdr_len > sizeof(tcp_hdr_t)) {
                        tcp_parse_options(child, packet + sizeof(tcp_hdr_t), hdr_len - sizeof(tcp_hdr_t));
                    }
                    
                    tcp_send_segment(child, child->snd_nxt, TCP_SYN | TCP_ACK, NULL, 0);
                    child->snd_nxt++;
                }
            }
            break;
            
        case TCP_STATE_SYN_RECEIVED:
            if ((flags & (TCP_SYN | TCP_ACK)) == TCP_SYN) {
                /* Karşı taraf SYN'i yineledi: SYN|ACK kaybolmuş */
                tcp_send_segment(sock, sock->snd_nxt - 1, TCP_SYN | TCP_ACK, NULL, 0);
            } else if ((flags & TCP_ACK) && ack != sock->snd_nxt) {
                /* ISN'imizi bilmeyen biri (sahte kaynak adresi) bağlantı kuramaz */
                tcp_reply_rst(src_ip, src_port, dest_port, seq, ack, flags, payload_len);
            } else if (flags & TCP_ACK) {
                sock->state = TCP_STATE_ESTABLISHED;
                sock->connected = true;
                
                if (sock->parent_socket >= 0) {
                    tcp_socket_t *parent = &g_tcp_sockets[sock->parent_socket];
                    /* Add to Accept Queue */
                    if (parent->accept_tail - parent->accept_head < 16) {
                        parent->accept_queue[parent->accept_tail % 16] = (int)(sock - g_tcp_sockets);
                        parent->accept_tail++;
                        kdbg("tcp", "Child %d ESTABLISHED, pushing to accept_queue of parent %d", sock - g_tcp_sockets, sock->parent_socket);
                        wake_up(&parent->accept_wait_queue);
                    }
                }
            }
            break;
            
        case TCP_STATE_SYN_SENT:
            if ((flags & TCP_ACK) && ack != sock->snd_nxt) {
                tcp_reply_rst(src_ip, src_port, dest_port, seq, ack, flags, payload_len);
            } else if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK)) {
                sock->state = TCP_STATE_ESTABLISHED;
                sock->connected = true;
                sock->rcv_nxt = seq + 1; /* SYN consumes 1 */
                sock->rcv_wscale = sock->snd_wscale = 0;
                
                /* Parse TCP Options on SYN-ACK */
                if (hdr_len > sizeof(tcp_hdr_t)) {
                    tcp_parse_options(sock, packet + sizeof(tcp_hdr_t), hdr_len - sizeof(tcp_hdr_t));
                }
                
                tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
                wake_up_all(&sock->tx_wait_queue);      /* connect() ve POLLOUT bekleyenler */
            }
            break;
            
        case TCP_STATE_ESTABLISHED:
            if (payload_len > 0) {
                /* Sequence control */
                if (seq == sock->rcv_nxt) {
                    /* In-Order Segment */
                    if (sock->rx_len + payload_len <= sock->rx_cap) {
                        rx_put(sock, payload, payload_len);
                        
                        /* Check Out-Of-Order Queue for contiguous segments */
                        tcp_segment_t *ooo;
                        while ((ooo = sock->rx_ooo_queue_head) && seq_le(ooo->seq, sock->rcv_nxt)) {
                            if (ooo->seq == sock->rcv_nxt && sock->rx_len + ooo->len <= sock->rx_cap) rx_put(sock, ooo->payload, ooo->len);
                            ooo_drop(sock);
                        }
                        wake_up_all(&sock->rx_wait_queue);
                    }
                    /* Send ACK for new rcv_nxt */
                    tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
                    
                } else if (seq_lt(sock->rcv_nxt, seq) && seq_lt(seq, sock->rcv_nxt + sock->window)) {
                    /* Out-of-Order Segment - Queue it */
                    tcp_segment_t *seg = sock->rx_ooo < OOO_MAX && g_ooo < OOO_TOTAL ? kzalloc(sizeof(tcp_segment_t)) : NULL;
                    uint8_t *seg_data = seg ? kmalloc(payload_len) : NULL;
                    if (!seg_data) { if (seg) kfree(seg); break; }   /* yeniden iletilir */
                    seg->seq = seq;
                    seg->len = payload_len;
                    seg->payload = seg_data;
                    kmemcpy(seg->payload, payload, payload_len);
                    seg->next = NULL;
                    sock->rx_ooo++;
                    g_ooo++;
                    
                    /* Insert Sorted into rx_ooo_queue */
                    if (!sock->rx_ooo_queue_head || seq_lt(seq, sock->rx_ooo_queue_head->seq)) {
                        seg->next = sock->rx_ooo_queue_head;
                        sock->rx_ooo_queue_head = seg;
                    } else {
                        tcp_segment_t *curr = sock->rx_ooo_queue_head;
                        while (curr->next && seq_le(curr->next->seq, seq)) {
                            curr = curr->next;
                        }
                        if (curr->seq != seq) { /* Avoid exact duplicates */
                            seg->next = curr->next;
                            curr->next = seg;
                        } else {
                            kfree(seg->payload);
                            kfree(seg);
                            sock->rx_ooo--;
                            g_ooo--;
                        }
                    }
                    
                    /* Send DUP ACK for our rcv_nxt to trigger Fast Retransmit */
                    tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
                    
                } else {
                    /* Old Duplicate Segment or Outside Window */
                    tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
                }
            }
            
            /* FIN ancak önündeki tüm veri alındıysa geçerli; yoksa akış yarıda
             * kesilirdi. Karşı taraf FIN'i yineler (bkz. tcp_timer.c). */
            if ((flags & TCP_FIN) && seq + payload_len == sock->rcv_nxt) {
                sock->closed_by_peer = true;
                sock->rcv_nxt++; /* FIN consumes 1 */
                
                wake_up_all(&sock->rx_wait_queue);
                
                tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
                sock->state = TCP_STATE_CLOSE_WAIT;
            }
            break;
            
        case TCP_STATE_FIN_WAIT_1:
            tcp_discard_payload(sock, seq, payload_len, flags);
            if ((flags & TCP_FIN) && seq + payload_len == sock->rcv_nxt) {
                sock->rcv_nxt++;
                tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
                if ((flags & TCP_ACK) && ack == sock->snd_nxt) {
                    sock->state = TCP_STATE_TIME_WAIT;
                } else {
                    sock->state = TCP_STATE_CLOSING;
                }
            } else if ((flags & TCP_ACK) && ack == sock->snd_nxt) {
                sock->state = TCP_STATE_FIN_WAIT_2;   /* FIN'imiz onaylandı */
            }
            break;
            
        case TCP_STATE_FIN_WAIT_2:
            tcp_discard_payload(sock, seq, payload_len, flags);
            if ((flags & TCP_FIN) && seq + payload_len == sock->rcv_nxt) {
                sock->rcv_nxt++;
                tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
                sock->state = TCP_STATE_TIME_WAIT; /* In a real stack, a timer runs here */
                
                /* For simplicity, we just clean up */
                tcp_destroy_socket(sock);
            }
            break;
            
        case TCP_STATE_CLOSE_WAIT:
        case TCP_STATE_TIME_WAIT:
            /* Yinelenen FIN: ACK'imiz kaybolmuş */
            if (flags & TCP_FIN) tcp_send_segment(sock, sock->snd_nxt, TCP_ACK, NULL, 0);
            break;

        case TCP_STATE_LAST_ACK:
            if ((flags & TCP_ACK) && ack == sock->snd_nxt) {
                tcp_destroy_socket(sock);
            }
            break;
            
        case TCP_STATE_CLOSING:
            if ((flags & TCP_ACK) && ack == sock->snd_nxt) {
                sock->state = TCP_STATE_TIME_WAIT;
                
                /* For simplicity, we just clean up */
                tcp_destroy_socket(sock);
            }
            break;
            
        default:
            break;
    }
}

void tcp_receive(const uint8_t *packet, uint32_t len, uint32_t src_ip, uint32_t dest_ip) {
    uint32_t fl = irq_save();
    tcp_receive_nl(packet, len, src_ip, dest_ip);
    irq_restore(fl);
}

/* Poll socket for events */
uint32_t tcp_pulse(int socket_id, short events) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return 0;
    const tcp_socket_t *s = &g_tcp_sockets[socket_id];
    return events & POLLIN ? s->rx_wait_queue.seq + s->accept_wait_queue.seq : s->tx_wait_queue.seq;
}

int tcp_poll(int socket_id, short events) {
    if (socket_id < 0 || socket_id >= MAX_TCP_SOCKETS) return POLLERR;
    tcp_socket_t *sock = &g_tcp_sockets[socket_id];
    
    if (!sock->active) return POLLERR;
    
    int revents = 0;
    
    if (sock->state == TCP_STATE_LISTEN) {      /* POLLIN = accept() beklemeden döner */
        uint32_t fl = irq_save();
        for (int h = sock->accept_head; h != sock->accept_tail && !revents; h++) {
            const tcp_socket_t *c = &g_tcp_sockets[sock->accept_queue[h % 16]];
            /* Kuyrukta beklerken ölmüş bağlantıları accept() atlar (bkz. tcp_accept_nl) */
            if (c->active && c->parent_socket == socket_id && c->state != TCP_STATE_SYN_RECEIVED) revents = POLLIN;
        }
        irq_restore(fl);
        return revents & events;
    }
    
    /* Bağlanamadı ya da koptu: yalnızca POLLOUT bekleyen de öğrensin */
    if (sock->state == TCP_STATE_CLOSED && sock->closed_by_peer) {
        revents |= POLLHUP | (events & POLLOUT) | (sock->error ? POLLERR : 0);
    }

    if (events & POLLIN) {
        if (sock->rx_len > 0) revents |= POLLIN;
        if (sock->state == TCP_STATE_CLOSED || sock->state == TCP_STATE_CLOSE_WAIT || sock->closed_by_peer) {
            revents |= POLLHUP;
        }
    }
    
    if (events & POLLOUT) {
        uint32_t inflight = sock->snd_nxt - sock->snd_una;
        uint32_t eff_wnd = (sock->snd_wnd < sock->cwnd) ? sock->snd_wnd : sock->cwnd;
        
        if (inflight < eff_wnd && sock->tx_inflight_bytes < TCP_TX_BUF_SIZE) {
            if (tcp_is_open(sock)) {
                revents |= POLLOUT;
            }
        }
    }
    
    return revents;
}

