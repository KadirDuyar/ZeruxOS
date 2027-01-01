/* =============================================================================
 * ZeruX OS — Virtual File System (VFS) Core Abstraction Header
 * File: kernel/include/vfs.h
 * =============================================================================
 *
 * "Her Şey Bir Dosyadır" (Everything is a file) Unix Felsefesi:
 *   - Dosyalar, Cihazlar (/dev), Canlı Teşhisler (/proc) ve Diskler (FAT32)
 *     aynı vfs_node_t ve vnode opsiyonel fonksiyon arayüzü üzerinden okunup yazılır.
 * =============================================================================
 */

#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include <stddef.h>
#include "poll.h"

#define VFS_MAX_PATH_LEN  256
#define VFS_MAX_NAME_LEN  128
#define VFS_MAX_FDS       2048

/* VFS Node Tipleri */
#define VFS_FILE        0x01
#define VFS_DIRECTORY   0x02
#define VFS_CHARDEVICE  0x03
#define VFS_BLOCKDEVICE 0x04
#define VFS_PIPE        0x05
#define VFS_SYMLINK     0x06
#define VFS_MOUNTPOINT  0x08

/* Dirent (Directory Entry) Yapısı */
struct dirent {
    char     name[VFS_MAX_NAME_LEN];
    uint32_t ino;
};

struct vfs_node;

/* İzin, sahip ve zamanlar (1970'ten beri saniye) */
typedef struct {
    uint32_t mode;                       /* ZX_S_IF* | 07777 */
    uint32_t uid, gid, links, sectors;   /* sectors: diskte tuttuğu 512 baytlık yer */
    uint32_t atime, mtime, ctime;
} vfs_attr_t;
#define VFS_SET_MODE   0x01u             /* setattr: hangi alanlar değişecek */
#define VFS_SET_UID    0x02u
#define VFS_SET_GID    0x04u
#define VFS_SET_ATIME  0x08u
#define VFS_SET_MTIME  0x10u

/* VFS Operasyon Tablosu (Function Pointer Class Vnode) */
typedef struct {
    int32_t  (*read)(struct vfs_node *node, uint32_t offset, uint32_t size, uint8_t *buffer);
    int32_t  (*write)(struct vfs_node *node, uint32_t offset, uint32_t size, const uint8_t *buffer);
    void     (*open)(struct vfs_node *node);
    void     (*close)(struct vfs_node *node);
    struct dirent* (*readdir)(struct vfs_node *node, uint32_t index);
    struct vfs_node* (*finddir)(struct vfs_node *node, const char *name);
    int      (*poll)(struct vfs_node *node, short events); /* Poll callback for epoll/select */
    uint32_t (*pulse)(struct vfs_node *node, short events);    /* POLLIN ya da POLLOUT için yeni bir şey oldukça değişen sayı; NULL: genel sayaç */
    /* Dizin işlemleri (Linux inode_operations karşılığı). NULL = desteklenmiyor (EROFS).
     * Başarıda 0, hatada -ZX_Exxx döner. */
    int      (*create)(struct vfs_node *dir, const char *name);
    int      (*mkdir)(struct vfs_node *dir, const char *name);
    int      (*unlink)(struct vfs_node *dir, const char *name);
    int      (*rmdir)(struct vfs_node *dir, const char *name);
    int      (*truncate)(struct vfs_node *node, uint32_t size);     /* boyu ayarlar; büyüyen yer sıfırdır */
    int              (*sync)(struct vfs_node *node);        /* biriken yazmaları diske indir */
    int      (*rename)(struct vfs_node *odir, const char *oname, struct vfs_node *ndir, const char *nname);
    int32_t  (*readlink)(struct vfs_node *node, char *out, uint32_t size);      /* bağın hedefi, '\0' eklenmez: bayt | -errno */
    int      (*symlink)(struct vfs_node *dir, const char *name, const char *target);
    int      (*link)(struct vfs_node *dir, const char *name, struct vfs_node *target);
    int      (*getattr)(struct vfs_node *node, vfs_attr_t *out);
    int      (*setattr)(struct vfs_node *node, const vfs_attr_t *in, uint32_t what);      /* what: VFS_SET_* */
} vfs_node_ops_t;

#define VFS_KEEPS       0x10        /* dosya sistemi silinen ama açık duran dosyanın içeriğini saklar: mmap onu sonradan okuyabilir */

/* VFS Node Yapısı (Linux inode Karşılığı) */
typedef struct vfs_node {
    char            name[VFS_MAX_NAME_LEN];
    uint32_t        flags;
    int             nonblock;   /* O_NONBLOCK: yalnızca düğümü tek açık dosyanın olanlar (boru, soket, eventfd, olay kanalı) bakar */
    uint32_t        inode;
    uint32_t        length;     /* Bayt cinsinden dosya boyutu */
    vfs_node_ops_t *ops;        /* Sürücüye özgü read/write/readdir fonksiyon tablosu */
    struct vfs_node *ptr;        /* Mountpoint ise hedef kök node */
    void            *device_data;/* Sürücüye özgü özel veri pointer'ı */
    struct filemap  *map;        /* eşlenmiş dosyanın RAM'deki sayfaları (filemap.c) */
} vfs_node_t;

/* Public VFS API Bildirimleri */
void        vfs_init(void);
int         vfs_register_mount(const char *path, vfs_node_t *root_node);
void        vfs_unregister_mount(const vfs_node_t *root_node);
vfs_node_t* vfs_lookup(const char *path);             /* sembolik bağları izler; mutlak hedef, bağın biriminin kökünden başlar */
vfs_node_t* vfs_lookup_link(const char *path);        /* son bileşen bağsa bağın kendisi (lstat, readlink) */
/* Yolun bağsız hâli. 0 | -ENOENT (out yine tamdır: açılacak ya da bulunamayan dosyanın gerçek yolu) | -errno */
int  vfs_real(const char *path, int follow_last, char out[256]);
int  vfs_lookup_error(void);                 /* bu görevin son vfs_lookup'ı NULL döndüyse nedeni: -ZX_ENOENT, -ZX_EIO */
void vfs_set_lookup_error(int err);          /* dosya sistemi finddir'inden */
/* vfs_lookup'ın döndürdüğü düğüm açılmadan da kullanılır: dosya sistemi kaydını, onu bulmuş olabilecek çağrı bitmeden
 * başka dosyaya veremez. Kayda her dokunuşta stamp = vfs_node_stamp(); vfs_node_held(stamp, oldest) ise dokunulmaz. */
uint32_t    vfs_node_stamp(void);
static inline int vfs_node_held(uint32_t stamp, uint32_t oldest) { return oldest && (int32_t)(stamp - oldest) >= 0; }
int32_t     vfs_alloc_fd(vfs_node_t *node, uint32_t flags);
vfs_node_t* vfs_get_node(int32_t fd);
int32_t     vfs_open(const char *path, uint32_t flags);
int32_t vfs_read(int32_t fd, void *buffer, uint32_t size);
int32_t vfs_pread(int32_t fd, void *buffer, uint32_t size, uint32_t offset);     /* fd'nin yerini değiştirmez */
int32_t vfs_write(int32_t fd, const void *buffer, uint32_t size);
int32_t vfs_pwrite(int32_t fd, const void *buffer, uint32_t size, uint32_t offset);
int32_t vfs_close(int32_t fd);
int     vfs_sync(int32_t fd);              /* kapatırken: son sahibiyse yazılanları diske indirir: 0 | -errno */
int     vfs_fsync(int32_t fd);             /* her durumda diske indirir */

struct pollfd;
struct timeval;
struct dirent* vfs_readdir(int32_t fd, uint32_t index);

/* ── Aşama 1 (POSIX) yardımcıları ───────────────────────────────────────── */
/* Global fd'ye ek referans (dup / fork-benzeri miras). vfs_close() referansı
 * düşürür; node yalnızca son referans kapandığında gerçekten kapanır. */
int32_t     vfs_fd_ref(int32_t fd);
uint32_t    vfs_fd_refs(int32_t fd);
void        vfs_watch(int32_t fd);           /* son kapanışta epoll_forget() çağrılsın */
/* Klasör fd'sinin açıldığı yol: Linux programı ona göre yol verir. Klasörün adı sonradan değişirse eskisini gösterir */
int         vfs_fd_set_path(int32_t fd, const char *path);
const char *vfs_fd_path(int32_t fd);         /* NULL: yazılmamış */
uint32_t    vfs_fd_flags(int32_t fd);
void        vfs_fd_set_flags(int32_t fd, uint32_t flags);   /* yalnızca O_NONBLOCK ve O_APPEND */
int32_t     vfs_lseek(int32_t fd, int32_t offset, int whence);  /* yeni ofset | -errno */
int         vfs_truncate(int32_t fd, uint32_t size);            /* boyunu ayarla: 0 | -errno */
int32_t     vfs_seek_end(int32_t fd);                           /* O_APPEND için */

/* Node tipi: VFS_FILE, VFS_DIRECTORY, VFS_CHARDEVICE, VFS_BLOCKDEVICE, VFS_PIPE, VFS_SYMLINK */
uint32_t    vfs_node_type(const vfs_node_t *node);

/* cwd'ye göre göreli/mutlak yolu normalize eder ("." ".." "//" temizlenir).
 * 0 veya -errno döner. out her zaman '/' ile başlar. */
int         vfs_path_normalize(const char *cwd, const char *in, char *out, uint32_t out_sz);

/* Mutlak yollar üzerinde dizin işlemleri (0 | -errno) */
int         vfs_create(const char *abs_path);
int         vfs_mkdir(const char *abs_path);
int         vfs_unlink(const char *abs_path);
int         vfs_rmdir(const char *abs_path);
int         vfs_rename(const char *abs_old, const char *abs_new);   /* hedef varsa FAT32 -EEXIST verir, ext2 üstüne yazar; başka diskse -EXDEV */
int         vfs_symlink(const char *target, const char *abs_path);
int         vfs_link(const char *abs_old, const char *abs_new);
vfs_node_t* vfs_get_mount_info(uint32_t index, const char **out_path);

#endif /* VFS_H */
