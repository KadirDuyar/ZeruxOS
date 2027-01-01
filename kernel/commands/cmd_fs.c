/* =============================================================================
 * ZeruX OS — Filesystem Shell Commands
 * File: kernel/commands/cmd_fs.c
 * =============================================================================
 */

#include "kenv.h"
#include "shell_cmd.h"
#include "vfs.h"
#include "blk.h"
#include "disk.h"
#include "fat32.h"
#include "ext2.h"
#include "usb.h"
#include "hda.h"
#include "pcm.h"
#include "zerux/abi.h"
#include "pci.h"
#include "elf.h"
#include "task.h"
#include "serial.h"
#include "keyboard.h"
#include "vga.h"
#include "libc.h"

char g_cwd[256] = "/";

/* g_cwd'ye göre mutlak, sadeleştirilmiş yol ("." ".." "//" temizlenir).
 * Geçersizse out boş kalır; vfs_* boş yolu "yok" sayar. */
void resolve_path(const char *input, char *out, size_t out_sz) {
    if (vfs_path_normalize(g_cwd, input, out, (uint32_t)out_sz) < 0) out[0] = '\0';
}

static const char *err_text(int err) {
    switch (-err) {
        case ZX_ENOENT:       return "no such file or directory";
        case ZX_EEXIST:       return "already exists";
        case ZX_ENOTDIR:      return "not a directory";
        case ZX_EISDIR:       return "is a directory";
        case ZX_ENOTEMPTY:    return "directory not empty";
        case ZX_ENOSPC:       return "no space left";
        case ZX_EBUSY:        return "in use";
        case ZX_EROFS:        return "not supported here (use /disk/fat0 or /user)";
        case ZX_ENAMETOOLONG: return "name too long (max 127 bytes)";
        case ZX_EINVAL:       return "invalid name";
        case ZX_EXDEV:        return "on another disk";
        case ZX_EPERM:        return "not supported on this disk";
        case ZX_ELOOP:        return "too many symbolic links";
        default:              return "I/O error";
    }
}

/* Dosyanın tamamını yazdırır. /wire/zero gibi bitmeyen aygıtlar için üst sınır var. */
int cmd_print_file(const char *path, char *out, uint32_t max) {
    int fd = vfs_open(path, 0);
    if (fd < 0) return -1;
    char buf[512];
    int32_t n = 0;
    uint32_t total = 0;
    shell_interrupt_requested = false;
    while (total < 65536 && !shell_interrupt_requested && (n = vfs_read(fd, buf, sizeof(buf) - 1)) > 0) {
        buf[n] = '\0';
        cmd_printf(out, max, "%s", buf);
        total += (uint32_t)n;
    }
    vfs_close(fd);
    return n < 0 ? -1 : 0;
}

int cmd_pwd(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    cmd_printf(out, max, "%s\n", g_cwd);
    return 0;
}

int cmd_cd(int argc, char **argv, char *out, uint32_t max) {
    char resolved[256];
    resolve_path((argc > 1) ? argv[1] : kenv_get("HOME") ? kenv_get("HOME") : "/", resolved, sizeof(resolved));

    vfs_node_t *node = vfs_lookup(resolved);
    if (!node || vfs_node_type(node) != VFS_DIRECTORY) {
        cmd_printf(out, max, "cd: '%s': %s\n", resolved, node ? "not a directory" : "no such directory");
        return -1;
    }
    for (size_t i = 0; i < sizeof(g_cwd); i++) g_cwd[i] = resolved[i];
    return 0;
}

int cmd_ls(int argc, char **argv, char *out, uint32_t max) {
    char target[256];
    if (argc > 1 && argv[1][0] != '-') {
        resolve_path(argv[1], target, sizeof(target));
    } else {
        size_t ci = 0;
        while (ci < 255 && g_cwd[ci]) { target[ci] = g_cwd[ci]; ci++; }
        target[ci] = '\0';
    }

    int fd = vfs_open(target, 0);
    if (fd < 0) {
        cmd_printf(out, max, "ls: cannot access '%s': No such directory\n", target);
        return -1;
    }

    cmd_printf(out, max, "\n--- [%s] ---\n", target);
    uint32_t idx = 0;
    struct dirent *d = NULL;
    while ((d = vfs_readdir(fd, idx++)) != NULL) {
        cmd_printf(out, max, "  %s\n", d->name);
    }
    vfs_close(fd);
    cmd_printf(out, max, "\n");
    return 0;
}

int cmd_cat(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) {
        cmd_printf(out, max, "Usage: cat <path>\n");
        return -1;
    }

    char resolved[256];
    resolve_path(argv[1], resolved, sizeof(resolved));

    cmd_printf(out, max, "\n--- [VFS CAT: %s] ---\n", resolved);
    if (cmd_print_file(resolved, out, max) < 0) {
        cmd_printf(out, max, "cat: cannot read '%s'\n", resolved);
        return -1;
    }
    cmd_printf(out, max, "----------------------------------\n");
    return 0;
}

/* mkdir / touch / rm: kullanıcı programlarıyla aynı VFS yolu (yetki, ad kuralı ve
 * "dolu dizin silinmez" denetimleri tek yerde) */
int cmd_mkdir(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) { cmd_printf(out, max, "Usage: mkdir <dirname>\n"); return -1; }
    char path[256];
    resolve_path(argv[1], path, sizeof(path));
    int r = vfs_mkdir(path);
    if (r < 0) { cmd_printf(out, max, "mkdir: '%s': %s\n", argv[1], err_text(r)); return -1; }
    cmd_printf(out, max, "mkdir: created '%s'\n", path);
    return 0;
}

int cmd_touch(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) { cmd_printf(out, max, "Usage: touch <filename>\n"); return -1; }
    char path[256];
    resolve_path(argv[1], path, sizeof(path));
    int r = vfs_create(path);
    if (r < 0 && r != -ZX_EEXIST) { cmd_printf(out, max, "touch: '%s': %s\n", argv[1], err_text(r)); return -1; }
    if (r == 0) cmd_printf(out, max, "touch: created '%s'\n", path);
    return 0;
}

/* Dosyayı ya da BOŞ dizini siler */
int cmd_rm(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) { cmd_printf(out, max, "Usage: rm <file or empty directory>\n"); return -1; }
    char path[256];
    resolve_path(argv[1], path, sizeof(path));
    int r = vfs_unlink(path);
    if (r == -ZX_EISDIR) r = vfs_rmdir(path);
    if (r < 0) { cmd_printf(out, max, "rm: '%s': %s\n", argv[1], err_text(r)); return -1; }
    cmd_printf(out, max, "rm: removed '%s'\n", path);
    return 0;
}

/* mv ESKI YENI: ext2'de var olan hedefin üstüne yazar */
int cmd_mv(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 3) { cmd_printf(out, max, "Usage: mv <old> <new>\n"); return -1; }
    char from[256], to[256];
    resolve_path(argv[1], from, sizeof(from));
    resolve_path(argv[2], to, sizeof(to));
    int r = vfs_rename(from, to);
    if (r < 0) cmd_printf(out, max, "mv: '%s': %s\n", argv[1], err_text(r));
    return r;
}

/* ln [-s] HEDEF AD: yalnızca ext2'de (/linux) */
int cmd_ln(int argc, char **argv, char *out, uint32_t max) {
    int soft = argc > 1 && !kstrcmp(argv[1], "-s");
    if (argc < 3 + soft) { cmd_printf(out, max, "Usage: ln [-s] <target> <name>\n"); return -1; }
    char target[256], path[256];
    resolve_path(argv[1 + soft], target, sizeof(target));
    resolve_path(argv[2 + soft], path, sizeof(path));
    int r = soft ? vfs_symlink(argv[2], path) : vfs_link(target, path);
    if (r < 0) cmd_printf(out, max, "ln: '%s': %s\n", path, err_text(r));
    return r;
}

int cmd_edit(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) {
        cmd_printf(out, max, "Usage: edit <filename>\n");
        return -1;
    }
    const char *name = argv[1];
    char full_path[256];
    resolve_path(name, full_path, sizeof(full_path));

    static char edit_buf[4096];
    uint32_t edit_pos = 0;

    vfs_node_t *node = vfs_lookup(full_path);
    if (node && vfs_node_type(node) != VFS_FILE) {
        cmd_printf(out, max, "edit: '%s': not a regular file\n", name);
        return -1;
    }
    if (node && node->length >= sizeof(edit_buf)) {      /* kaydedince gerisi silinirdi */
        cmd_printf(out, max, "edit: '%s' is too large (max %u bytes)\n", name, (uint32_t)sizeof(edit_buf) - 1);
        return -1;
    }
    if (node) {
        int fd = vfs_open(full_path, 0);
        int32_t n = 0;
        while (fd >= 0 && edit_pos < sizeof(edit_buf) - 1 &&
               (n = vfs_read(fd, edit_buf + edit_pos, sizeof(edit_buf) - 1 - edit_pos)) > 0) edit_pos += (uint32_t)n;
        if (fd >= 0) vfs_close(fd);
        if (fd < 0 || n < 0) { cmd_printf(out, max, "edit: cannot read '%s'\n", name); return -1; }
    }
    edit_buf[edit_pos] = '\0';

    serial_printf("--- edit: %s ---\n", name);
    serial_printf("Press 'q' to Quit (Discard). Press Ctrl+Q to Save & Exit.\n---\n");
    if (edit_pos > 0) serial_printf("%s", edit_buf);

    while (1) {
        char c = 0;
        if (keyboard_has_char()) c = keyboard_getchar();
        else if (serial_has_char()) c = serial_getchar();
        if (c == 0) { task_sleep_ms(10); continue; }

        if (c == 'q') {
            serial_printf("\n[EDIT] Aborted. Changes discarded.\n");
            return 0;
        }
        if (c == 0x11) break; /* Ctrl+Q -> Save */
        if (c == '\r') c = '\n';

        if (c == '\b' || c == 0x7F) {
            if (edit_pos > 0) {
                edit_pos--;
                edit_buf[edit_pos] = '\0';
                serial_putchar('\b'); serial_putchar(' '); serial_putchar('\b');
                vga_putchar('\b');
            }
        } else if ((c >= 32 && c <= 126) || c == '\n' || c == '\t') {
            if (edit_pos < 4095) {
                edit_buf[edit_pos++] = c;
                edit_buf[edit_pos] = '\0';
                if (c == '\n') serial_printf("\n");
                else { serial_putchar(c); vga_putchar(c); }
            }
        }
    }

    int r = vfs_create(full_path);
    int wfd = (r == 0 || r == -ZX_EEXIST) ? vfs_open(full_path, 1) : -1;
    bool ok = wfd >= 0 && vfs_truncate(wfd, 0) == 0 &&
              (edit_pos == 0 || vfs_write(wfd, edit_buf, edit_pos) == (int32_t)edit_pos);
    if (wfd >= 0) vfs_close(wfd);
    if (!ok) {
        cmd_printf(out, max, "\n[EDIT] '%s' could not be saved: %s\n", name,
                   (r < 0 && r != -ZX_EEXIST) ? err_text(r) : "write error");
        return -1;
    }
    cmd_printf(out, max, "\n[EDIT] '%s' saved (%u bytes).\n", name, edit_pos);
    return 0;
}

/* Bağlı diskler */
int cmd_mount(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    char path[16];
    blk_dev_t dev;
    for (uint32_t i = 0; fat32_volume(i, path, sizeof(path), &dev) >= 0; i++)
        if (path[0]) cmd_printf(out, max, "  %s  %u MB FAT32 (disk %s, %u MB)\n", path, fat32_size_mb(path), dev.name, dev.sectors / 2048);
    int ro = 0;
    uint32_t mb = ext2_size_mb(LINUX_DIR, &ro);
    if (mb) cmd_printf(out, max, "  %s  %u MB ext2%s (disk %s)\n", LINUX_DIR, mb, ro ? " read-only" : "", disk_system()->name);
    return 0;
}

int cmd_umount(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) { cmd_printf(out, max, "Usage: umount /disk/usb0\n"); return -1; }
    char path[256];
    resolve_path(argv[1], path, sizeof(path));
    int r = kstrcmp(path, LINUX_DIR) ? fat32_unmount(path) : ext2_unmount(path, 0);
    if (r < 0) { cmd_printf(out, max, "umount: '%s': %s\n", path, r == -ZX_EINVAL ? "not a mounted disk" : err_text(r)); return -1; }
    cmd_printf(out, max, "umount: '%s' %s\n", path, kstrcmp(path, LINUX_DIR) ? "can be removed" : "closed");
    return 0;
}

int cmd_lsusb(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    usb_device_t d;
    int r, n = 0;
    for (uint32_t i = 0; (r = usb_device_info(i, &d)) >= 0; i++) {
        if (!r) continue;
        const char *drv = "no driver";
        for (int k = 0; k < USB_MAX_IFACES; k++) if (d.bind[k].drv) { drv = d.bind[k].drv->name; break; }
        cmd_printf(out, max, "  %s device %u  %s %u  %x:%x  %s  %s%s%s\n", d.hc->name, d.address, d.parent ? "hub port" : "port", d.port,
                   d.vendor, d.product, usb_speed_name(d.speed), drv, d.name[0] ? "  " : "", d.name);
        n++;
    }
    if (!n) cmd_printf(out, max, "  no USB devices\n");
    return 0;
}

int cmd_sound(int argc, char **argv, char *out, uint32_t max) {
    if (argc > 1 && kstrcmp(argv[1], "all") != 0) {
        char set[16] = "volume ";
        uint32_t n = 7;
        for (const char *p = argv[1]; *p && n < sizeof(set) - 1; p++) set[n++] = *p;
        if (pcm_control(!kstrcmp(argv[1], "mute") ? "mute 1" : !kstrcmp(argv[1], "unmute") ? "mute 0" : set) < 0) {
            cmd_printf(out, max, "Usage: sound [all | 0-100 | mute | unmute]\n");
            return -1;
        }
    }
    cmd_printf(out, max, "  volume %u%s\n", pcm_volume(), pcm_muted() ? ", muted" : "");
    if (!hda_present()) {
        cmd_printf(out, max, "  no sound device%s\n", hda_state() == HDA_OFF ? " (sound=0 in boot.cfg)" : hda_state() == HDA_FAILED ?
                   " (card found but not usable, see dmesg)" : "");
        return -1;
    }
    hda_dump(out, max, argc > 1 && kstrcmp(argv[1], "all") == 0);
    cmd_printf(out, max, "  %u ms played, %u ms queued, %u late writes, %u interrupts\n", hda_pcm_played() / (HDA_RATE / 1000),
               hda_pcm_queued() / (HDA_RATE / 1000), hda_pcm_underruns(), hda_irq_count());
    return 0;
}

/* Diskler ve bölümleri. FAT32 ve sistem diskindeki ext2 açılır; ötekilerin adı bilinir, içi okunmaz */
int cmd_lsblk(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    const blk_dev_t *d;
    const char *fs;
    uint32_t mb;
    for (uint32_t i = 0; (d = disk_get(i)); i++) {
        cmd_printf(out, max, "  %s  %u MB  %s%s\n", d->name, d->sectors / 2048, d->model ? d->model : "", d == disk_system() ? "  (system disk)" : "");
        for (uint32_t k = 0; (fs = disk_part(i, k, &mb)); k++) cmd_printf(out, max, "    part %u  %7u MB  %s\n", k + 1, mb, fs);
    }
    char path[16];
    blk_dev_t v;
    for (uint32_t i = 0; fat32_volume(i, path, sizeof(path), &v) >= 0; i++)
        if (path[0]) cmd_printf(out, max, "  %s  open as %s  %u MB\n", v.name, path, fat32_size_mb(path));
    if ((mb = ext2_size_mb(LINUX_DIR, NULL))) cmd_printf(out, max, "  %s  open as %s  %u MB\n", disk_system()->name, LINUX_DIR, mb);
    return 0;
}

int cmd_lspci(int argc, char **argv, char *out, uint32_t max) {
    (void)argc; (void)argv;
    const pci_device_t *p;
    for (uint32_t i = 0; (p = pci_get(i)) != NULL; i++)
        cmd_printf(out, max, "  %02x:%02x.%u  %04x:%04x  class %02x.%02x\n", p->bus, p->device, p->function,
                   p->vendor_id, p->device_id, p->class_id, p->subclass_id);
    return 0;
}

int cmd_run(int argc, char **argv, char *out, uint32_t max) {
    if (argc < 2) {
        cmd_printf(out, max, "Usage: run <path> (e.g. run /disk/fat0/bin/hello.elf)\n");
        return -1;
    }

    char resolved[256];
    resolve_path(argv[1], resolved, sizeof(resolved));

    int exit_code = 0;
    int err = shell_run_elf(resolved, argc - 1, &argv[1], &exit_code);
    if (err < 0) {
        cmd_printf(out, max, "run: failed to execute '%s' (errno %d)\n", resolved, -err);
        return -1;
    }
    cmd_printf(out, max, "[SHELL] '%s' exited with code %d.\n", resolved, exit_code);
    return exit_code;
}
