/* =============================================================================
 * ZeruX OS — Dosya önbelleği ve dosyadan eşlenen sayfalar (kernel/mm/filemap.c)
 * =============================================================================
 */
#ifndef FILEMAP_H
#define FILEMAP_H

#include <stdint.h>
#include "vfs.h"
#include "vmm.h"

typedef struct filemap filemap_t;

/* Eşlenen dosya: içeriği RAM'de bir kez durur, onu eşleyen bütün bölgeler paylaşır. NULL: bellek kalmadı */
filemap_t *filemap_open(vfs_node_t *node);
const char *filemap_name(const filemap_t *m);        /* dosyanın adı, klasörsüz */
void       filemap_ref(filemap_t *m);
void       filemap_drop(filemap_t *m);               /* son pay bırakınca boşta bekler, RAM azalınca gider */

/* Bu işlemin dosya sayfasını getirir; diskten okurken uyuyabilir. 1: geldi, 0: dosya sayfası değil,
 * -1: RAM bitti, -2: dosyanın sonundan ötesi ya da okuma hatası */
int        filemap_fault(page_directory_t *pdir, uintptr_t virt_addr);

int32_t    filemap_read(vfs_node_t *node, uint32_t offset, uint32_t size, uint8_t *to);      /* önbellekten; bayt | -1 */

void       filemap_forget(vfs_node_t *node);         /* dosya siliniyor: boştaysa hemen, değilse son pay bırakınca */
void       filemap_forget_idle(void);                /* birim ayrılıyor: boştakiler dosyalarını bırakır */

/* vfs.c: önbellekteki dosya değişti; RAM'deki sayfalar diskle aynı kalır */
void       filemap_written(vfs_node_t *node, uint32_t offset, const uint8_t *data, uint32_t len);
void       filemap_resized(vfs_node_t *node, uint32_t size);

uint32_t   filemap_pages(void);                      /* istenince bırakılabilecek sayfa */
uint32_t   filemap_reclaim(void);                    /* kimsenin eşlemediği sayfaları bırakır: kaç tane */

#endif
