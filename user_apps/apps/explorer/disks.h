/* =============================================================================
 * ZeruX OS — Dosya Gezgini: bilgisayara bağlı SATA diskler
 * File: user_apps/apps/explorer/disks.h
 * =============================================================================
 * Bu disklerin içi açılmaz; yalnızca bölümlerinin boyu ve türü gösterilir.
 */
#ifndef EX_DISKS_H
#define EX_DISKS_H

#include "zui.h"

#define DISKS_MAX 4
#define PARTS_MAX 12

typedef struct { char name[16], model[44]; unsigned mb; int parts; struct { unsigned mb; char fs[12]; } part[PARTS_MAX]; } ex_disk_t;

int  disks_parse(char *text);            /* /live/disks metni; sistem diski alınmaz. Disk sayısı */
int  disks_load(void);
const ex_disk_t *disks_at(int i);
void disks_label(int i, char *out, int cap);
void disks_draw(zui_surface_t *s, int i, int32_t x, int32_t y, int32_t w, int32_t h);

#endif /* EX_DISKS_H */
