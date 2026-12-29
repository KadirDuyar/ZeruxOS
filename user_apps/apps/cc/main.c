/* =============================================================================
 * cc — küçük C derleyicisi: komut satırı ve ELF dosyası (bkz. cc.h)
 * =============================================================================
 *   cc program.c              program.elf üretir
 *   cc program.c -o ad.elf    çıktının adı
 *   cc -r program.c [...]     derler ve çalıştırır
 *   cc -m32 ... | -m64 ...    hangi sistem için; yazılmazsa çalıştığı sistem (en başta yazılır)
 *   cc test                   kendi testleri
 * Çıkış kodu: 0 = tamam, 1 = hata (dosya yazılmaz). -r ile programın çıkış kodu.
 */
#include "cc.h"
#include "stdio.h"
#include "string.h"
#include "syscall.h"

typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version, entry, phoff, shoff, flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } ehdr_t;
typedef struct { uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align; } phdr_t;
typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff; uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } ehdr64_t;
typedef struct { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; } phdr64_t;
_Static_assert(sizeof(ehdr64_t) == 64 && sizeof(phdr64_t) == 56, "ELF64");

static char g_source[SRC_MAX + 1];

static int write_all(int fd, const void *data, int len) {
    for (int n = 0, w; n < len; n += w) if ((w = write(fd, (const char *)data + n, len - n)) <= 0) return -1;
    return 0;
}

/* Kod ve metinler salt okunur, değişkenler yazılabilir ayrı bölümlerdedir */
static int write_elf(const char *path, uint32_t entry) {
    struct { const uint8_t *data; uint32_t at; int n, mem, flags; } seg[4] = {
        { g_code, CODE_AT, g_code_n, g_code_n, 5 }, { g_ro, RO_AT, g_ro_n, g_ro_n, 4 },
        { g_data, DATA_AT, g_data_n, g_data_n, 6 }, { 0, BSS_AT, 0, g_bss_n, 6 },
    };
    ehdr64_t eh64 = { { 0x7F, 'E', 'L', 'F', 2, 1, 1 }, 2, 62, 1, BASE + entry, sizeof(ehdr64_t), 0, 0, sizeof(ehdr64_t), sizeof(phdr64_t), 4, 0, 0, 0 };
    ehdr_t eh = { { 0x7F, 'E', 'L', 'F', 1, 1, 1 }, 2, 3, 1, (uint32_t)(BASE + entry), sizeof(ehdr_t), 0, 0, sizeof(ehdr_t), sizeof(phdr_t), 4, 0, 0, 0 };
    phdr_t ph[4];
    phdr64_t ph64[4];
    uint32_t at = g_m64 ? sizeof(eh64) + sizeof(ph64) : sizeof(eh) + sizeof(ph);
    for (int i = 0; i < 4; i++) {
        uint64_t va = BASE + seg[i].at;
        ph[i] = (phdr_t){ 1, at, (uint32_t)va, (uint32_t)va, (uint32_t)seg[i].n, (uint32_t)seg[i].mem, (uint32_t)seg[i].flags, 1 };
        ph64[i] = (phdr64_t){ 1, (uint32_t)seg[i].flags, at, va, va, (uint64_t)seg[i].n, (uint64_t)seg[i].mem, 1 };
        at += (uint32_t)seg[i].n;
    }
    int fd = creat(path);
    if (fd < 0) return -1;
    int bad = g_m64 ? write_all(fd, &eh64, sizeof(eh64)) || write_all(fd, ph64, sizeof(ph64))
                    : write_all(fd, &eh, sizeof(eh)) || write_all(fd, ph, sizeof(ph));
    for (int i = 0; i < 4 && !bad; i++) bad = write_all(fd, seg[i].data, seg[i].n) != 0;
    int e = errno;
    if (close(fd) < 0 && !bad) { bad = 1; e = errno; }
    if (!bad) return (int)at;
    unlink(path);                                          /* yarım program bırakma */
    errno = e;
    return -1;
}

static int usage(void) {
    printf("Usage: cc [-m32 | -m64] <file.c> [-o <file.elf>]\n       cc -r <file.c> [arguments]\n");
    return 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "test")) return cc_test(argv[0]);
    const int native = sizeof(void *) == 8;
    g_m64 = native;
    if (argc > 1 && (!strcmp(argv[1], "-m32") || !strcmp(argv[1], "-m64"))) { g_m64 = argv[1][2] == '6'; argc--; argv++; }
    int run = argc > 1 && !strcmp(argv[1], "-r");
    const char *in = argc > 1 + run ? argv[1 + run] : 0;
    int len = in ? strlen(in) : 0;
    char out[ZX_PATH_MAX];
    if (len < 3 || len > ZX_PATH_MAX - 5 || strcmp(in + len - 2, ".c")) return usage();
    strcpy(out, in);
    strcpy(out + len - 2, ".elf");
    if (!run && argc == 4 && !strcmp(argv[2], "-o") && strlen(argv[3]) < ZX_PATH_MAX) {
        if (!strcmp(argv[3], in)) return usage();          /* kaynağın üstüne yazmasın */
        strcpy(out, argv[3]);
    }
    else if (!run && argc != 2) return usage();

    if (run && g_m64 != native) { dprintf(2, "cc: this system runs %d-bit programs; compile without -r\n", native ? 64 : 32); return 1; }

    int fd = open(in, O_RDONLY), n = 0, r;
    if (fd < 0) { dprintf(2, "cc: %s: %s\n", in, strerror(errno)); return 1; }
    while (n < SRC_MAX + 1 && (r = read(fd, g_source + n, SRC_MAX + 1 - n)) > 0) n += r;
    close(fd);
    if (n > SRC_MAX) { dprintf(2, "cc: %s: file is bigger than %d KB\n", in, SRC_MAX / 1024); return 1; }
    g_source[n] = '\0';

    lex_open("runtime", g_m64 ? RUNTIME_64 : RUNTIME_32);
    parse_unit();
    lex_open("runtime", RUNTIME);
    parse_unit();
    parse_runtime_done();
    lex_open(in, g_source);
    parse_unit();
    uint32_t entry = parse_finish();
    int size = write_elf(out, entry);
    if (size < 0) { dprintf(2, "cc: %s: %s\n", out, strerror(errno)); return 1; }
    if (!run) { printf("%s: %d bytes\n", out, size); return 0; }

    int status = 1, pid = spawn(out, (const char **)argv + 2);
    if (pid < 0) { dprintf(2, "cc: %s: %s\n", out, strerror(errno)); return 1; }
    wait_pid(pid, &status);
    return status;
}
