/* =============================================================================
 * ZeruX OS — Dosya işlemleri (Dosya Gezgini ve masaüstü ortak kullanır)
 * File: user_apps/include/files.h
 * =============================================================================
 * Pencereden bağımsızdır. Hata dönüşü -1, neden errno'dadır.
 */
#ifndef _FILES_H
#define _FILES_H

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
/* Listeyi yeniden sıralar; klasörler hep öndedir. Aynı boydakiler ada göre */
enum { FILES_BY_NAME, FILES_BY_SIZE, FILES_BY_TYPE };
void             files_sort(int key, int descending);
int              files_count(void);
const ex_file_t *files_at(int i);
int              files_index(const char *name);          /* yoksa -1 */

int  path_join(const char *dir, const char *name, char *out);     /* out: ZX_PATH_MAX; sığmazsa -1 */
void path_parent(const char *path, char *out);
const char *path_name(const char *path);
int  path_has_ext(const char *name, const char *ext);             /* büyük/küçük harf ayırmaz */

/* Oturumdaki kullanıcının klasörü ($HOME) ve içindeki sub ("" = kendisi). out: ZX_PATH_MAX */
void path_home(const char *sub, char *out);

int files_create(const char *path);                      /* boş dosya; varsa EEXIST */
int files_copy(const char *from, const char *to);        /* klasörse içindekilerle */
int files_remove(const char *path);                      /* klasörse içindekilerle */
int files_move(const char *from, const char *to);        /* başka diskse kopyala + sil */
/* dir içinde boş bir hedef yolu: ad doluysa rapor.txt -> rapor (2).txt */
int files_free_name(const char *dir, const char *name, char *out);


/* Açma: sayfa Aurora'da, resim Resim Görüntüleyici'de, ses Müzik'te, metin düzenleyicide, .elf kendisi, klasör ve kalanı gezginde */
#define FILES_APP_DIR "/disk/fat0/bin/"
int  files_is_image(const char *name);                          /* png, jpg, jpeg, bmp */
int  files_is_audio(const char *name);                          /* mp3, wav */
int  files_is_video(const char *name);                          /* avi; açılamayan mp4, mkv, webm, mov da: Video nedenini söyler */
const char *files_app(const char *name);                 /* gezginden başka program açıyorsa yolu, yoksa NULL */
int         files_open(const char *path);                /* pid | -1 */
int         files_edit(const char *path);                /* türü ne olursa olsun düzenleyicide */

/* Ortak pano: paths satır satır tam yollar. Yalnızca ZX_CAP_FILES olan programlar erişebilir. */
#define FILES_CLIP_MAX 16384
int files_clip_set(int cut, const char *paths);
int files_clip_get(int *cut, char *paths, int cap);      /* yol sayısı; boşsa 0 */
int files_paste(const char *dir, char *last);            /* yapıştırılan sayısı | -1; last: son hedef (ZX_PATH_MAX) */

#endif /* _FILES_H */
