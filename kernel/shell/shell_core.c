/* =============================================================================
 * ZeruX OS — Interactive Shell REPL & Line Reader
 * File: kernel/shell/shell_core.c
 * =============================================================================
 */

#include "shell.h"
#include "shell_cmd.h"
#include "task.h"
#include "serial.h"
#include "keyboard.h"
#include "vga.h"
#include "libc.h"
#include "timer.h"
#include "vfs.h"

#define HISTORY_MAX 10
static char g_history[HISTORY_MAX][SHELL_MAX_LINE];
static int  g_hist_count = 0;
static int  g_hist_current = -1;

static char g_line_buf[SHELL_MAX_LINE];
static uint32_t g_line_pos = 0;
static int g_esc_state = 0;

/* 0 = BOTH, 1 = UART, 2 = GUI */
static int s_shell_backend = 1;

void shell_execute_command(const char *cmdline) {
    if (!cmdline || cmdline[0] == '\0') return;

    int argc = 0;
    char *argv[SHELL_MAX_ARGS];
    char work_buf[SHELL_MAX_LINE];

    if (shell_tokenize(cmdline, &argc, argv, work_buf, sizeof(work_buf)) == 0) {
        shell_dispatch(argc, argv, NULL, 0);
    }
}

int shell_execute_command_to_buffer(const char *cmdline, char *out_buf, uint32_t max_len) {
    if (!cmdline || cmdline[0] == '\0' || !out_buf || max_len == 0) return -1;
    out_buf[0] = '\0';

    int argc = 0;
    char *argv[SHELL_MAX_ARGS];
    char work_buf[SHELL_MAX_LINE];

    if (shell_tokenize(cmdline, &argc, argv, work_buf, sizeof(work_buf)) == 0) {
        shell_dispatch(argc, argv, out_buf, max_len);
        return (int)kstrlen(out_buf);
    }
    return 0;
}

static void shell_prompt(void) {
    serial_printf("zerux:%s# ", g_cwd);
}

/* ── Kilit ──────────────────────────────────────────────────────────────────
 * cfg/console.cfg "LOCK=1" ise komutlar system'in parolasını ister. Parolayı conlock.elf sorar;
 * o çalışmazsa konsol kapalı kalır. */
#define LOCK_IDLE_MS (10u * 60u * 1000u)
static int s_open;                       /* bu oturumda parola girildi */

static int lock_wanted(void) {
    char text[16];
    int fd = vfs_open("/disk/fat0/cfg/console.cfg", 0);
    if (fd < 0) return 0;                /* dosya yok: varsayılan kapalı */
    int n = vfs_read(fd, text, sizeof(text) - 1);
    vfs_close(fd);
    text[n > 0 ? n : 0] = '\0';
    return kstrncmp(text, "LOCK=1", 6) == 0;
}

/* 1 = şimdi soruldu ve açıldı, 0 = zaten açık */
static int lock_wait(void) {
    if (!lock_wanted()) { s_open = 0; return 0; }
    if (s_open) return 0;
    char *argv[] = { "conlock", NULL };
    int code = -1;
    while (shell_run_elf("/disk/fat0/bin/conlock.elf", 1, argv, &code) < 0 || code != 0) {
        serial_printf("The console is locked.\n");
        task_sleep_ms(3000);
        code = -1;
    }
    g_hist_count = 0;
    g_hist_current = -1;
    s_open = 1;
    return 1;
}

static void shell_task_entry(void) {
    task_sleep_ms(500);

    g_cwd[0] = '/';
    g_cwd[1] = '\0';

    s_shell_backend = 1; /* UART Mode by default */
    serial_printf("ZeruX kernel console - 'help' lists the commands.\n");
    lock_wait();
    shell_prompt();
    uint32_t last = timer_get_uptime_ms();

    g_line_pos = 0;
    g_line_buf[0] = '\0';

    while (1) {
        char c = 0;

        if (s_shell_backend == 2 && keyboard_has_char()) c = keyboard_getchar();
        else if (s_shell_backend == 1 && serial_has_char()) c = serial_getchar();
        else if (s_shell_backend == 0) {
            if (keyboard_has_char()) c = keyboard_getchar();
            else if (serial_has_char()) c = serial_getchar();
        }

        if (c == 0) {
            if (s_open && timer_get_uptime_ms() - last > LOCK_IDLE_MS) {
                s_open = 0;
                g_line_pos = 0;
                serial_printf("\n");
                lock_wait();
                shell_prompt();
                last = timer_get_uptime_ms();
            }
            task_sleep_ms(10);
            continue;
        }
        last = timer_get_uptime_ms();

        /* ANSI Escape Sequence Parser */
        if (g_esc_state == 0) {
            if (c == 27) { g_esc_state = 1; continue; }
        } else if (g_esc_state == 1) {
            if (c == '[') { g_esc_state = 2; continue; }
            else { g_esc_state = 0; }
        } else if (g_esc_state == 2) {
            g_esc_state = 0;
            if (c == 'A') { /* UP Arrow: Previous command */
                if (g_hist_count > 0) {
                    if (g_hist_current == -1) g_hist_current = g_hist_count - 1;
                    else if (g_hist_current > 0) g_hist_current--;

                    while (g_line_pos > 0) {
                        serial_putchar('\b'); serial_putchar(' '); serial_putchar('\b');
                        vga_putchar('\b');
                        g_line_pos--;
                    }
                    const char *cmd = g_history[g_hist_current];
                    while (*cmd && g_line_pos < SHELL_MAX_LINE - 1) {
                        g_line_buf[g_line_pos++] = *cmd;
                        serial_putchar(*cmd);
                        vga_putchar(*cmd);
                        cmd++;
                    }
                    g_line_buf[g_line_pos] = '\0';
                }
                continue;
            } else if (c == 'B') { /* DOWN Arrow: Next command */
                if (g_hist_count > 0 && g_hist_current != -1) {
                    if (g_hist_current < g_hist_count - 1) {
                        g_hist_current++;
                        while (g_line_pos > 0) {
                            serial_putchar('\b'); serial_putchar(' '); serial_putchar('\b');
                            vga_putchar('\b');
                            g_line_pos--;
                        }
                        const char *cmd = g_history[g_hist_current];
                        while (*cmd && g_line_pos < SHELL_MAX_LINE - 1) {
                            g_line_buf[g_line_pos++] = *cmd;
                            serial_putchar(*cmd);
                            vga_putchar(*cmd);
                            cmd++;
                        }
                        g_line_buf[g_line_pos] = '\0';
                    } else {
                        g_hist_current = -1;
                        while (g_line_pos > 0) {
                            serial_putchar('\b'); serial_putchar(' '); serial_putchar('\b');
                            vga_putchar('\b');
                            g_line_pos--;
                        }
                        g_line_buf[0] = '\0';
                    }
                }
                continue;
            }
        }

        /* Handle Enter */
        if (c == '\n' || c == '\r') {
            serial_printf("\n");
            vga_putchar('\n');
            g_line_buf[g_line_pos] = '\0';

            int lock = !kstrcmp(g_line_buf, "lock");         /* "lock": parola yeniden sorulsun */
            if (lock) s_open = 0;
            if (!lock_wait() && !lock && g_line_pos > 0) {   /* kilitliyken yazılmış satır çalışmaz */
                if (g_hist_count < HISTORY_MAX) {
                    kstrcpy(g_history[g_hist_count++], g_line_buf);
                } else {
                    for (int i = 1; i < HISTORY_MAX; i++) kstrcpy(g_history[i - 1], g_history[i]);
                    kstrcpy(g_history[HISTORY_MAX - 1], g_line_buf);
                }
                g_hist_current = -1;
                shell_execute_command(g_line_buf);
            }

            g_line_pos = 0;
            g_line_buf[0] = '\0';
            shell_prompt();
            last = timer_get_uptime_ms();
            continue;
        }

        /* Handle Backspace */
        if (c == '\b' || c == 0x7F) {
            if (g_line_pos > 0) {
                g_line_pos--;
                g_line_buf[g_line_pos] = '\0';
                serial_putchar('\b');
                serial_putchar(' ');
                serial_putchar('\b');
                vga_putchar('\b');
            }
            continue;
        }

        /* Regular printable character */
        if (c >= 32 && c <= 126) {
            if (g_line_pos < SHELL_MAX_LINE - 1) {
                g_line_buf[g_line_pos++] = c;
                g_line_buf[g_line_pos] = '\0';
                serial_putchar(c);
                vga_putchar(c);
            }
        }
    }
}

void shell_init(void) {
    kthread_create(shell_task_entry, "console");
}
