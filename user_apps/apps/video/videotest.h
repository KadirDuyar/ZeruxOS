/* Video'nun denetiminde kullanılan küçük AVI (bkz. videotest.c) */
#ifndef VIDEO_VIDEOTEST_H
#define VIDEO_VIDEOTEST_H

#define TEST_FRAMES 30                           /* saniyede 10 kare: üçte biri kırmızı, yeşil, mavi */

int test_make(const char *path, int index);      /* index: idx1 de yazılsın. 0 | -1 */
int test_ahead(const char *path);                /* 1 = dogru */
int test_damage(const char *path);               /* bozulmuş kopyaları açıp kareleri okur. 1 = hepsi güvenle döndü */

#endif /* VIDEO_VIDEOTEST_H */
