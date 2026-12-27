/* =============================================================================
 * ZeruX OS — Aurora: adresler ve indirme
 * File: user_apps/apps/aurora/fetch.h
 * =============================================================================
 * İndirme "aurora --fetch" alt işleminde yapılır: DNS ya da yavaş sunucu
 * pencereyi dondurmaz, durdurmak alt işlemi sonlandırmaktan ibarettir.
 */
#ifndef AURORA_FETCH_H
#define AURORA_FETCH_H

#include "http.h"

#define URL_MAX   HTTP_URL_MAX
#define FETCH_MAX (2 * 1024 * 1024)      /* sayfa ya da resim başına bayt */

/* Adres çubuğuna yazılanı adrese çevirir: "/..." yerel dosya, "about:...", değilse http. 0 | -1 */
int url_from_input(const char *text, char out[URL_MAX]);
/* Sayfadaki bağlantıyı mutlak adrese çevirir. -1: desteklenmeyen şema, sayfa içi bağlantı,
 * çok uzun adres ya da ağdan gelen sayfanın yerel dosyaya bağlantısı */
int url_resolve(const char *base, const char *href, char out[URL_MAX]);
int url_is_local(const char *url);

int  fetch_is_helper(int argc, char **argv);
int  fetch_helper(char **argv);

int  fetch_start(const char *url);       /* 0 | -1 (errno) */
int  fetch_pump(void);                   /* 0 = sürüyor, 1 = bitti (fetch_error() 0 ise başarılı) */
void fetch_cancel(void);

int         fetch_error(void);           /* errno değeri; gövde yarım kalmış olabilir */
int         fetch_status(void);          /* HTTP durum kodu, yanıt alınamadıysa 0 */
const char *fetch_url(void);             /* yönlendirmelerden sonraki adres */
const char *fetch_body(int *len);
int         fetch_received(void);

#endif /* AURORA_FETCH_H */
