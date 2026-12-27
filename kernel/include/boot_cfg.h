/* =============================================================================
 * ZeruX OS — Açılış yapılandırması
 * File: kernel/include/boot_cfg.h
 * =============================================================================
 * /disk/fat0/cfg/boot.cfg, satır başına bir "anahtar=değer" ('#' yorum).
 * Dosya yoksa tüm anahtarlar varsayılan değerini döndürür.
 *
 *   test=1                açılışta testleri çalıştır, QEMU'yu sonuçla kapat
 *   loglevel=debug        err | warn | info | debug
 *   keyboard=trq          trq (Türkçe Q, varsayılan) | us
 *   security=enforce      enforce (izinsiz isteği reddet, varsayılan) | log (yalnızca loga yaz)
 *   usb=0                 USB denetleyicilerine dokunma: klavye/fareyi BIOS PS/2 gibi göstermeyi sürdürür
 *   sound=0               ses aygıtına dokunma
 *   init=/disk/fat0/...   ilk kullanıcı alanı programı
 * =============================================================================
 */
#ifndef BOOT_CFG_H
#define BOOT_CFG_H

void        boot_cfg_load(void);
const char *boot_cfg_get(const char *key, const char *def);
int         boot_cfg_int(const char *key, int def);

#endif /* BOOT_CFG_H */
