/* =============================================================================
 * ZeruX OS — Central Shell Dispatcher & Command Registry
 * File: kernel/shell/shell_dispatch.c
 * =============================================================================
 */

#include "shell_cmd.h"
#include "elf.h"
#include "task.h"
#include "libc.h"
#include "kenv.h"
#include "vfs.h"
#include "zerux/abi.h"

/* ── Ortam değişkeni komutları (sistem ortamı: kenv) ─────────────────────
 * Kernel shell'inden başlatılan her ELF bu ortamı envp olarak alır. */
static int cmd_env(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    int n = kenv_count();
    for (int i = 0; i < n; i++) cmd_printf(out, max, "%s\n", kenv_entry(i));
    return 0;
}

static int cmd_export(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) return cmd_env(argc, argv, out, max);
    for (int a = 1; a < argc; a++) {
        char name[64];
        int i = 0;
        while (argv[a][i] && argv[a][i] != '=' && i < (int)sizeof(name) - 1) { name[i] = argv[a][i]; i++; }
        name[i] = '\0';
        if (argv[a][i] != '=') {
            cmd_printf(out, max, "export: usage: export NAME=VALUE\n");
            return -1;
        }
        int r = kenv_set(name, argv[a] + i + 1);
        if (r < 0) {
            cmd_printf(out, max, "export: cannot set '%s' (error %d)\n", name, -r);
            return -1;
        }
    }
    return 0;
}

static int cmd_unset(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) { cmd_printf(out, max, "unset: usage: unset NAME\n"); return -1; }
    for (int a = 1; a < argc; a++) kenv_unset(argv[a]);
    return 0;
}

/* ELF'i shell'in cwd'si ve sistem ortamıyla başlatır, bitmesini bekler. */
int shell_run_elf(const char *path, int argc, char **argv, int *exit_code) {
    task_t *self = task_get_current();
    if (self) {
        /* Çocuk cwd'yi ebeveynden alır: shell'in g_cwd'sini görev yapısına yansıt */
        uint32_t i = 0;
        for (; g_cwd[i] && i < TASK_CWD_MAX - 1; i++) self->proc->cwd[i] = g_cwd[i];
        self->proc->cwd[i] = '\0';
    }
    const char *vec[ZX_ARGV_MAX + 1];
    if (argc > ZX_ARGV_MAX) argc = ZX_ARGV_MAX;
    for (int i = 0; i < argc; i++) vec[i] = argv[i];
    vec[argc] = NULL;

    int pid = elf_spawn(path, vec, NULL, 0);
    if (pid < 0) return pid;
    int code = task_waitpid(pid);
    if (exit_code) *exit_code = code;
    return 0;
}

/* Linux execvp gibi: komut adında '/' varsa doğrudan, yoksa PATH'teki her
 * dizinde "<dizin>/<AD>" ve "<dizin>/<ad>.elf" aranır (FAT32 harf büyüklüğüne bakmaz). */
static int shell_find_in_path(const char *cmd, char *out, uint32_t out_sz) {
    for (const char *c = cmd; *c; c++) {
        if (*c == '/') {
            return vfs_path_normalize(g_cwd, cmd, out, out_sz) == 0 && vfs_lookup(out) ? 0 : -1;
        }
    }
    uint32_t clen = (uint32_t)kstrlen(cmd);
    if (clen == 0 || clen > 32) return -1;

    const char *path = kenv_get("PATH");
    if (!path) path = "/disk/fat0/bin";

    while (*path) {
        char dir[ZX_PATH_MAX];
        uint32_t d = 0;
        while (*path && *path != ':' && d < sizeof(dir) - 1) dir[d++] = *path++;
        dir[d] = '\0';
        if (*path == ':') path++;
        if (d == 0) continue;

        for (int variant = 0; variant < 2; variant++) {
            uint32_t o = 0;
            for (uint32_t k = 0; k < d && o < out_sz - 1; k++) out[o++] = dir[k];
            if (o < out_sz - 1 && (o == 0 || out[o - 1] != '/')) out[o++] = '/';
            for (uint32_t k = 0; k < clen && o < out_sz - 1; k++) {
                out[o++] = cmd[k];
            }
            if (variant == 1) {
                const char *ext = ".elf";
                for (int k = 0; ext[k] && o < out_sz - 1; k++) out[o++] = ext[k];
            }
            out[o] = '\0';
            vfs_node_t *n = vfs_lookup(out);
            if (n && vfs_node_type(n) == VFS_FILE) return 0;
        }
    }
    return -1;
}

/* Central Command Registry Table */
static const shell_command_t g_commands[] = {
    /* System Commands */
    { "help",        cmd_help,        "Show this command help menu" },
    { "env",         cmd_env,         "List system environment variables" },
    { "export",      cmd_export,      "Set environment variable (export NAME=VALUE)" },
    { "unset",       cmd_unset,       "Remove environment variable" },
    { "clear",       cmd_clear,       "Clear screen" },
    { "echo",        cmd_echo,        "Print text arguments to output" },
    { "version",     cmd_version,     "Print operating system version" },
    { "date",        cmd_date,        "Display current hardware RTC time/date" },
    { "dmesg",       cmd_dmesg,       "Dump kernel log ring buffer" },
    { "loglevel",    cmd_loglevel,    "Show/set UART log level (err|warn|info|debug)" },
    { "keymap",      cmd_keymap,      "Show/set keyboard layout (keymap trq|us)" },
    { "paniclang",   cmd_paniclang,   "Show/set the crash screen language (paniclang en|tr)" },
    { "selftest",    cmd_selftest,    "Run the kernel tests (every test, saved to a file: testall)" },
    { "reboot",      cmd_reboot,      "Reboot computer via 8042 controller" },
    { "shutdown",    cmd_shutdown,    "Power off computer via ACPI/APM" },

    /* Task & Service Commands */
    { "ps",          cmd_ps,          "List running kernel tasks and processes" },
    { "kill",        cmd_kill,        "Terminate a user process (kill <pid>)" },
    { "meminfo",     cmd_meminfo,     "Show physical and virtual memory usage" },
    { "service",     cmd_service,     "Manage services (service network restart)" },

    /* Filesystem Commands */
    { "pwd",         cmd_pwd,         "Print current working directory" },
    { "cd",          cmd_cd,          "Change directory" },
    { "ls",          cmd_ls,          "List directory contents" },
    { "cat",         cmd_cat,         "Display file content" },
    { "mkdir",       cmd_mkdir,       "Create directory" },
    { "touch",       cmd_touch,       "Create empty file" },
    { "rm",          cmd_rm,          "Delete file or directory" },
    { "mv",          cmd_mv,          "Rename or move a file" },
    { "ln",          cmd_ln,          "Link on a Linux disk: ln [-s] <target> <name>" },
    { "edit",        cmd_edit,        "Simple in-terminal text editor" },
    { "lspci",       cmd_lspci,       "List PCI devices" },
    { "ls-pci",      cmd_lspci,       "Same as lspci" },
    { "lsblk",       cmd_lsblk,       "List disks and their partitions" },
    { "lsusb",       cmd_lsusb,       "List USB devices" },
    { "sound",       cmd_sound,       "Sound device and volume: sound [all | 0-100 | mute | unmute]" },
    { "mount",       cmd_mount,       "List mounted disks" },
    { "umount",      cmd_umount,      "Detach a USB stick before removing it (umount /disk/usb0)" },
    { "run",         cmd_run,         "Execute user ELF binary (e.g. run /disk/fat0/bin/hello.elf)" },

    /* Network Commands */
    { "ifconfig",    cmd_ifconfig,    "Show network interface IP, MAC, gateway" },
    { "dhcp",        cmd_dhcp,        "Request IP configuration via DHCP" },
    { "ping",        cmd_ping,        "Send ICMP echo request to IP/host" },
    { "netstat",     cmd_netstat,     "Show active network sockets & statistics" },
    { "ss",          cmd_ss,          "Show ports, connections and the programs that own them" },
    { "who",         cmd_who,         "Show who is signed in (desktop, telnet, FTP)" },
    { "tcp",         cmd_tcp,         "Test TCP connection to host:port" },
    { "tcpdump",     cmd_tcpdump,     "Inspect raw captured network packets" },
    { "firewall",    cmd_firewall,    "Manage Layer-4 packet filter rules" }
};

#define COMMAND_COUNT (sizeof(g_commands) / sizeof(g_commands[0]))

const shell_command_t* shell_get_commands(uint32_t *count) {
    if (count) *count = COMMAND_COUNT;
    return g_commands;
}

const shell_command_t* shell_find_command(const char *name) {
    if (!name) return NULL;
    for (uint32_t i = 0; i < COMMAND_COUNT; i++) {
        if (kstrcmp(g_commands[i].name, name) == 0) {
            return &g_commands[i];
        }
    }
    return NULL;
}

int shell_dispatch(int argc, char **argv, char *out_buf, uint32_t out_max) {
    if (argc <= 0 || !argv || !argv[0] || argv[0][0] == '\0') {
        return 0;
    }

    /* 1. Check registered commands */
    const shell_command_t *cmd = shell_find_command(argv[0]);
    if (cmd) {
        return cmd->handler(argc, argv, out_buf, out_max);
    }

    /* 2. Fallback: $PATH içinde harici program ara (Linux execvp gibi) */
    char bin_path[ZX_PATH_MAX];
    if (shell_find_in_path(argv[0], bin_path, sizeof(bin_path)) == 0) {
        int status = 0;
        int err = shell_run_elf(bin_path, argc, argv, &status);
        if (err < 0) {
            cmd_printf(out_buf, out_max, "zerux: %s: calistirilamadi (errno %d)\n", bin_path, -err);
            return -1;
        }
        return status;
    }

    cmd_printf(out_buf, out_max, "zerux: command not found: '%s' (type 'help' for available commands)\n", argv[0]);
    return -1;
}
