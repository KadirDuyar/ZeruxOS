/* =============================================================================
 * ZeruX OS — Process & Service Shell Commands
 * File: kernel/commands/cmd_task.c
 * =============================================================================
 */

#include "shell_cmd.h"
#include "libc.h"
#include "task.h"
#include "cpu.h"

int cmd_ps(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    if (cmd_print_file("/live/tasks", out, max) == 0) return 0;
    cmd_printf(out, max, "ps: failed to read /live/tasks\n");
    return -1;
}

int cmd_meminfo(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    if (cmd_print_file("/live/meminfo", out, max) == 0) return 0;
    cmd_printf(out, max, "meminfo: failed to read /live/meminfo\n");
    return -1;
}

int cmd_kill(int argc, char **argv, char *out, uint32_t max) {
    uint32_t pid = 0;
    const char *p = argc == 2 ? argv[1] : "";
    while (*p >= '0' && *p <= '9' && pid < 100000000u) pid = pid * 10 + (uint32_t)(*p++ - '0');
    if (argc != 2 || *p || pid == 0) {
        cmd_printf(out, max, "Usage: kill <pid>\n");
        return -1;
    }

    task_t *self = task_get_current();
    if ((self && self->pid == pid) || task_kill_user(pid, NULL) < 0) {
        cmd_printf(out, max, "kill: %u: no such user process\n", pid);
        return -1;
    }
    return 0;
}

int cmd_service(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 3) {
        cmd_printf(out, max, "Usage: service <name> <action>\n");
        cmd_printf(out, max, "Examples:\n");
        cmd_printf(out, max, "  service network restart\n");
        return -1;
    }

    const char *service = argv[1];
    const char *action  = argv[2];

    if (kstrcmp(service, "network") == 0 && kstrcmp(action, "restart") == 0) {
        cmd_printf(out, max, "[SERVICE] Restarting Network Stack...\n");
        extern void net_load_config(void);
        net_load_config();
        return 0;
    }

    cmd_printf(out, max, "service: Unknown service '%s' or action '%s'\n", service, action);
    return -1;
}
