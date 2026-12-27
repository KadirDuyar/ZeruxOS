/* =============================================================================
 * ZeruX OS — Terminal: çalışan program
 * File: user_apps/apps/terminal/job.h
 * =============================================================================
 */
#ifndef TERM_JOB_H
#define TERM_JOB_H

/* Ara işlem: "terminal --exec ..." ile başlatıldıysa programa dönüşür */
int  job_is_helper(int argc, char **argv);
int  job_helper(char **argv);

/* path NULL ise line kernel konsol komutu olarak çalışır. file: çıktının gideceği dosya (redir.h) ya da -1. 0 | -1 (errno) */
int  job_start(const char *path, char **words, int n, const char *line, int file);
int  job_running(void);
void job_send(const char *s, int n);     /* programın stdin'i; doluysa atılır */
void job_eof(void);                      /* Ctrl+D */
void job_kill(void);                     /* Ctrl+C */

/* Çıktıyı ekrana aktarır, beklemez. Dönüş: 1 = ekran değişti */
int  job_pump(void);
void job_shutdown(void);                 /* pencere kapanıyor: öldür ve topla */

#endif /* TERM_JOB_H */
