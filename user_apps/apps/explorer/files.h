/* =============================================================================
 * ZeruX OS — Dosya Gezgini: dosya işlemleri
 * File: user_apps/apps/explorer/files.h
 * =============================================================================
 * Pencereden bağımsızdır. Hata dönüşü -1, neden errno'dadır.
 */
#ifndef EX_FILES_H
#define EX_FILES_H

#include "syscall.h"

#define EX_MAX_FILES 512
#define EX_NAME_MAX  ZX_NAME_MAX

typedef struct {
    char     name[EX_NAME_MAX];
    int      is_dir;
    uint32_t size;
} ex_file_t;

/* Klasör içeriği: önce klasörler, sonra dosyalar, ikisi de ada göre sıralı */
int              files_list(const char *dir);
int              files_count(void);
const ex_file_t *files_at(int i);
int              files_index(const char *name);          /* yoksa -1 */

int  path_join(const char *dir, const char *name, char *out);     /* out: ZX_PATH_MAX; sığmazsa -1 */
void path_parent(const char *path, char *out);
const char *path_name(const char *path);
int  path_has_ext(const char *name, const char *ext);             /* büyük/küçük harf ayırmaz */

int files_copy(const char *from, const char *to);        /* klasörse içindekilerle */
int files_remove(const char *path);                      /* klasörse içindekilerle */
int files_move(const char *from, const char *to);        /* başka diskse kopyala + sil */
/* dir içinde boş bir hedef yolu: ad doluysa rapor.txt -> rapor (2).txt */
int files_free_name(const char *dir, const char *name, char *out);

#endif /* EX_FILES_H */
