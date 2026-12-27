/* =============================================================================
 * ZeruX OS — HD Audio codec katmanı (denetleyiciden bağımsız)
 * File: kernel/include/hda_codec.h
 * =============================================================================
 * Codec, birbirine bağlı parçalardan ("widget") oluşan bir ağaçtır: DAC, mikser,
 * seçici ve jaklar. Bu katman ağacı codec'in kendisinden okur, jaktan DAC'a giden yolu
 * bulur ve açar; bu yüzden ALC662'ye, QEMU'ya ya da başka bir codec'e özel değildir.
 */
#ifndef HDA_CODEC_H
#define HDA_CODEC_H

#include <stdint.h>

#define HDA_MAX_WIDGETS  80
#define HDA_MAX_CONN     16
#define HDA_MAX_PATH     6
#define HDA_MAX_OUT      6
#define HDA_FMT_48K_S16_STEREO 0x0011

typedef struct {
    uint32_t caps, amp_in, amp_out, pincap, config;
    uint8_t  type, nconn;
    uint8_t  conn[HDA_MAX_CONN];
} hda_widget_t;

typedef struct {
    uint8_t len;
    uint8_t nid[HDA_MAX_PATH];           /* jak ... DAC */
    uint8_t sel[HDA_MAX_PATH];           /* nid[i]'nin bağlantı listesinde nid[i+1]'in sırası */
} hda_path_t;

typedef struct hda_codec {
    /* Denetleyici doldurur. cmd: 0 = yanıt geldi */
    int      (*cmd)(struct hda_codec *c, uint32_t verb, uint32_t *resp);
    void     (*delay_us)(uint32_t us);
    uint8_t  addr;

    uint32_t vendor, revision, subsystem;
    uint8_t  afg, first;
    uint32_t count, amp_in, amp_out;     /* AFG'nin varsayılan yükselteç özellikleri */
    hda_widget_t w[HDA_MAX_WIDGETS];     /* w[nid - first] */

    hda_path_t out[HDA_MAX_OUT];
    uint32_t   nout;
    int        guessed;                  /* BIOS jak bilgisi yoktu, bilinen bacaklar kullanıldı */
} hda_codec_t;

/* Codec'i okur ve yolları bulur. 0 | -1 (yanıt yok / ses işlevi yok). nout = 0 olabilir:
 * yalnızca HDMI/SPDIF taşıyan codec. */
int  hda_codec_probe(hda_codec_t *c);
/* Yolları açar, DAC'ları 48 kHz S16 stereo ile verilen akış etiketine bağlar */
void hda_codec_setup(hda_codec_t *c, uint8_t tag);
/* 1 = takılı, 0 = boş, -1 = jak bunu bildiremiyor */
int  hda_codec_plugged(hda_codec_t *c, uint8_t nid);
const char *hda_codec_name(uint32_t vendor);
const char *hda_codec_output_kind(hda_codec_t *c, uint32_t i);     /* "line-out", "speaker"... */

/* Metin olarak: çıkış yolları; all: bütün parçalar */
void hda_codec_dump(hda_codec_t *c, char *out, uint32_t max, int all);

#endif /* HDA_CODEC_H */
