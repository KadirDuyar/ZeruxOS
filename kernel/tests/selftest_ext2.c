/* =============================================================================
 * ZeruX OS — ext2 testleri (bellekteki diskte)
 * File: kernel/tests/selftest_ext2.c
 * =============================================================================
 * Diskteki biçimin doğruluğunu asıl "make test-ext2" denetler (Linux'un e2fsck ve debugfs'i).
 * Burada davranış, hata yolları ve bozuk diskler sınanır. Her şey silinince boş blok ve inode
 * sayıları ilk hâline dönmelidir: kayıp ya da iki kez bırakılan blok böyle görünür.
 */
#include "blk.h"
#include "ext2.h"
#include "kheap.h"
#include "libc.h"
#include "net.h"
#include "vfs.h"
#include "zerux/abi.h"
#include <stdbool.h>

typedef bool (*chk_t)(bool cond, const char *what);

#define DIR     "/ktest2"
#define MB2     (2u << 20)
#define SECTORS (MB2 / 512)
#define PART    8u                       /* bölüm diskin başında değil: kayma hatası görünsün */
#define INODES  256u                     /* grup başına */
#define DATA    300000u                  /* 1 KB blokta iki katlı dolaylı bloğa ulaşır */

typedef struct { uint8_t *d; uint32_t writes, outside; } ram_t;

static int ram_read(blk_dev_t *b, uint32_t lba, uint32_t n, uint8_t *buf) {
    kmemcpy(buf, ((ram_t *)b->priv)->d + lba * 512, n * 512);
    return 0;
}

static int ram_write(blk_dev_t *b, uint32_t lba, uint32_t n, const uint8_t *buf) {
    ram_t *r = b->priv;
    r->writes++;
    if (lba < PART) r->outside++;
    kmemcpy(r->d + lba * 512, buf, n * 512);
    return 0;
}

static void le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void le32(uint8_t *p, uint32_t v) { le16(p, v); le16(p + 2, v >> 16); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Boş ext2: 512 blokluk gruplar. 1 KB blokta dört, 4 KB blokta bir grup olur */
static void format(uint8_t *fs, uint32_t bs, uint32_t isize) {
    uint32_t blocks = MB2 / bs, first = bs == 1024, groups = (blocks - first + 511) / 512, table = INODES * isize / bs, used = 0;
    uint8_t *sb = fs + 1024, *gd = fs + (first + 1) * bs, *root = NULL;
    kmemset(fs, 0xAA, MB2);                                      /* eski içerik görünürse fark edilsin */
    kmemset(sb, 0, 1024);
    kmemset(gd, 0, bs);
    for (uint32_t g = 0; g < groups; g++, gd += 32) {
        uint32_t at = first + g * 512, size = blocks - at < 512 ? blocks - at : 512, meta = g ? 0 : 2, n = meta + 2 + table + !g;
        uint8_t *map = fs + (at + meta) * bs, *imap = map + bs;
        kmemset(map, 0, (2 + table) * bs);
        kmemset(map, 0xFF, bs);
        kmemset(imap, 0xFF, bs);
        for (uint32_t i = n; i < size; i++) map[i / 8] &= (uint8_t)~(1u << i % 8);
        for (uint32_t i = g ? 0 : 11; i < INODES; i++) imap[i / 8] &= (uint8_t)~(1u << i % 8);
        le32(gd, at + meta); le32(gd + 4, at + meta + 1); le32(gd + 8, at + meta + 2);
        le16(gd + 12, size - n); le16(gd + 14, INODES - (g ? 0 : 11)); le16(gd + 16, !g);
        used += n;
        if (g) continue;
        uint8_t *in = imap + bs + isize;                         /* inode 2 */
        root = imap + bs + table * bs;
        le16(in, 040755); le32(in + 4, bs); le16(in + 26, 2); le32(in + 28, bs / 512); le32(in + 40, at + meta + 2 + table);
        le32(root, 2); le16(root + 4, 12); root[6] = 1; root[7] = 2; root[8] = '.';
        le32(root + 12, 2); le16(root + 16, bs - 12); root[18] = 2; root[19] = 2; root[20] = root[21] = '.';
    }
    le32(sb, groups * INODES); le32(sb + 4, blocks); le32(sb + 12, blocks - first - used); le32(sb + 16, groups * INODES - 11);
    le32(sb + 20, first); le32(sb + 24, bs / 2048); le32(sb + 28, bs / 2048); le32(sb + 32, 512); le32(sb + 36, 512); le32(sb + 40, INODES);
    le16(sb + 56, 0xEF53); le16(sb + 58, 1); le32(sb + 76, 1); le32(sb + 84, 11); le16(sb + 88, isize); le32(sb + 96, 2);
}

static uint8_t pattern(uint32_t i) { return (uint8_t)(i * 31 + (i >> 8) * 7 + (i >> 16)); }

static bool same(const uint8_t *a, const uint8_t *b, uint32_t n) { while (n && *a == *b) { a++; b++; n--; } return !n; }

static bool all_zero(const uint8_t *p, uint32_t n) { while (n && !*p) { p++; n--; } return !n; }

static int attr(const char *path, vfs_attr_t *a) {
    vfs_node_t *n = vfs_lookup_link(path);
    return n ? n->ops->getattr(n, a) : vfs_lookup_error();
}

static uint32_t links(const char *path) {
    vfs_attr_t a;
    return attr(path, &a) == 0 ? a.links : 0;
}

/* Dosyayı verilen içerikle oluşturur ya da üstüne yazar */
static bool put(const char *path, const void *data, uint32_t n) {
    vfs_create(path);
    int32_t fd = vfs_open(path, ZX_O_RDWR);
    bool ok = fd >= 0 && vfs_truncate(fd, 0) == 0 && vfs_write(fd, data, n) == (int32_t)n;
    if (fd >= 0) vfs_close(fd);
    return ok;
}

static bool holds(const char *path, const void *data, uint32_t n, uint8_t *tmp) {
    int32_t fd = vfs_open(path, 0);
    bool ok = fd >= 0 && vfs_read(fd, tmp, n + 1) == (int32_t)n && same(tmp, data, n);
    if (fd >= 0) vfs_close(fd);
    return ok;
}

static char *numbered(char *name, int i) {               /* name'in sonundaki üç rakam */
    char *d = name + kstrlen(name) - 3;
    d[0] = (char)('0' + i / 100); d[1] = (char)('0' + i / 10 % 10); d[2] = (char)('0' + i % 10);
    return name;
}

static void test_files(chk_t check, blk_dev_t *dev, const uint8_t *data, uint8_t *tmp) {
    int32_t fd = vfs_create(DIR "/a.bin") == 0 ? vfs_open(DIR "/a.bin", ZX_O_RDWR) : -1;
    bool ok = fd >= 0 && vfs_write(fd, data, DATA) == (int32_t)DATA && vfs_lseek(fd, 0, 0) == 0;
    for (uint32_t i = 0; i < 50000 && ok; i += 100) ok = vfs_write(fd, data + i, 100) == 100;
    check(ok && holds(DIR "/a.bin", data, DATA, tmp), "300 KB yazildi, 100'er bayt ustune yazildi, ayni okundu");
    ok = vfs_pread(fd, tmp, 5000, 1021) == 5000 && same(tmp, data + 1021, 5000) && vfs_pread(fd, tmp, 100, DATA) == 0;
    check(ok, "ortadan okuma, sonda 0");

    /* Kısaltıp uzatınca arada eski veri görünmemeli */
    ok = vfs_truncate(fd, 1500) == 0 && vfs_truncate(fd, 9000) == 0 && vfs_pread(fd, tmp, 10000, 0) == 9000 &&
         same(tmp, data, 1500) && all_zero(tmp + 1500, 7500);
    check(ok, "kisaltma ve uzatma: kalan yer sifir");

    /* 1 KB blokta 100 MB'ın ötesi üç katlı dolaylı bloktur; dosya delikli olduğundan diske sığar */
    vfs_attr_t a;
    ok = vfs_pwrite(fd, data, 3000, 100000001u) == 3000 && vfs_pread(fd, tmp, 4000, 99999001u) == 4000 && all_zero(tmp, 1000) &&
         same(tmp + 1000, data, 3000) && vfs_pread(fd, tmp, 4096, 50000000u) == 4096 && all_zero(tmp, 4096);
    check(ok && attr(DIR "/a.bin", &a) == 0 && a.sectors < 200, "delikli dosya: 100 MB otesine yazma");
    check(vfs_pwrite(fd, data, 10, 0x7FFFFFFFu) == -ZX_EFBIG && vfs_truncate(fd, 20000) == 0 && attr(DIR "/a.bin", &a) == 0 && a.sectors <= 64,
          "2 GB siniri, kisalinca bloklar geri verilir");

    /* Açıkken silinen dosya kapanana kadar durur */
    ok = put(DIR "/b.txt", "bbbb", 4) && vfs_pwrite(fd, "xyz", 3, 0) == 3 && vfs_unlink(DIR "/a.bin") == 0 && !vfs_lookup(DIR "/a.bin") &&
         put(DIR "/a.bin", "yeni", 4) && vfs_pread(fd, tmp, 3, 0) == 3 && same(tmp, (const uint8_t *)"xyz", 3);
    check(ok && ext2_unmount(DIR, 0) == -ZX_EBUSY, "acikken silinen dosya okunur, acik dosya varken cikarilamaz");
    vfs_close(fd);

    /* Yer bitince hata; silinince yer açılır */
    fd = vfs_create(DIR "/dolu") == 0 ? vfs_open(DIR "/dolu", ZX_O_RDWR) : -1;
    int32_t r = 0;
    for (int i = 0; i < 10 && (r = vfs_write(fd, data, DATA)) == (int32_t)DATA; i++) { }
    ok = r >= 0 && r < (int32_t)DATA && vfs_write(fd, data, DATA) == -ZX_ENOSPC && vfs_mkdir(DIR "/yeni") == -ZX_ENOSPC;
    vfs_close(fd);
    check(ok && !vfs_lookup(DIR "/yeni") && vfs_unlink(DIR "/dolu") == 0 && vfs_mkdir(DIR "/yeni") == 0, "disk dolunca ENOSPC, silinince yer acilir");
    check(((ram_t *)dev->priv)->outside == 0, "bolumun disina yazilmadi");
    ok = vfs_rmdir(DIR "/yeni") == 0 && vfs_unlink(DIR "/a.bin") == 0 && vfs_unlink(DIR "/b.txt") == 0;
    check(ok, "silme");
}

static void test_names(chk_t check, uint8_t *tmp) {
    bool ok = put(DIR "/Ad", "1", 1) && put(DIR "/ad", "22", 2) && holds(DIR "/Ad", "1", 1, tmp) && holds(DIR "/ad", "22", 2, tmp);
    check(ok && vfs_create(DIR "/ad") == -ZX_EEXIST, "buyuk ve kucuk harf ayri dosyalardir");

    char path[] = DIR "/d/dosya-000", *at = path + sizeof(DIR "/d/") - 1;
    int n = 0;
    ok = vfs_mkdir(DIR "/d") == 0;
    for (int i = 0; i < 150 && ok; i++) ok = vfs_create(numbered(path, i)) == 0;
    int32_t fd = vfs_open(DIR "/d", 0);
    for (struct dirent *e; fd >= 0 && (e = vfs_readdir(fd, (uint32_t)n)); n++)
        if (n > 1) { numbered(path, n - 2); ok = ok && !kstrcmp(e->name, at); }
    if (fd >= 0) vfs_close(fd);
    check(ok && n == 152, "150 dosyali klasor sirayla listelendi");
    check(vfs_rmdir(DIR "/d") == -ZX_ENOTEMPTY && vfs_unlink(DIR "/d") == -ZX_EISDIR && vfs_rmdir(DIR "/ad") == -ZX_ENOTDIR, "dolu klasor silinmez, tur karismaz");

    /* Taşıma */
    ok = vfs_rename(DIR "/Ad", DIR "/ad") == 0 && !vfs_lookup(DIR "/Ad") && holds(DIR "/ad", "1", 1, tmp);
    check(ok, "rename var olan dosyanin ustune yazar");
    ok = vfs_mkdir(DIR "/e") == 0 && links(DIR) == 4 && vfs_rename(DIR "/d", DIR "/e/d") == 0 && links(DIR) == 3 && links(DIR "/e") == 3 &&
         vfs_lookup(DIR "/e/d/dosya-149") && vfs_rename(DIR "/e", DIR "/e/d/e") == -ZX_EINVAL;
    check(ok, "klasor tasima: '..' ve bag sayilari, kendi altina tasinamaz");
    ok = vfs_mkdir(DIR "/f") == 0 && vfs_rename(DIR "/f", DIR "/e") == -ZX_ENOTEMPTY && vfs_rename(DIR "/f", DIR "/ad") == -ZX_ENOTDIR &&
         vfs_rename(DIR "/ad", DIR "/f") == -ZX_EISDIR && vfs_rename(DIR "/e/d", DIR "/f") == 0 && links(DIR "/e") == 2 && links(DIR) == 4;
    check(ok && vfs_rename(DIR "/ad", "/user/ad") == -ZX_EXDEV, "rename: bos klasorun ustune, tur ve disk hatalari");
    ok = vfs_lookup(DIR "/f/dosya-000") != NULL;
    at = path;
    for (const char *s = DIR "/f/dosya-000"; (*at++ = *s++); ) { }
    for (int i = 0; i < 150 && ok; i++) ok = vfs_unlink(numbered(path, i)) == 0;
    check(ok && vfs_rmdir(DIR "/f") == 0 && vfs_rmdir(DIR "/e") == 0 && links(DIR) == 2, "klasor bosaltildi ve silindi");

    char longest[sizeof(DIR) + 128] = DIR "/";
    for (uint32_t i = sizeof(DIR); i < sizeof(DIR) + 127; i++) longest[i] = 'u';
    check(vfs_create(longest) == 0 && vfs_lookup(longest) && vfs_unlink(longest) == 0, "127 baytlik ad");

    /* Bağlar */
    char target[200], got[256];
    for (uint32_t i = 0; i < sizeof(target); i++) target[i] = i % 2 ? '/' : '.';
    target[sizeof(target) - 4] = '/'; target[sizeof(target) - 3] = 'a'; target[sizeof(target) - 2] = 'd'; target[sizeof(target) - 1] = '\0';
    vfs_node_t *l;
    ok = vfs_symlink("ad", DIR "/kisa") == 0 && vfs_symlink(target, DIR "/uzun") == 0 && vfs_symlink("/ad", DIR "/mutlak") == 0;
    check(ok && holds(DIR "/kisa", "1", 1, tmp) && holds(DIR "/uzun", "1", 1, tmp) && holds(DIR "/mutlak", "1", 1, tmp), "sembolik bag: kisa, uzun, mutlak");
    ok = (l = vfs_lookup_link(DIR "/uzun")) && vfs_node_type(l) == VFS_SYMLINK && l->ops->readlink(l, got, sizeof(got)) == (int32_t)sizeof(target) - 1 &&
         same((uint8_t *)got, (uint8_t *)target, sizeof(target) - 1);
    check(ok, "readlink");
    ok = vfs_symlink("dongu2", DIR "/dongu1") == 0 && vfs_symlink("dongu1", DIR "/dongu2") == 0 && !vfs_lookup(DIR "/dongu1") && vfs_lookup_error() == -ZX_ELOOP;
    check(ok && vfs_symlink("../../../user", DIR "/kacak") == 0 && !vfs_lookup(DIR "/kacak"), "dongulu bag ELOOP, bag birimin disina cikamaz");
    static char real[ZX_PATH_MAX];
    ok = vfs_real(DIR "/kisa", 1, real) == 0 && !kstrcmp(real, DIR "/ad") && vfs_real(DIR "/kisa", 0, real) == 0 && !kstrcmp(real, DIR "/kisa") &&
         vfs_real(DIR "/mutlak", 1, real) == 0 && !kstrcmp(real, DIR "/ad");
    check(ok, "gercek yol: bagli ve bagsiz");
    ok = vfs_real(DIR "/kacak/x", 1, real) == -ZX_ENOENT && !kstrcmp(real, DIR "/user/x") && vfs_real(DIR "/yok/../ad", 1, real) == -ZX_ENOENT &&
         vfs_real(DIR "/dongu1", 1, real) == -ZX_ELOOP;
    check(ok, "gercek yol: olmayan dosyanin yeri, bag birimin ustune cikaramaz");
    ok = vfs_link(DIR "/ad", DIR "/es") == 0 && links(DIR "/ad") == 2 && vfs_unlink(DIR "/ad") == 0 && holds(DIR "/es", "1", 1, tmp) && links(DIR "/es") == 1;
    check(ok && vfs_link("/user", DIR "/u") == -ZX_EXDEV && vfs_link(DIR, DIR "/u") == -ZX_EPERM, "sabit bag: bir ad silinince oteki durur");

    vfs_attr_t a = { .mode = 04751, .uid = 70000, .gid = 5, .mtime = 1234567890 };
    l = vfs_lookup(DIR "/es");
    ok = l && l->ops->setattr(l, &a, VFS_SET_MODE | VFS_SET_UID | VFS_SET_GID | VFS_SET_MTIME) == 0 && attr(DIR "/es", &a) == 0 &&
         a.mode == (ZX_S_IFREG | 04751) && a.uid == 70000 && a.gid == 5 && a.mtime == 1234567890 && a.atime > 1000000000;
    check(ok, "izin, sahip ve zaman alanlari");
    static const char *const LEFT[] = { "/es", "/kisa", "/uzun", "/mutlak", "/dongu1", "/dongu2", "/kacak" };
    ok = true;
    for (uint32_t i = 0; i < sizeof(LEFT) / sizeof(LEFT[0]); i++) {
        char p[32] = DIR;
        for (uint32_t k = 0; (p[sizeof(DIR) - 1 + k] = LEFT[i][k]); k++) { }
        ok = ok && vfs_unlink(p) == 0;
    }
    check(ok, "baglar silindi");
}

/* fsync'ten hemen sonra elektrik kesilirse: o anki disk baştan bağlanınca dosya yerinde */
static void test_crash(chk_t check, blk_dev_t *dev, const uint8_t *data, uint8_t *tmp) {
    ram_t *ram = dev->priv, copy = { kmalloc(PART * 512 + MB2), 0, 0 };
    blk_dev_t other = *dev;
    if (!check(copy.d != NULL, "kopya icin bellek")) return;
    int32_t fd = vfs_create(DIR "/defter") == 0 ? vfs_open(DIR "/defter", ZX_O_RDWR) : -1;
    bool ok = fd >= 0 && vfs_write(fd, data, 20001) == 20001 && vfs_sync(fd) == 0;
    kmemcpy(copy.d, ram->d, PART * 512 + MB2);
    other.priv = &copy;
    vfs_close(fd);
    check(ok && !(copy.d[PART * 512 + 1024 + 58] & 1), "yazarken birim 'temiz degil' isaretli");
    ok = ext2_mount("/ktest3", &other, PART, SECTORS) == 0 && holds("/ktest3/defter", data, 20001, tmp);
    check(ok && ext2_unmount("/ktest3", 0) == 0, "fsync'ten sonra kesilen elektrik: dosya tam");
    kfree(copy.d);
    vfs_unlink(DIR "/defter");
}

static void test_damaged(chk_t check, blk_dev_t *dev, const uint8_t *data, uint8_t *tmp) {
    ram_t *ram = dev->priv;
    uint8_t *fs = ram->d + PART * 512, *sb = fs + 1024;
    format(fs, 1024, 128);
    le32(sb + 96, 0x42);                                         /* ext4 extents */
    bool ok = ext2_mount(DIR, dev, PART, SECTORS) == -ZX_EINVAL;
    le32(sb + 96, 0x06);                                         /* kurtarma bekleyen günlük */
    check(ok && ext2_mount(DIR, dev, PART, SECTORS) == -ZX_EINVAL, "desteklenmeyen ozellik: baglanmaz");
    le32(sb + 96, 2);
    check(ext2_mount(DIR, dev, PART, SECTORS / 2) == -ZX_EINVAL, "bolumden buyuk birim baglanmaz");
    le32(sb + 100, 0x400);
    ram->writes = 0;
    ok = ext2_mount(DIR, dev, PART, SECTORS) == 0 && vfs_create(DIR "/x") == -ZX_EROFS && vfs_mkdir(DIR "/x") == -ZX_EROFS;
    ext2_sync_all(0);
    check(ok && ext2_unmount(DIR, 0) == 0 && !ram->writes, "taninmayan ro_compat: salt okunur, diske yazilmaz");
    le32(sb + 100, 0);

    /* Dolaylı bloğu kendisini gösteren dosya: silme sonsuza gitmemeli. Inode 12, kökteki ilk dosyadır */
    ok = ext2_mount(DIR, dev, PART, SECTORS) == 0 && put(DIR "/dongu", data, DATA) && ext2_unmount(DIR, 0) == 0;
    uint8_t *in = fs + 5 * 1024 + 11 * 128;
    uint32_t twice = rd32(in + 40 + 13 * 4);
    for (uint32_t i = 0; i < 256; i++) le32(fs + twice * 1024 + i * 4, twice);
    ok = ok && ext2_mount(DIR, dev, PART, SECTORS) == 0 && vfs_unlink(DIR "/dongu") == -ZX_EIO && vfs_create(DIR "/x") == -ZX_EROFS;
    check(ok && ext2_unmount(DIR, 0) == 0, "dongulu dolayli blok: EIO, birim salt okunur");

    format(fs, 1024, 128);
    ok = ext2_mount(DIR, dev, PART, SECTORS) == 0 && put(DIR "/uzak", data, 5000) && ext2_unmount(DIR, 0) == 0;
    le32(in + 40, 0xFFFFFFF0u);
    int32_t fd = ok && ext2_mount(DIR, dev, PART, SECTORS) == 0 ? vfs_open(DIR "/uzak", 0) : -1;
    check(fd >= 0 && vfs_read(fd, tmp, 100) == -ZX_EIO, "sinir disi blok numarasi: EIO");
    dev->gone = 1;
    ok = vfs_read(fd, tmp, 100) == -ZX_EIO && ext2_unmount(DIR, 1) == 0 && vfs_read(fd, tmp, 100) == -ZX_EIO;
    dev->gone = 0;
    ok = ok && ext2_mount(DIR, dev, PART, SECTORS) == 0 && vfs_read(fd, tmp, 100) == -ZX_EIO;
    vfs_close(fd);
    check(ok && ext2_unmount(DIR, 0) == 0, "cekilen diskteki acik dosya: yeniden takilinca da EIO");

    /* Rastgele bozulan birimler: bağlanabilir ya da reddedilir, ama kernel ayakta kalmalı */
    uint32_t seed = 4242, mounted = 0;
    for (int i = 0; i < 150; i++) {
        uint32_t bs = i % 3 == 2 ? 4096 : 1024;
        format(fs, bs, 128);
        if (ext2_mount(DIR, dev, PART, SECTORS) < 0) { ok = false; break; }
        put(DIR "/a", data, 30000);
        vfs_mkdir(DIR "/k");
        put(DIR "/k/b", data, 3000);
        vfs_symlink("k/b", DIR "/bag");
        ext2_unmount(DIR, 0);
        for (int k = 0; k < 12; k++) {                           /* superblock, tablolar, dizinler ve ilk veriler */
            seed = seed * 1103515245u + 12345u;
            uint32_t at = (k < 2 ? 1024 : 2048) + (seed >> 7) % (k < 2 ? 100 : k < 8 ? 24 * bs : 80 * bs);
            fs[at] = (uint8_t)(seed >> 23);
        }
        if (ext2_mount(DIR, dev, PART, SECTORS) < 0) continue;
        mounted++;
        fd = vfs_open(DIR, 0);
        for (uint32_t k = 0; fd >= 0 && k < 50 && vfs_readdir(fd, k); k++) { }
        if (fd >= 0) vfs_close(fd);
        if ((fd = vfs_open(DIR "/a", 0)) >= 0) { vfs_read(fd, tmp, 30000); vfs_close(fd); }
        vfs_lookup(DIR "/bag");
        vfs_rename(DIR "/k", DIR "/y");
        put(DIR "/y/c", data, 20000);
        vfs_unlink(DIR "/a");
        vfs_unlink(DIR "/y/b");
        vfs_rmdir(DIR "/y");
        ext2_unmount(DIR, 0);
    }
    check(ok && mounted > 20 && !vfs_lookup(DIR) && !ram->outside, "150 bozuk birim: kernel ayakta, bolumun disina yazilmadi");
}

void selftest_ext2(chk_t check) {
    static const struct { uint32_t bs, isize; const char *name; } KIND[] = {
        { 1024, 128, "1 KB blok: baglandi, baglarken yazilmadi" }, { 2048, 256, "2 KB blok: baglandi, baglarken yazilmadi" },
        { 4096, 256, "4 KB blok: baglandi, baglarken yazilmadi" },
    };
    ram_t ram = { kmalloc(PART * 512 + MB2), 0, 0 };
    uint8_t *data = kmalloc(DATA), *tmp = kmalloc(DATA + 1);
    blk_dev_t dev = { .name = "ram2", .sectors = PART + SECTORS, .read = ram_read, .write = ram_write, .priv = &ram };
    if (!check(ram.d && data && tmp, "bellek diski")) goto out;
    for (uint32_t i = 0; i < DATA; i++) data[i] = pattern(i);
    for (uint32_t i = 0; i < sizeof(KIND) / sizeof(KIND[0]); i++) {
        uint8_t *sb = ram.d + PART * 512 + 1024;
        format(ram.d + PART * 512, KIND[i].bs, KIND[i].isize);
        uint32_t blocks = rd32(sb + 12), inodes = rd32(sb + 16);
        ram.writes = 0;
        if (!check(ext2_mount(DIR, &dev, PART, SECTORS) == 0 && !ram.writes, KIND[i].name)) continue;
        test_files(check, &dev, data, tmp);
        test_names(check, tmp);
        test_crash(check, &dev, data, tmp);
        bool ok = put(DIR "/kalan", data, 70000) && ext2_unmount(DIR, 0) == 0 && !vfs_lookup(DIR) && sb[58] == 1;
        check(ok && ext2_mount(DIR, &dev, PART, SECTORS) == 0 && holds(DIR "/kalan", data, 70000, tmp), "cikarilinca temiz isaretli, yeniden baglaninca veri ayni");
        ok = vfs_unlink(DIR "/kalan") == 0 && ext2_unmount(DIR, 0) == 0;
        check(ok && rd32(sb + 12) == blocks && rd32(sb + 16) == inodes, "her sey silinince bos yer ilk haline dondu");
    }
    test_damaged(check, &dev, data, tmp);
out:
    if (ram.d) kfree(ram.d);
    if (data)  kfree(data);
    if (tmp)   kfree(tmp);
}
