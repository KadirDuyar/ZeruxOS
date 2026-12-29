/* =============================================================================
 * ZeruX OS — RAM (Volatile) User Filesystem for /user
 * File: kernel/fs/userfs.c
 * =============================================================================
 *
 * Simple writable in-memory filesystem mounted at /user.
 * Supports: mkdir (sub-directories), create file, write, read, rm (delete),
 * readdir, finddir.
 * Data is lost on reboot — purely for shell commands cd/mkdir/rm/edit.
 * =============================================================================
 */

#include "klog.h"
#include "userfs.h"
#include "cpu.h"
#include "zerux/abi.h"
#include "vfs.h"
#include "kheap.h"
#include "serial.h"
#include <stdint.h>
#include <stddef.h>

#define USERFS_MAX_NODES    64
#define USERFS_MAX_DATA     4096
#define USERFS_MAX_NAME     64

typedef struct userfs_node {
    char            name[USERFS_MAX_NAME];
    uint8_t         is_dir;
    uint8_t         deleted;
    uint32_t        parent_inode;
    uint8_t        *data;
    uint32_t        data_len;
    uint32_t        inode;
    uint32_t        open_count;    /* silinen düğüm ancak 0 iken yeniden kullanılır */
} userfs_node_t;

static userfs_node_t  g_nodes[USERFS_MAX_NODES];
static uint32_t       g_node_count = 0;

static int ufs_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return *(const unsigned char*)a - *(const unsigned char*)b;
}

static void ufs_strcpy(char *dst, const char *src, int maxn) {
    int i = 0;
    while (i < maxn - 1 && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

/* Silinmiş ve açık fd'si kalmamış düğümleri yeniden kullanır (kesmeler kapalı çağrılır) */
static userfs_node_t* ufs_alloc_node(void) {
    userfs_node_t *n = NULL;
    for (uint32_t i = 1; i < g_node_count && !n; i++) {
        if (g_nodes[i].deleted && g_nodes[i].open_count == 0) n = &g_nodes[i];
    }
    if (!n) {
        if (g_node_count >= USERFS_MAX_NODES) return NULL;
        n = &g_nodes[g_node_count];
        n->inode = g_node_count++;
    }
    n->data = NULL;
    n->data_len = 0;
    n->open_count = 0;
    return n;
}

static void ufs_drop_data(userfs_node_t *n) {
    if (n->data) kfree(n->data);
    n->data = NULL;
    n->data_len = 0;
}

static int32_t ufs_read_op(struct vfs_node *node, uint32_t offset, uint32_t size, uint8_t *buffer);
static int32_t ufs_write_op(struct vfs_node *node, uint32_t offset, uint32_t size, const uint8_t *buffer);
static struct dirent* ufs_readdir_op(struct vfs_node *node, uint32_t index);
static struct vfs_node* ufs_finddir_op(struct vfs_node *node, const char *name);

static int ufs_truncate_op(struct vfs_node *node, uint32_t size);
static void ufs_open_op(struct vfs_node *node);
static void ufs_close_op(struct vfs_node *node);
static int ufs_create_op(struct vfs_node *dir, const char *name);
static int ufs_mkdir_op(struct vfs_node *dir, const char *name);
static int ufs_unlink_op(struct vfs_node *dir, const char *name);
static int ufs_rmdir_op(struct vfs_node *dir, const char *name);

static vfs_node_ops_t g_ufs_dir_ops = {
    .read    = NULL,
    .write   = NULL,
    .readdir = ufs_readdir_op,
    .finddir = ufs_finddir_op,
    .create  = ufs_create_op,
    .mkdir   = ufs_mkdir_op,
    .unlink  = ufs_unlink_op,
    .rmdir   = ufs_rmdir_op,
    .open    = ufs_open_op,
    .close   = ufs_close_op,
};

static vfs_node_ops_t g_ufs_file_ops = {
    .read    = ufs_read_op,
    .write   = ufs_write_op,
    .readdir = NULL,
    .finddir = NULL,
    .open    = ufs_open_op,
    .close   = ufs_close_op,
    .truncate = ufs_truncate_op,
};

#define USERFS_MAX_VFS_NODES 64
static vfs_node_t    g_vfs_nodes[USERFS_MAX_VFS_NODES];
static struct dirent g_temp_dirent;

static vfs_node_t* ufs_get_vnode(uint32_t inode) {
    if (inode >= USERFS_MAX_VFS_NODES) return NULL;
    return &g_vfs_nodes[inode];
}

static int32_t ufs_read_op(struct vfs_node *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    if (node->inode >= g_node_count) return -1;
    userfs_node_t *n = &g_nodes[node->inode];
    uint32_t fl = irq_save();
    uint32_t len = n->data ? n->data_len : 0;       /* hiç yazılmamış dosya boştur, hata değil */
    uint32_t got = 0;
    if (offset < len) {
        got = len - offset;
        if (got > size) got = size;
        for (uint32_t i = 0; i < got; i++) buffer[i] = n->data[offset + i];
    }
    irq_restore(fl);
    return (int32_t)got;
}

static int32_t ufs_write_op(struct vfs_node *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    if (node->inode >= g_node_count) return -1;
    userfs_node_t *n = &g_nodes[node->inode];
    if (size == 0) return 0;
    /* Önce ofset sınanır: "MAX - offset" ancak offset < MAX iken anlamlıdır */
    if (offset >= USERFS_MAX_DATA) return -ZX_ENOSPC;
    if (size > USERFS_MAX_DATA - offset) size = USERFS_MAX_DATA - offset;

    uint32_t fl = irq_save();
    if (!n->data) n->data = (uint8_t*)kzalloc(USERFS_MAX_DATA);
    if (!n->data) { irq_restore(fl); return -1; }
    for (uint32_t i = 0; i < size; i++) n->data[offset + i] = buffer[i];
    if (offset + size > n->data_len) n->data_len = offset + size;
    node->length = n->data_len;
    irq_restore(fl);
    return (int32_t)size;
}

static int ufs_truncate_op(struct vfs_node *node, uint32_t size) {
    if (node->inode >= g_node_count) return -ZX_EIO;
    if (size > USERFS_MAX_DATA) return -ZX_ENOSPC;
    userfs_node_t *n = &g_nodes[node->inode];
    uint32_t fl = irq_save();
    if (!size) ufs_drop_data(n);
    else if (!n->data) n->data = (uint8_t *)kzalloc(USERFS_MAX_DATA);
    int ok = !size || n->data;
    if (ok) {                                       /* data_len'in ötesi hep sıfırdır */
        for (uint32_t i = size; size && i < n->data_len; i++) n->data[i] = 0;
        node->length = n->data_len = size;
    }
    irq_restore(fl);
    return ok ? 0 : -ZX_ENOMEM;
}

static void ufs_open_op(struct vfs_node *node) {
    if (node->inode < g_node_count) g_nodes[node->inode].open_count++;
}

/* Silinmiş bir dosyanın verisi son fd kapanınca bırakılır (vfs_close kesmeleri kapatır) */
static void ufs_close_op(struct vfs_node *node) {
    if (node->inode >= g_node_count) return;
    userfs_node_t *n = &g_nodes[node->inode];
    if (n->open_count > 0) n->open_count--;
    if (n->deleted && n->open_count == 0) ufs_drop_data(n);
}

static struct dirent* ufs_readdir_op(struct vfs_node *node, uint32_t index) {
    uint32_t parent_inode = node->inode;
    uint32_t found = 0;
    for (uint32_t i = 0; i < g_node_count; i++) {
        if (g_nodes[i].parent_inode == parent_inode && !g_nodes[i].deleted && g_nodes[i].inode != parent_inode) {
            if (found == index) {
                ufs_strcpy(g_temp_dirent.name, g_nodes[i].name, VFS_MAX_NAME_LEN);
                g_temp_dirent.ino = g_nodes[i].inode;
                return &g_temp_dirent;
            }
            found++;
        }
    }
    return NULL;
}

static struct vfs_node* ufs_finddir_op(struct vfs_node *node, const char *name) {
    uint32_t parent_inode = node->inode;
    for (uint32_t i = 0; i < g_node_count; i++) {
        if (g_nodes[i].parent_inode == parent_inode && !g_nodes[i].deleted
            && ufs_strcmp(g_nodes[i].name, name) == 0) {
            return ufs_get_vnode(i);
        }
    }
    return NULL;
}

/* ── Dizin işlemleri (0 | -ZX_Exxx) ─────────────────────────────────── */
static int ufs_add(struct vfs_node *dir, const char *name, int is_dir) {
    if (!name || !name[0]) return -ZX_EINVAL;
    uint32_t len = 0;
    while (name[len]) len++;
    if (len >= USERFS_MAX_NAME) return -ZX_ENAMETOOLONG;   /* kırpılan ad sonradan bulunamazdı */

    int r = -ZX_EEXIST;
    uint32_t fl = irq_save();
    if (!ufs_finddir_op(dir, name)) {
        userfs_node_t *n = ufs_alloc_node();
        r = n ? 0 : -ZX_ENOSPC;
        if (n) {
            ufs_strcpy(n->name, name, USERFS_MAX_NAME);
            n->is_dir       = (uint8_t)is_dir;
            n->deleted      = 0;
            n->parent_inode = dir->inode;
            vfs_node_t *v = &g_vfs_nodes[n->inode];
            ufs_strcpy(v->name, name, VFS_MAX_NAME_LEN);
            v->flags  = is_dir ? VFS_DIRECTORY : VFS_FILE;
            v->inode  = n->inode;
            v->length = 0;
            v->ops    = is_dir ? &g_ufs_dir_ops : &g_ufs_file_ops;
            v->ptr    = NULL;
            v->device_data = NULL;
        }
    }
    irq_restore(fl);
    return r;
}

static int ufs_remove(struct vfs_node *dir, const char *name, int want_dir) {
    int r = 0;
    uint32_t fl = irq_save();
    vfs_node_t *v = ufs_finddir_op(dir, name);
    if (!v)                                                      r = -ZX_ENOENT;
    else if (want_dir && !g_nodes[v->inode].is_dir)              r = -ZX_ENOTDIR;
    else if (!want_dir && g_nodes[v->inode].is_dir)              r = -ZX_EISDIR;
    else if (want_dir && ufs_readdir_op(v, 0))                   r = -ZX_ENOTEMPTY;
    else {
        userfs_node_t *n = &g_nodes[v->inode];
        n->deleted = 1;
        if (n->open_count == 0) ufs_drop_data(n);
    }
    irq_restore(fl);
    return r;
}

static int ufs_create_op(struct vfs_node *dir, const char *name) { return ufs_add(dir, name, 0); }
static int ufs_mkdir_op(struct vfs_node *dir, const char *name)  { return ufs_add(dir, name, 1); }
static int ufs_unlink_op(struct vfs_node *dir, const char *name) { return ufs_remove(dir, name, 0); }
static int ufs_rmdir_op(struct vfs_node *dir, const char *name)  { return ufs_remove(dir, name, 1); }

static vfs_node_t g_userfs_root_vnode;

void userfs_init(void) {
    userfs_node_t *root = ufs_alloc_node(); /* inode = 0 */
    ufs_strcpy(root->name, "user", USERFS_MAX_NAME);
    root->is_dir       = 1;
    root->deleted      = 0;
    root->parent_inode = 0;
    root->data         = NULL;
    root->data_len     = 0;

    vfs_node_t *v = &g_vfs_nodes[0];
    ufs_strcpy(v->name, "user", VFS_MAX_NAME_LEN);
    v->flags  = VFS_DIRECTORY;
    v->inode  = 0;
    v->length = 0;
    v->ops    = &g_ufs_dir_ops;
    v->ptr    = NULL;
    v->device_data = NULL;

    g_userfs_root_vnode = *v;
    vfs_register_mount("/user", &g_userfs_root_vnode);

    kdbg("vfs", "RAM-based writable filesystem mounted at /user");


}
