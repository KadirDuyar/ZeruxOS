/* =============================================================================
 * ZeruX OS — Güvenlik duvarı kurallarının kalıcılığı
 * File: kernel/net/firewall_cfg.c
 * =============================================================================
 * /disk/fat0/cfg/firewall.cfg: her satır 'firewall' komutunun argümanlarıdır.
 *
 *   policy drop
 *   add 192.168.1.0/24 allow in tcp port=23 name=telnet
 *   end
 *
 * Değişiklikler hemen geçerli olur; dosyayı yalnızca klogd iş parçacığı yazar (en geç
 * 1 sn sonra). Komutu veren program o sırada öldürülse de dosya yarım kalmaz.
 * Önce firewall.new yazılır, sonra firewall.cfg'nin yerine geçer: elektrik kesilirse
 * diskte ya eski ya yeni kurallar bütün olarak bulunur.
 */
#include "firewall.h"
#include "shell_cmd.h"
#include "kheap.h"
#include "klog.h"
#include "libc.h"
#include "vfs.h"
#include "cpu.h"
#include "task.h"

#define CFG_PATH "/disk/fat0/cfg/firewall.cfg"
#define NEW_PATH "/disk/fat0/cfg/firewall.new"
#define CFG_MAX  12288                  /* 64 kural x en çok ~130 bayt */
#define ARGS_MAX 16

static volatile bool g_dirty, g_writing;

void fw_config_changed(void) { g_dirty = true; }
bool fw_config_saved(void)   { return !g_dirty && !g_writing; }

void fw_config_format(char *out, uint32_t max) {
    static const char *const ACT[] = { "drop", "allow", "log" }, *const DIR[] = { "in", "out", "both" };
    out[0] = '\0';
    cmd_printf(out, max, "policy %s\n", fw_get_default_policy() == FW_ACTION_DROP ? "drop" : "allow");
    for (int i = 0; i < fw_get_max_rules(); i++) {
        const fw_rule_t *r = fw_get_rule(i);
        if (!r) continue;
        uint32_t ip = r->src_ip, bits = 0;
        while (bits < 32 && (r->src_mask & (0x80000000u >> bits))) bits++;
        if (bits) cmd_printf(out, max, "add %u.%u.%u.%u/%u", ip >> 24, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF, bits);
        else      cmd_printf(out, max, "add any");
        cmd_printf(out, max, " %s %s %s", ACT[r->action], DIR[r->direction],
                   r->protocol == 1 ? "icmp" : r->protocol == 6 ? "tcp" : r->protocol == 17 ? "udp" : "any");
        if (r->port_min) cmd_printf(out, max, " port=%u-%u", r->port_min, r->port_max);
        if (r->mac_filter_active) {
            cmd_printf(out, max, " mac=");
            for (int m = 0; m < 6; m++) {
                static const char HEX[] = "0123456789abcdef";
                char b[4] = { HEX[r->src_mac[m] >> 4], HEX[r->src_mac[m] & 15], m < 5 ? ':' : '\0', '\0' };
                cmd_printf(out, max, "%s", b);
            }
        }
        char name[FW_RULE_NAME_LEN];
        uint32_t n = 0;
        for (; n < sizeof(name) - 1 && r->name[n]; n++)          /* ad satırı ya da sözcüğü bölemesin */
            name[n] = (uint8_t)r->name[n] <= ' ' || r->name[n] == 0x7F ? '_' : r->name[n];
        name[n] = '\0';
        if (n) cmd_printf(out, max, " name=%s", name);
        cmd_printf(out, max, "\n");
    }
    cmd_printf(out, max, "end\n");
}

/* Metni satır satır uygular (içeriği değiştirir). Dönüş: atlanan bozuk satır sayısı */
int fw_config_apply(char *text) {
    int bad = 0, line_no = 0;
    while (*text) {
        char *argv[ARGS_MAX] = { "firewall" };
        int argc = 1;
        line_no++;
        while (*text && *text != '\n') {
            while (*text == ' ' || *text == '\t' || *text == '\r') *text++ = '\0';
            if (!*text || *text == '\n') break;
            if (argc < ARGS_MAX) argv[argc++] = text;
            while (*text && *text != ' ' && *text != '\t' && *text != '\r' && *text != '\n') text++;
        }
        if (*text) *text++ = '\0';
        if (argc == 1 || argv[1][0] == '#' || kstrcmp(argv[1], "end") == 0) continue;
        char msg[320] = "";
        if ((kstrcmp(argv[1], "add") == 0 || kstrcmp(argv[1], "policy") == 0) &&
            cmd_firewall(argc, argv, msg, sizeof(msg)) == 0) continue;
        kwarn("fw", "firewall.cfg: line %d skipped (invalid)", line_no);
        bad++;
    }
    return bad;
}

/* Dönüş: okunan bayt; dosya yoksa ya da okunamadıysa -1 */
static int read_file(const char *path, char *buf) {
    int32_t fd = vfs_open(path, 0);
    if (fd < 0) return -1;
    int32_t n = 0, r;
    while (n < CFG_MAX - 1 && (r = vfs_read(fd, buf + n, (uint32_t)(CFG_MAX - 1 - n))) > 0) n += r;
    vfs_close(fd);
    buf[n] = '\0';
    return n;
}

void fw_config_load(void) {
    char *buf = kmalloc(CFG_MAX);
    if (!buf) { kerr("fw", "out of memory: saved rules not loaded"); return; }
    int n = read_file(CFG_PATH, buf);
    if (n < 0) {                         /* yer değiştirme sırasında kesildiyse yenisi bütündür: "end" ile biter */
        n = read_file(NEW_PATH, buf);
        if (n < 4 || kstrcmp(buf + n - 4, "end\n") != 0) n = -1;
        else if (vfs_rename(NEW_PATH, CFG_PATH) < 0) kwarn("fw", "cannot restore %s", CFG_PATH);
    }
    if (n >= 0) {
        fw_flush();
        fw_set_default_policy(FW_ACTION_ALLOW);
        fw_config_apply(buf);
        int rules = 0;
        for (int i = 0; i < fw_get_max_rules(); i++) rules += fw_get_rule(i) != NULL;
        kinfo("fw", "%d saved rules loaded, default policy %s", rules,
              fw_get_default_policy() == FW_ACTION_DROP ? "drop" : "allow");
        g_dirty = false;
    }
    kfree(buf);
}

static bool write_config(const char *buf) {
    uint32_t len = (uint32_t)kstrlen(buf);
    vfs_mkdir("/disk/fat0/cfg");                                  /* varsa hata verir, önemsiz */
    vfs_unlink(NEW_PATH);
    if (vfs_create(NEW_PATH) < 0) return false;
    int32_t fd = vfs_open(NEW_PATH, 0);
    if (fd < 0) return false;
    bool ok = vfs_write(fd, buf, len) == (int32_t)len;
    vfs_close(fd);
    if (!ok) return false;
    vfs_unlink(CFG_PATH);
    return vfs_rename(NEW_PATH, CFG_PATH) == 0;
}

/* Yalnızca klogd çağırır: dosyanın tek yazarı vardır */
void fw_config_poll(void) {
    static bool warned;
    if (!g_dirty) return;
    char *buf = kmalloc(CFG_MAX);
    if (!buf) return;                                             /* sonraki turda yeniden dener */
    uint32_t fl = irq_save();
    g_writing = true;
    g_dirty = false;
    fw_config_format(buf, CFG_MAX);
    irq_restore(fl);
    if (write_config(buf)) warned = false;
    else {
        g_dirty = true;
        if (!warned) kwarn("fw", "cannot write %s: rules will be lost at reboot", CFG_PATH);
        warned = true;
    }
    g_writing = false;
    kfree(buf);
}

/* Kapanmadan önce: bekleyen değişiklik diske insin (disk yazılamıyorsa en çok 3 sn) */
void fw_config_wait(void) {
    for (int i = 0; i < 300 && !fw_config_saved(); i++) task_sleep_ms(10);
}
