/* =============================================================================
 * ZeruX OS — Komut satırında çıktı yönlendirme ve gizli girdi (terminal, telnetd)
 * File: user_apps/include/redir.h
 * =============================================================================
 *   echo volume 40 > /live/sound       dosyayı boşaltıp yazar
 *   echo satir >> notlar.txt           sonuna ekler
 *
 * Dosyayı kabuk açar: kullanıcının yetkisiyle. Hata iletileri ekranda kalır.
 */
#ifndef _REDIR_H
#define _REDIR_H

#define REDIR_NONE  (-1)
#define REDIR_ERROR (-2)
#define REDIR_ARG   24

/* Sondaki "> dosya" ya da ">> dosya"yı sözcüklerden çıkarır ve açar: fd | REDIR_NONE | REDIR_ERROR (errno) */
int  redir_open(char **words, int *n);

/* Ara işleme ("--exec") verilen çıktı tanımı: boru, varsa stdout dosyası */
void redir_arg(char out[REDIR_ARG], int pipe_fd, int file);
void redir_apply(const char *in, const char *out);           /* 0/1/2'yi bağlar, ötekileri kapatır */

/* Program parola isterken ESC[8m yazar, sonra ESC[28m: arada yazılanlar ekranda görünmemeli.
 * Parçanın sonundaki durumu döndürür; dizi iki parçaya bölünmüşse görülmez (program tek write ile yazar) */
int  redir_hidden(const char *s, int n, int was);

#endif /* _REDIR_H */
