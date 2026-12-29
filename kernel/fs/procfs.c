/* =============================================================================
 * ZeruX OS — Virtual Process File System (procfs) Implementation
 * File: kernel/fs/procfs.c
 * =============================================================================
 *
 * Canlı Sistem İnceleme ("Açık Kalp Ameliyatı" - /proc):
 *   - Sistem çalışan durumdayken /live/tasks veya /live/meminfo okunduğunda
 *     anlık çekirdek durumunu dinamik metin (text) olarak üretir ve döndürür.
 * =============================================================================
 */

#include "events.h"
#include "klog.h"
#include "procfs.h"
#include "version.h"
#include "vfs.h"
#include "task.h"
#include "security.h"
#include "zerux/abi.h"
#include "pmm.h"
#include "kheap.h"
#include "serial.h"
#include "cpu.h"

#define PROCFS_MAX_ENTRIES 13

static vfs_node_t g_proc_nodes[PROCFS_MAX_ENTRIES];
static struct dirent g_proc_dirents[PROCFS_MAX_ENTRIES];

/* String Helpers */
static size_t kstrlen(const char *s) {
    size_t len = 0;
    while (s && s[len]) len++;
    return len;
}

static int kstrcmp(const char *s1, const char *s2) {
    while (*s1 && (*s1 == *s2)) {
        s1++; s2++;
    }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

static char* kstrncpy(char *dest, const char *src, size_t n) {
    size_t i = 0;
    for (i = 0; i < n - 1 && src[i]; i++) {
        dest[i] = src[i];
    }
    dest[i] = '\0';
    return dest;
}

/* Base-10 Integer String Converter */
static int itoa_dec(int32_t num, char *str) {
    int i = 0;
    int is_neg = 0;
    if (num == 0) {
        str[i++] = '0';
        str[i] = '\0';
        return i;
    }
    if (num < 0) {
        is_neg = 1;
        num = -num;
    }
    while (num != 0) {
        int rem = num % 10;
        str[i++] = rem + '0';
        num = num / 10;
    }
    if (is_neg) str[i++] = '-';
    str[i] = '\0';

    /* Reverse string */
    for (int j = 0; j < i / 2; j++) {
        char temp = str[j];
        str[j] = str[i - j - 1];
        str[i - j - 1] = temp;
    }
    return i;
}

/* =============================================================================
 * /live/tasks Dynamic Generator Callback
 * =============================================================================
 */
#define TASKS_FULL (ZX_TASKS_TEXT - 100)
static int32_t proc_tasks_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char *text = kmalloc(ZX_TASKS_TEXT);
    if (!text) return 0;
    int len = 0;

    const char *header = "---------------------------------------------------\n"
                         " Active ZeruX Kernel Tasks & PCBs (/live/tasks)\n"
                         "---------------------------------------------------\n";
    for (int i = 0; header[i]; i++) text[len++] = header[i];

    uint32_t fl = irq_save();      /* liste gezilirken görev bitip serbest kalmasın */
    task_t *curr = task_get_current();
    if (curr) {
        task_t *t = curr;
        do {
            if (t != t->proc->leader) { t = t->next; continue; }     /* işlem başına bir satır */
            const char *p1 = "[PCB] PID: ";
            for (int i = 0; p1[i] && len < TASKS_FULL; i++) text[len++] = p1[i];
            if (len < TASKS_FULL) len += itoa_dec(t->pid, text + len);

            const char *p2 = "  Name: ";
            for (int i = 0; p2[i] && len < TASKS_FULL; i++) text[len++] = p2[i];
            for (int i = 0; t->name[i] && len < TASKS_FULL; i++) text[len++] = t->name[i];

            const char *p3 = "  State: ";
            for (int i = 0; p3[i] && len < TASKS_FULL; i++) text[len++] = p3[i];
            const char *st_names[] = {"READY", "RUNNING", "SLEEPING", "WAITING", "BLOCKED", "ZOMBIE"};
            task_state_t s = t->state == TASK_STATE_ZOMBIE && t->proc->threads ? TASK_STATE_WAITING : t->state;
            const char *st = (uint32_t)s <= 5 ? st_names[s] : "UNKNOWN";
            for (int i = 0; st[i] && len < TASKS_FULL; i++) text[len++] = st[i];

            if (t->is_user) {
                const char *p4 = "  User: ";
                for (int i = 0; p4[i] && len < TASKS_FULL; i++) text[len++] = p4[i];
                for (int i = 0; t->proc->user[i] && len < TASKS_FULL; i++) text[len++] = t->proc->user[i];
                const char *p5 = "  Threads: ";
                for (int i = 0; p5[i] && len < TASKS_FULL; i++) text[len++] = p5[i];
                if (len < TASKS_FULL) len += itoa_dec(t->proc->threads, text + len);
            }
            if (len < ZX_TASKS_TEXT - 1) text[len++] = '\n';
            t = t->next;
        } while (t != NULL && t != curr && len < TASKS_FULL);
    }
    irq_restore(fl);

    if (offset >= (uint32_t)len) {
        kfree(text);
        return 0;
    }
    uint32_t rem = len - offset;
    if (size < rem) rem = size;

    for (uint32_t i = 0; i < rem; i++) {
        buffer[i] = text[offset + i];
    }
    kfree(text);
    return rem;
}

/* =============================================================================
 * /live/meminfo Dynamic Generator Callback
 * =============================================================================
 */
static int32_t proc_meminfo_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char text[512];
    int len = 0;
    
    uint32_t total_blocks = pmm_get_total_blocks();
    uint32_t free_blocks = pmm_get_free_blocks();
    
    uint32_t total_kb = total_blocks * (PMM_PAGE_SIZE / 1024);
    uint32_t free_kb = free_blocks * (PMM_PAGE_SIZE / 1024);
    
    uint32_t kheap_used = kheap_get_used_size();
    
    const char *header = "---------------------------------------------------\n"
                         " ZeruX Physical & Heap Memory Status (/live/meminfo)\n"
                         "---------------------------------------------------\n";
    for (int i = 0; header[i]; i++) text[len++] = header[i];
    
    const char *p_total = " Total RAM      : ";
    for (int i = 0; p_total[i]; i++) text[len++] = p_total[i];
    len += itoa_dec(total_kb / 1024, text + len);
    const char *p_mb = " MB (";
    for (int i = 0; p_mb[i]; i++) text[len++] = p_mb[i];
    len += itoa_dec(total_kb, text + len);
    const char *p_kb = " KB)\n";
    for (int i = 0; p_kb[i]; i++) text[len++] = p_kb[i];
    
    const char *p_free = " Free Pages     : ";
    for (int i = 0; p_free[i]; i++) text[len++] = p_free[i];
    len += itoa_dec(free_blocks, text + len);
    const char *p_pages = " Pages (";
    for (int i = 0; p_pages[i]; i++) text[len++] = p_pages[i];
    len += itoa_dec(free_kb / 1024, text + len);
    const char *p_mb_free = " MB Free)\n";
    for (int i = 0; p_mb_free[i]; i++) text[len++] = p_mb_free[i];
    
    const char *p_owed = " Reserved Pages : ";          /* programa söz verildi, henüz dokunulmadı */
    for (int i = 0; p_owed[i]; i++) text[len++] = p_owed[i];
    len += itoa_dec(vmm_lazy_pages(), text + len);
    text[len++] = '\n';

    const char *p_kheap = " KHEAP Used     : ";
    for (int i = 0; p_kheap[i]; i++) text[len++] = p_kheap[i];
    len += itoa_dec(kheap_used, text + len);
    const char *p_bytes = " bytes\n";
    for (int i = 0; p_bytes[i]; i++) text[len++] = p_bytes[i];
    
    const char *footer = "---------------------------------------------------\n";
    for (int i = 0; footer[i]; i++) text[len++] = footer[i];

    if (offset >= (uint32_t)len) return 0;
    uint32_t rem = len - offset;
    if (size < rem) rem = size;

    for (uint32_t i = 0; i < rem; i++) {
        buffer[i] = text[offset + i];
    }
    return rem;
}

/* =============================================================================
 * /live/version
 * =============================================================================
 */
static int32_t proc_slice(const char *text, uint32_t len, uint32_t offset, uint32_t size, uint8_t *buffer) {
    if (offset >= len) return 0;
    uint32_t rem = len - offset;
    if (size < rem) rem = size;
    for (uint32_t i = 0; i < rem; i++) buffer[i] = (uint8_t)text[offset + i];
    return (int32_t)rem;
}

static int32_t proc_version_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    const char *ver = "ZeruX " ZERUX_VERSION " (" ARCH_NAME ", built " __DATE__ " " __TIME__ ")\n";
    return proc_slice(ver, (uint32_t)kstrlen(ver), offset, size, buffer);
}

/* Küçük metin oluşturucu (procfs kendi yardımcılarını kullanır; libc.h çakışır) */
typedef struct { char *buf; uint32_t len, cap; } pbuf_t;

static void pb_str(pbuf_t *b, const char *s) {
    while (*s && b->len < b->cap) b->buf[b->len++] = *s++;
}

static void pb_u32(pbuf_t *b, uint32_t v) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n && b->len < b->cap) b->buf[b->len++] = tmp[--n];
}

/* =============================================================================
 * /live/cpus — bulunan işlemciler ve durumları
 * =============================================================================
 */
#include "smp.h"
#include "watchdog.h"
static int32_t proc_cpus_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char text[1024];
    pbuf_t b = { text, 0, sizeof(text) };
    for (int i = 0; i < smp_cpu_found(); i++) {
        uint32_t given, fl = irq_save();
        const task_t *t = smp_task_on(i, &given);
        pb_str(&b, "cpu ");
        pb_u32(&b, (uint32_t)i);
        pb_str(&b, i == 0 ? ": kernel" : !smp_is_online(i) ? ": off" : t ? ": " : ": idle");
        if (t) pb_str(&b, t->name);
        if (i) { pb_str(&b, ", given "); pb_u32(&b, given); }
        pb_str(&b, "\n");
        irq_restore(fl);
    }
    int limit, c = cpu_temperature(&limit);
    if (c >= 0) { pb_str(&b, "temperature "); pb_u32(&b, (uint32_t)c); pb_str(&b, " C, limit "); pb_u32(&b, (uint32_t)limit); pb_str(&b, " C\n"); }
    return proc_slice(text, b.len, offset, size, buffer);
}

/* /live/disks — SATA diskleri, alanlar sekmeyle ayrılır:
 *   disk  ad  MB  model  system (yalnızca sistem diskinde)
 *   part  MB  dosya sistemi ("-": tanınmadı) */
#include "disk.h"
static int32_t proc_disks_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char text[2048];
    pbuf_t b = { text, 0, sizeof(text) };
    const blk_dev_t *d;
    const char *fs;
    uint32_t mb;
    for (uint32_t i = 0; (d = disk_get(i)); i++) {
        pb_str(&b, "disk\t"); pb_str(&b, d->name); pb_str(&b, "\t"); pb_u32(&b, (uint32_t)(d->sectors / 2048));
        pb_str(&b, "\t");     pb_str(&b, d->model ? d->model : "");
        pb_str(&b, d == disk_system() ? "\tsystem\n" : "\t\n");
        for (uint32_t k = 0; (fs = disk_part(i, k, &mb)); k++) {
            pb_str(&b, "part\t"); pb_u32(&b, mb); pb_str(&b, "\t"); pb_str(&b, fs); pb_str(&b, "\n");
        }
    }
    return proc_slice(text, b.len, offset, size, buffer);
}

/* /live/usb: takılı aygıtlar. Alanlar sekmeyle ayrılır:
 *   tür  sürücü ("-": yok)  hız  satıcı:ürün  denetleyici port  ad */
#include "usb.h"
static int32_t proc_usb_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char text[2048];
    pbuf_t b = { text, 0, sizeof(text) };
    usb_device_t d;
    int r;
    for (uint32_t i = 0; (r = usb_device_info(i, &d)) >= 0; i++) {
        const char *drv = "-";
        if (!r) continue;
        for (int k = 0; k < USB_MAX_IFACES; k++) if (d.bind[k].drv) { drv = d.bind[k].drv->name; break; }
        pb_str(&b, usb_kind(&d));  pb_str(&b, "\t"); pb_str(&b, drv); pb_str(&b, "\t"); pb_str(&b, usb_speed_name(d.speed)); pb_str(&b, "\t");
        for (int k = 28; k >= 0; k -= 4) {
            char h[2] = { "0123456789abcdef"[((uint32_t)d.vendor << 16 | d.product) >> k & 15], 0 };
            pb_str(&b, h);
            if (k == 16) pb_str(&b, ":");
        }
        pb_str(&b, "\t"); pb_str(&b, d.hc->name); pb_str(&b, d.parent ? " hub " : " port "); pb_u32(&b, d.port);
        pb_str(&b, "\t"); pb_str(&b, d.name); pb_str(&b, "\n");
    }
    return proc_slice(text, b.len, offset, size, buffer);
}

/* =============================================================================
 * /live/dmesg — kernel log halkası (DEBUG dahil tüm seviyeler)
 * =============================================================================
 */
static int32_t proc_dmesg_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char *text = (char *)kmalloc(KLOG_BUF_SIZE);
    if (!text) return -1;
    uint32_t len = klog_dump(text, KLOG_BUF_SIZE);
    int32_t r = proc_slice(text, len, offset, size, buffer);
    kfree(text);
    return r;
}

/* /live/klog: aynı log, dosya konumu açılıştan beri yazılan bayt olarak; sonu gelince 0, yeni satır gelince devam */
static int32_t proc_klog_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    return (int32_t)klog_read(offset, (char *)buffer, size);
}

/* /live/events: son olaylar; canlı dinlemek için ZX_SYS_EVENT_OPEN */
static int32_t proc_events_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char *text = (char *)kmalloc(EVENT_RING * EVENT_LINE);
    if (!text) return -1;
    int32_t r = proc_slice(text, events_dump(text, EVENT_RING * EVENT_LINE), offset, size, buffer);
    kfree(text);
    return r;
}

/* =============================================================================
 * /live/netstats — ağ durumu ve sayaçlar (JSON)
 * =============================================================================
 */
#include "net.h"
static int32_t proc_netstats_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    char text[512];
    uint8_t ip[4], mac[6];
    pbuf_t b = { text, 0, sizeof(text) };
    net_get_ip(ip);
    pb_str(&b, "{\"ip\":\"");
    for (int i = 0; i < 4; i++) { pb_u32(&b, ip[i]); pb_str(&b, i < 3 ? "." : "\", "); }
    pb_str(&b, "\"dns\":\"");
    for (int i = 3; i >= 0; i--) { pb_u32(&b, (g_dns_ip >> (i * 8)) & 0xFF); pb_str(&b, i ? "." : "\", "); }
    pb_str(&b, "\"rx_packets\":");  pb_u32(&b, g_net_rx_packets);
    pb_str(&b, ", \"rx_bytes\":");   pb_u32(&b, g_net_rx_bytes);
    pb_str(&b, ", \"tx_packets\":"); pb_u32(&b, g_net_tx_packets);
    pb_str(&b, ", \"tx_bytes\":");   pb_u32(&b, g_net_tx_bytes);
    pb_str(&b, ", \"rx_dropped\":"); pb_u32(&b, g_net_rx_dropped);
    pb_str(&b, ", \"mask\":\"");
    for (int i = 3; i >= 0; i--) { pb_u32(&b, (g_subnet_mask >> (i * 8)) & 0xFF); pb_str(&b, i ? "." : "\", "); }
    pb_str(&b, "\"gateway\":\"");
    for (int i = 3; i >= 0; i--) { pb_u32(&b, (g_gateway_ip >> (i * 8)) & 0xFF); pb_str(&b, i ? "." : "\", "); }
    pb_str(&b, "\"mac\":\"");
    net_get_mac(mac);
    for (int i = 0; i < 6; i++) {
        const char *hex = "0123456789abcdef";
        char h[4] = { hex[mac[i] >> 4], hex[mac[i] & 15], i < 5 ? ':' : '\0', '\0' };
        pb_str(&b, h);
    }
    pb_str(&b, "\", \"nic\":\"");   pb_str(&b, net_nic_name());
    pb_str(&b, "\", \"link\":");     pb_str(&b, net_link_up() ? "1" : "0");
    pb_str(&b, ", \"up\":");         pb_str(&b, net_is_up() ? "1" : "0");
    pb_str(&b, ", \"dhcp\":");       pb_str(&b, net_uses_dhcp() ? "1" : "0");
    pb_str(&b, "}\n");
    return proc_slice(text, b.len, offset, size, buffer);
}

/* =============================================================================
 * /live/sound — ses aygıtı (JSON). Yazma: "volume 0-100" | "mute 0|1", ZX_CAP_SOUND ister
 * =============================================================================
 */
#include "hda.h"
#include "pcm.h"
static int32_t proc_sound_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    static const char *const state[] = { "ready", "none", "off", "error" };
    char text[768];
    pbuf_t b = { text, 0, sizeof(text) };
    pb_str(&b, "{\"state\":\"");     pb_str(&b, state[hda_state()]);
    pb_str(&b, "\", \"name\":\"");   pb_str(&b, hda_name());
    pb_str(&b, "\", \"volume\":");   pb_u32(&b, (uint32_t)pcm_volume());
    pb_str(&b, ", \"mute\":");       pb_u32(&b, (uint32_t)pcm_muted());
    pb_str(&b, ", \"app\":\"");      
    const char *kind;
    int in, any = 0;
    for (uint32_t i = 0; (kind = pcm_app(i)); i++) {
        if (!*kind) continue;
        pb_str(&b, any++ ? ", " : "");
        pb_str(&b, kind);
    }
    pb_str(&b, "\", \"outputs\":\"");
    for (uint32_t i = 0; (kind = hda_output(i, &in)); i++) {
        pb_str(&b, i ? ";" : "");
        pb_str(&b, kind);
        pb_str(&b, in < 0 ? ":?" : in ? ":1" : ":0");
    }
    pb_str(&b, "\"}\n");
    return proc_slice(text, b.len, offset, size, buffer);
}

static int32_t proc_sound_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    (void)node; (void)offset;
    char cmd[16];
    uint32_t n = 0;
    while (n < size && n < sizeof(cmd) - 1 && buffer[n] != '\n') { cmd[n] = (char)buffer[n]; n++; }
    cmd[n] = '\0';
    if (sec_check(ZX_CAP_SOUND, "sound level") < 0) return -ZX_EACCES;
    int r = pcm_control(cmd);
    return r < 0 ? r : (int32_t)size;
}

/* =============================================================================
 * /live/pcap — son yakalanan paketler, libpcap dosya biçiminde (Wireshark açar)
 * =============================================================================
 */
static int32_t proc_pcap_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    extern uint32_t g_pcap_head, g_pcap_count;
    static const uint8_t hdr[24] = {
        0xd4, 0xc3, 0xb2, 0xa1, 0x02, 0x00, 0x04, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xff, 0xff, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00
    };

    /* Akış biçiminde üret: yalnızca [offset, offset+size) aralığını kopyala */
    uint32_t pos = 0, out = 0;
    #define PCAP_EMIT(src, n) do {                                          \
        const uint8_t *s_ = (const uint8_t *)(src);                         \
        for (uint32_t k_ = 0; k_ < (uint32_t)(n); k_++, pos++) {            \
            if (pos >= offset && out < size) buffer[out++] = s_[k_];        \
        }                                                                   \
    } while (0)

    PCAP_EMIT(hdr, 24);
    uint32_t h = g_pcap_head;
    for (uint32_t i = 0; i < g_pcap_count && out < size; i++) {
        pcap_packet_t *p = &g_pcap_buffer[h];
        uint32_t len = p->len > PCAP_MAX_LEN ? PCAP_MAX_LEN : p->len;
        uint32_t rec[4] = { p->timestamp_sec, p->timestamp_msec * 1000, len, len };
        PCAP_EMIT(rec, 16);
        PCAP_EMIT(p->data, len);
        h = (h + 1) % PCAP_MAX_PACKETS;
    }
    #undef PCAP_EMIT
    return (int32_t)out;
}

/* =============================================================================
 * /live/ctl — kernel kontrol dosyası (Plan 9 "ctl" dosyası fikri)
 * =============================================================================
 * Bir kernel konsol komutu yazılır (ör. "firewall list", "netstat",
 * "service network restart"); ardından aynı işlem okuyunca çıktıyı alır.
 * Böylece kullanıcı alanı servisleri (telnetd) kernel iç yapısına bağlanmadan
 * yönetim işlemlerini yapabilir. Komut, yazan işlemin çalışma dizininde yürür.
 * ZX_CAP_CONTROL her komutu çalıştırır, öteki yetkiler yalnızca ctl_need()'dekileri. Denetim
 * yazarken de yapılır: açık bir ctl fd'sini miras almak yetki sayılmaz.
 */
#include "shell.h"
#include "shell_cmd.h"
#define CTL_OUT_MAX 16384
static char            g_ctl_out[CTL_OUT_MAX];
static uint32_t        g_ctl_len = 0;
static volatile uint32_t g_ctl_owner = 0xFFFFFFFF;
static volatile int    g_ctl_busy = 0;
static uint32_t        g_ctl_holder = 0;      /* kilidi tutan pid */

/* Komut yürürken öldürülen işlem kilidi bırakamaz; ölmüş sahibin kilidi devralınır */
static int ctl_holder_alive(void) {
    task_t *head = task_get_list_head(), *t = head;
    if (t) do {
        if (t->pid == g_ctl_holder) return t->state != TASK_STATE_ZOMBIE;
        t = t->next;
    } while (t != head);
    return 0;
}

/* Komut için gereken yetki (herhangi biri yeter). Kabukta komut zinciri yoktur: ilk sözcüğe bakmak yeter. */
static uint32_t ctl_need(const char *cmd) {
    static const struct { const char *name; uint32_t need; } list[] = {
        { "firewall", ZX_CAP_NETWORK },    { "dhcp", ZX_CAP_NETWORK },       { "service", ZX_CAP_NETWORK },
        { "reboot", ZX_CAP_UI_SYSTEM },    { "shutdown", ZX_CAP_UI_SYSTEM }, /* bilgisayarın başındaki kullanıcı */
        { "help", ZX_CAP_ACCOUNT },        { "version", ZX_CAP_ACCOUNT },    { "date", ZX_CAP_ACCOUNT },
        { "ps", ZX_CAP_ACCOUNT },          { "meminfo", ZX_CAP_ACCOUNT },    { "ls-pci", ZX_CAP_ACCOUNT },
        { "lspci", ZX_CAP_ACCOUNT },       { "lsblk", ZX_CAP_ACCOUNT },
        { "lsusb", ZX_CAP_ACCOUNT },       { "mount", ZX_CAP_ACCOUNT },      { "ifconfig", ZX_CAP_ACCOUNT },
        { "ss", ZX_CAP_ACCOUNT },          { "who", ZX_CAP_ACCOUNT },
        { "netstat", ZX_CAP_ACCOUNT },     { "ping", ZX_CAP_ACCOUNT },        { "paniclang", ZX_CAP_USERS },
    };
    for (uint32_t i = 0; i < sizeof(list) / sizeof(list[0]); i++) {
        int k = 0;
        while (list[i].name[k] && cmd[k] == list[i].name[k]) k++;
        if (!list[i].name[k] && (cmd[k] == '\0' || cmd[k] == ' ')) return ZX_CAP_CONTROL | list[i].need;
    }
    return ZX_CAP_CONTROL;
}

static int32_t proc_ctl_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    (void)node; (void)offset;
    char cmd[256];
    uint32_t n = 0;
    while (n < size && n < sizeof(cmd) - 1 && buffer[n] != '\n' && buffer[n] != '\0') {
        cmd[n] = (char)buffer[n];
        n++;
    }
    cmd[n] = '\0';

    /* Etkileşimli komutlar burada çalıştırılamaz */
    if ((cmd[0] == 'e' && cmd[1] == 'd' && cmd[2] == 'i' && cmd[3] == 't')) return -1;

    if (sec_check(ctl_need(cmd), cmd) < 0) return -ZX_EACCES;

    task_t *t = task_get_current();
    if (!t) return -1;
    for (;;) {   /* tek seferde bir komut */
        uint32_t fl = irq_save();
        int mine = !g_ctl_busy || !ctl_holder_alive();
        if (mine) { g_ctl_busy = 1; g_ctl_holder = t->pid; }
        irq_restore(fl);
        if (mine) break;
        task_sleep_ms(5);
    }
    char saved_cwd[sizeof(g_cwd)];
    kstrncpy(saved_cwd, g_cwd, sizeof(saved_cwd));
    kstrncpy(g_cwd, t->proc->cwd, sizeof(g_cwd));
    g_ctl_out[0] = '\0';
    shell_execute_command_to_buffer(cmd, g_ctl_out, CTL_OUT_MAX);
    kstrncpy(g_cwd, saved_cwd, sizeof(g_cwd));
    g_ctl_len = (uint32_t)kstrlen(g_ctl_out);
    g_ctl_owner = t->pid;
    g_ctl_busy = 0;
    return (int32_t)size;
}

static int32_t proc_ctl_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node;
    task_t *t = task_get_current();
    if (!t || t->pid != g_ctl_owner) return 0;   /* yalnızca komutu yazan okuyabilir */
    return proc_slice(g_ctl_out, g_ctl_len, offset, size, buffer);
}

/* =============================================================================
 * Dizin tablosu
 * =============================================================================
 */
static vfs_node_ops_t g_proc_tasks_ops    = { .read = proc_tasks_read };
static vfs_node_ops_t g_proc_meminfo_ops  = { .read = proc_meminfo_read };
static vfs_node_ops_t g_proc_cpus_ops     = { .read = proc_cpus_read };
static vfs_node_ops_t g_proc_disks_ops    = { .read = proc_disks_read };
static vfs_node_ops_t g_proc_usb_ops      = { .read = proc_usb_read };
static vfs_node_ops_t g_proc_version_ops  = { .read = proc_version_read };
static vfs_node_ops_t g_proc_dmesg_ops    = { .read = proc_dmesg_read };
static vfs_node_ops_t g_proc_klog_ops     = { .read = proc_klog_read };
static vfs_node_ops_t g_proc_events_ops   = { .read = proc_events_read };
static vfs_node_ops_t g_proc_netstats_ops = { .read = proc_netstats_read };
static vfs_node_ops_t g_proc_sound_ops    = { .read = proc_sound_read, .write = proc_sound_write };
static vfs_node_ops_t g_proc_pcap_ops     = { .read = proc_pcap_read };
static vfs_node_ops_t g_proc_ctl_ops      = { .read = proc_ctl_read, .write = proc_ctl_write };

static const struct { const char *name; vfs_node_ops_t *ops; } g_proc_table[PROCFS_MAX_ENTRIES] = {
    { "tasks",    &g_proc_tasks_ops },
    { "meminfo",  &g_proc_meminfo_ops },
    { "version",  &g_proc_version_ops },
    { "cpus",     &g_proc_cpus_ops },
    { "disks",    &g_proc_disks_ops },
    { "usb",      &g_proc_usb_ops },
    { "dmesg",    &g_proc_dmesg_ops },
    { "klog",     &g_proc_klog_ops },
    { "events",   &g_proc_events_ops },
    { "netstats", &g_proc_netstats_ops },
    { "sound",    &g_proc_sound_ops },
    { "pcap",     &g_proc_pcap_ops },
    { "ctl",      &g_proc_ctl_ops },
};

/* /proc Directory Callbacks */
static vfs_node_t* procfs_finddir(vfs_node_t *node, const char *name) {
    (void)node;
    for (int i = 0; i < PROCFS_MAX_ENTRIES; i++) {
        if (kstrcmp(g_proc_nodes[i].name, name) == 0) {
            return &g_proc_nodes[i];
        }
    }
    return NULL;
}

static struct dirent* procfs_readdir(vfs_node_t *node, uint32_t index) {
    (void)node;
    if (index >= PROCFS_MAX_ENTRIES) return NULL;
    return &g_proc_dirents[index];
}

static vfs_node_ops_t g_procfs_root_ops = {
    .finddir = procfs_finddir,
    .readdir = procfs_readdir
};

static vfs_node_t g_procfs_root = {
    .name   = "proc",
    .flags  = VFS_DIRECTORY,
    .inode  = 0,
    .length = 0,
    .ops    = &g_procfs_root_ops,
    .ptr    = NULL,
    .device_data = NULL
};

/* =============================================================================
 * procfs_init() — /live canlı sistem dosyalarını kurar
 * =============================================================================
 */
void procfs_init(void) {
    for (int i = 0; i < PROCFS_MAX_ENTRIES; i++) {
        kstrncpy(g_proc_nodes[i].name, g_proc_table[i].name, VFS_MAX_NAME_LEN);
        g_proc_nodes[i].flags = VFS_FILE;
        g_proc_nodes[i].inode = (uint32_t)(i + 1);
        g_proc_nodes[i].ops   = g_proc_table[i].ops;
        kstrncpy(g_proc_dirents[i].name, g_proc_table[i].name, VFS_MAX_NAME_LEN);
        g_proc_dirents[i].ino = (uint32_t)(i + 1);
    }
    vfs_register_mount("/live", &g_procfs_root);
    kdbg("vfs", "/live: tasks meminfo version dmesg klog netstats sound pcap ctl");
}
