/* =============================================================================
 * ZeruX OS — Masaüstü: simgeler (veri ve yerleşim)
 * File: user_apps/apps/desktop/icons.h
 * =============================================================================
 * Simgeler bir ızgaraya oturur; hücre = sütun * IC_ROWS_MAX + satır, -1 = ekrana sığmadı.
 * Çizim bilmez, pencere bilmez: penceresiz sınanabilir.
 */
#ifndef DK_ICONS_H
#define DK_ICONS_H

#include "files.h"

#define IC_MAX      256
#define IC_ROWS_MAX 64
#define IC_W        92
#define IC_H        96
#define IC_ART      48                  /* simge resmi; üstte ortada */
#define IC_LINE     11                  /* etiket satırındaki harf */
#define DISK_NAME   ":disk"             /* ':' dosya adında olamaz */

typedef struct {
    char     name[ZX_NAME_MAX];
    int      is_dir, is_disk, sel, cell;
    uint32_t size;
} icon_t;

void    icons_layout(int x, int y, int cols, int rows);          /* ızgaranın yeri ve boyu */
int     icons_sync(const char *dir);                             /* klasörü yeniden okur; 1 = değişti */
int     icons_count(void);
icon_t *icons_at(int i);
int     icons_index(const char *name);
int     icons_path(int i, char *out);                            /* out: ZX_PATH_MAX */
int     icons_hidden(void);                                      /* sığmayanların sayısı */

int     icons_pos(int i, int *x, int *y);                        /* 0: gösterilmiyor */
int     icons_hit(int x, int y);                                 /* -1: boş alan */
int     icons_near(int from, int dx, int dy);                    /* ok tuşu: o yöndeki en yakın simge */

int     icons_selected(void);                                    /* seçili sayısı */
void    icons_select(int i);                                     /* yalnızca i; -1 = hiçbiri */
void    icons_select_rect(int x0, int y0, int x1, int y1, int add);   /* add: öncekiler de kalır */
void    icons_move(int dx, int dy);                              /* seçilileri kaydırır; dolu yerin en yakın boşuna oturur */
void    icons_place(int i, int x, int y);                        /* ekrandaki noktaya en yakın boş hücreye */
void    icons_arrange(void);                                     /* ada göre baştan dizer */

int     icons_load(const char *path);                            /* yerler: icons_sync'ten önce */
int     icons_save(const char *path);

/* Etiketi en çok iki satıra böler; sığmayan ".." ile biter. Satır sayısı */
int     icons_label(const char *name, char a[48], char b[48]);

#endif /* DK_ICONS_H */
