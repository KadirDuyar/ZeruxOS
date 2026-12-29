/* =============================================================================
 * ZeruX OS — Virtual Device File System (devfs) Implementation
 * File: kernel/fs/devfs.c
 * =============================================================================
 *
 * Sanal Cihaz Dosya Sistemi (/dev):
 *   - /dev/serial0 -> Seri Port (COM1) Karakter Cihazı
 *   - /dev/kbd     -> PS/2 Klavye Karakter Cihazı
 *   - /dev/null    -> Unix Data Sink (Tüm yazılanları yutar)
 *   - /dev/zero    -> Unix Zero Generator (Sürekli 0x00 üretir)
 *   - /dev/random  -> Güvenli rastgele baytlar (hazır olana dek bekler)
 * =============================================================================
 */

#include "klog.h"
#include "devfs.h"
#include "vfs.h"
#include "serial.h"
#include "keyboard.h"
#include "kheap.h"
#include "random.h"

#define DEVFS_MAX_DEVICES 5

static vfs_node_t g_dev_nodes[DEVFS_MAX_DEVICES];
static struct dirent g_dev_dirents[DEVFS_MAX_DEVICES];

/* String Helpers */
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

/* =============================================================================
 * Device Read / Write Callbacks
 * =============================================================================
 */
static int32_t serial0_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    (void)node; (void)offset;
    for (uint32_t i = 0; i < size; i++) {
        serial_putchar((char)buffer[i]);
    }
    return size;
}

static int32_t kbd_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node; (void)offset;
    uint32_t count = 0;
    while (count < size && keyboard_has_char()) {
        buffer[count++] = (uint8_t)keyboard_getchar();
    }
    return count;
}

static int32_t null_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node; (void)offset; (void)size; (void)buffer;
    return 0; /* EOF */
}

static int32_t null_write(vfs_node_t *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    (void)node; (void)offset; (void)buffer;
    return size; /* Discarded */
}

static int32_t zero_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node; (void)offset;
    for (uint32_t i = 0; i < size; i++) {
        buffer[i] = 0x00;
    }
    return size;
}

static int32_t random_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)node; (void)offset;
    random_wait();
    for (uint32_t done = 0; done < size; done += 256) random_bytes(buffer + done, size - done < 256 ? size - done : 256);
    return size;
}

/* Device Operations Structs */
static vfs_node_ops_t g_serial0_ops = { .write = serial0_write };
static vfs_node_ops_t g_kbd_ops     = { .read  = kbd_read };
static vfs_node_ops_t g_null_ops    = { .read  = null_read, .write = null_write };
static vfs_node_ops_t g_zero_ops    = { .read  = zero_read };
static vfs_node_ops_t g_random_ops  = { .read  = random_read };

/* =============================================================================
 * /dev Directory Callbacks (finddir & readdir)
 * =============================================================================
 */
static vfs_node_t* devfs_finddir(vfs_node_t *node, const char *name) {
    (void)node;
    for (int i = 0; i < DEVFS_MAX_DEVICES; i++) {
        if (kstrcmp(g_dev_nodes[i].name, name) == 0) {
            return &g_dev_nodes[i];
        }
    }
    return NULL;
}

static struct dirent* devfs_readdir(vfs_node_t *node, uint32_t index) {
    (void)node;
    if (index >= DEVFS_MAX_DEVICES) return NULL;
    return &g_dev_dirents[index];
}

static vfs_node_ops_t g_devfs_root_ops = {
    .finddir = devfs_finddir,
    .readdir = devfs_readdir
};

static vfs_node_t g_devfs_root = {
    .name   = "dev",
    .flags  = VFS_DIRECTORY,
    .inode  = 0,
    .length = 0,
    .ops    = &g_devfs_root_ops,
    .ptr    = NULL,
    .device_data = NULL
};

/* =============================================================================
 * devfs_init() — /dev Cihaz Dosya Sistemini Oluşturur ve Mount Eder
 * =============================================================================
 */
void devfs_init(void) {
    static const struct { const char *name; vfs_node_ops_t *ops; } dev[DEVFS_MAX_DEVICES] = {
        { "serial0", &g_serial0_ops }, { "kbd", &g_kbd_ops }, { "null", &g_null_ops }, { "zero", &g_zero_ops }, { "random", &g_random_ops },
    };
    for (uint32_t i = 0; i < DEVFS_MAX_DEVICES; i++) {
        kstrncpy(g_dev_nodes[i].name, dev[i].name, VFS_MAX_NAME_LEN);
        g_dev_nodes[i].flags = VFS_CHARDEVICE;
        g_dev_nodes[i].inode = i + 1;
        g_dev_nodes[i].ops   = dev[i].ops;
        kstrncpy(g_dev_dirents[i].name, dev[i].name, VFS_MAX_NAME_LEN);
        g_dev_dirents[i].ino = i + 1;
    }

    /* VFS'e "/wire" olarak mount et */
    vfs_register_mount("/wire", &g_devfs_root);

    kdbg("vfs", "Mounted dynamic devices: /wire/serial0, /wire/kbd, /wire/null, /wire/zero, /wire/random");
}
