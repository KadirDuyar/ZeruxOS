/* =============================================================================
 * ZeruX OS — HD Audio codec katmanı
 * File: kernel/drivers/hda_codec.c
 * =============================================================================
 * Kaynak: Intel High Definition Audio Specification 1.0a (bölüm 7) ve ALC662 veri sayfası.
 * Hangi jakın ne olduğu BIOS'un codec'e yazdığı "pin default config" değerinden okunur.
 */
#include "hda_codec.h"
#include "shell_cmd.h"
#include <stddef.h>

/* Komutlar: 12 bitlik fiil + 8 bit veri, ya da 4 bitlik fiil + 16 bit veri */
#define V_GET_PARAM    0xF00
#define V_GET_CONN     0xF02
#define V_SET_SELECT   0x701
#define V_SET_POWER    0x705
#define V_GET_POWER    0xF05
#define V_SET_STREAM   0x706
#define V_SET_PINCTL   0x707
#define V_GET_PINCTL   0xF07
#define V_SET_SENSE    0x709
#define V_GET_SENSE    0xF09
#define V_SET_EAPD     0x70C
#define V_GET_EAPD     0xF0C
#define V_GET_CONFIG   0xF1C
#define V_GET_SUBSYS   0xF20
#define V4_SET_FORMAT  0x2
#define V4_SET_AMP     0x3
#define V4_SET_COEF    0x4
#define V4_COEF_INDEX  0x5
#define V4_GET_COEF    0xC

#define V_GET_STREAM   0xF06
#define V_GET_GPIO     0xF15
#define V_GET_GPIO_EN  0xF16
#define V_GET_GPIO_DIR 0xF17
#define V4_GET_FORMAT  0xA
#define V4_GET_AMP     0xB

#define P_VENDOR       0x00
#define P_REVISION     0x02
#define P_SUBNODES     0x04
#define P_FUNC_TYPE    0x05
#define P_WIDGET_CAPS  0x09
#define P_PIN_CAPS     0x0C
#define P_AMP_IN       0x0D
#define P_CONN_LEN     0x0E
#define P_AMP_OUT      0x12

enum { W_DAC = 0, W_ADC = 1, W_MIXER = 2, W_SELECTOR = 3, W_PIN = 4, W_POWER = 5, W_VOLKNOB = 6 };

#define CAP_AMP_IN     (1u << 1)
#define CAP_AMP_OUT    (1u << 2)
#define CAP_AMP_OWN    (1u << 3)
#define CAP_CONN       (1u << 8)
#define CAP_DIGITAL    (1u << 9)
#define CAP_POWER      (1u << 10)

#define PIN_TRIGGER    (1u << 1)
#define PIN_DETECT     (1u << 2)
#define PIN_HP         (1u << 3)
#define PIN_OUT        (1u << 4)
#define PIN_EAPD       (1u << 16)

#define CTL_HP         0x80
#define CTL_OUT        0x40

#define DEV_HEADPHONE  0x2

#define CFG_NONE(cfg)  (((cfg) >> 30) == 1)
#define CFG_DEV(cfg)   (((cfg) >> 20) & 0xF)

#define REALTEK        0x10EC

static uint32_t send(hda_codec_t *c, uint8_t nid, uint32_t payload20) {
    uint32_t r = 0;
    return c->cmd(c, ((uint32_t)c->addr << 28) | ((uint32_t)nid << 20) | payload20, &r) == 0 ? r : 0;
}
static uint32_t verb(hda_codec_t *c, uint8_t nid, uint32_t v, uint32_t data) { return send(c, nid, (v << 8) | (data & 0xFF)); }
static uint32_t verb4(hda_codec_t *c, uint8_t nid, uint32_t v, uint32_t data) { return send(c, nid, (v << 16) | (data & 0xFFFF)); }
static uint32_t param(hda_codec_t *c, uint8_t nid, uint32_t p) { return verb(c, nid, V_GET_PARAM, p); }

static hda_widget_t *widget(hda_codec_t *c, uint8_t nid) {
    return (nid >= c->first && (uint32_t)(nid - c->first) < c->count) ? &c->w[nid - c->first] : NULL;
}

/* ── Ağacı okuma ────────────────────────────────────────────────────────── */

static void read_connections(hda_codec_t *c, uint8_t nid, hda_widget_t *w) {
    uint32_t len = param(c, nid, P_CONN_LEN);
    uint32_t wide = len & 0x80, per = wide ? 2 : 4, bits = wide ? 16 : 8;
    uint32_t prev = 0, resp = 0;
    len &= 0x7F;
    for (uint32_t i = 0; i < len; i++) {
        if (i % per == 0) resp = verb(c, nid, V_GET_CONN, i);
        uint32_t e = (resp >> ((i % per) * bits)) & (wide ? 0xFFFF : 0xFF);
        uint32_t range = e >> (bits - 1), id = e & (wide ? 0x7FFF : 0x7F);
        /* Üst bit: "önceki girdiden buraya kadar hepsi" */
        for (uint32_t n = (range && prev) ? prev + 1 : id; n <= id; n++)
            if (n && n < 256 && w->nconn < HDA_MAX_CONN) w->conn[w->nconn++] = (uint8_t)n;
        prev = id;
    }
}

static void power_up(hda_codec_t *c, uint8_t nid) {
    verb(c, nid, V_SET_POWER, 0);
    for (int i = 0; i < 20 && ((verb(c, nid, V_GET_POWER, 0) >> 4) & 0xF) != 0; i++) c->delay_us(1000);
}

/* ── Yol bulma ──────────────────────────────────────────────────────────── */

/* from'dan analog bir DAC'a tam `left` adımda ulaş. Jaklar ve dönüştürücüler ara durak olamaz. */
static int walk(hda_codec_t *c, uint8_t from, uint32_t left, hda_path_t *p) {
    hda_widget_t *w = widget(c, from);
    if (!w || p->len >= HDA_MAX_PATH) return 0;
    uint32_t at = p->len++;
    p->nid[at] = from;
    p->sel[at] = 0;
    if (left == 0) {
        if (w->type == W_DAC && !(w->caps & CAP_DIGITAL)) return 1;
    } else if (at == 0 || w->type == W_MIXER || w->type == W_SELECTOR) {
        for (uint32_t i = 0; i < w->nconn; i++) {
            p->sel[at] = (uint8_t)i;
            if (walk(c, w->conn[i], left - 1, p)) return 1;
        }
    }
    p->len = (uint8_t)at;
    return 0;
}

/* En kısa yol: ALC662'de uzun yol, mikrofonu hoparlöre veren miksere (0x0B) girer */
static int find_path(hda_codec_t *c, uint8_t from, hda_path_t *p) {
    for (uint32_t d = 1; d < HDA_MAX_PATH; d++) {
        p->len = 0;
        if (walk(c, from, d, p)) return 1;
    }
    return 0;
}

static void add_out(hda_codec_t *c, uint8_t nid) {
    hda_widget_t *w = widget(c, nid);
    if (!w || w->type != W_PIN || (w->caps & CAP_DIGITAL) || !(w->pincap & PIN_OUT)) return;
    if (c->nout < HDA_MAX_OUT && find_path(c, nid, &c->out[c->nout])) c->nout++;
}

static int is_alc662(const hda_codec_t *c) { return c->vendor == 0x10EC0662; }

static void find_paths(hda_codec_t *c) {
    for (uint32_t i = 0; i < c->count; i++) {
        hda_widget_t *w = &c->w[i];
        if (w->type == W_PIN && !CFG_NONE(w->config) && CFG_DEV(w->config) <= DEV_HEADPHONE)
            add_out(c, (uint8_t)(c->first + i));
    }
    if (c->nout == 0) {
        c->guessed = 1;
        if (is_alc662(c)) {                       /* arka yeşil jak + ön panel kulaklığı */
            add_out(c, 0x14);
            add_out(c, 0x1B);
        }
        for (uint32_t i = 0; i < c->count && c->nout == 0; i++) add_out(c, (uint8_t)(c->first + i));
    }
}

int hda_codec_probe(hda_codec_t *c) {
    c->afg = 0;
    c->count = c->nout = 0;
    c->guessed = 0;
    c->vendor = param(c, 0, P_VENDOR);
    if (c->vendor == 0 || c->vendor == 0xFFFFFFFF) return -1;
    c->revision = param(c, 0, P_REVISION);

    uint32_t sub = param(c, 0, P_SUBNODES);
    for (uint32_t i = 0; i < (sub & 0xFF); i++) {
        uint8_t nid = (uint8_t)(((sub >> 16) & 0xFF) + i);
        if ((param(c, nid, P_FUNC_TYPE) & 0xFF) == 1) { c->afg = nid; break; }
    }
    if (!c->afg) return -1;
    power_up(c, c->afg);
    c->subsystem = verb(c, c->afg, V_GET_SUBSYS, 0);
    c->amp_in = param(c, c->afg, P_AMP_IN);
    c->amp_out = param(c, c->afg, P_AMP_OUT);

    sub = param(c, c->afg, P_SUBNODES);
    c->first = (uint8_t)(sub >> 16);
    c->count = sub & 0xFF;
    if (c->count > HDA_MAX_WIDGETS) c->count = HDA_MAX_WIDGETS;
    for (uint32_t i = 0; i < c->count; i++) {
        uint8_t nid = (uint8_t)(c->first + i);
        hda_widget_t *w = &c->w[i];
        w->caps = param(c, nid, P_WIDGET_CAPS);
        w->type = (w->caps >> 20) & 0xF;
        w->nconn = 0;
        w->pincap = w->config = 0;
        int own = (w->caps & CAP_AMP_OWN) != 0;
        w->amp_in = !(w->caps & CAP_AMP_IN) ? 0 : own ? param(c, nid, P_AMP_IN) : c->amp_in;
        w->amp_out = !(w->caps & CAP_AMP_OUT) ? 0 : own ? param(c, nid, P_AMP_OUT) : c->amp_out;
        if (w->caps & CAP_CONN) read_connections(c, nid, w);
        if (w->type == W_PIN) {
            w->pincap = param(c, nid, P_PIN_CAPS);
            w->config = verb(c, nid, V_GET_CONFIG, 0);
        }
    }
    find_paths(c);
    return 0;
}

/* ── Yolları açma ───────────────────────────────────────────────────────── */

#define AMP_OFFSET(a)  ((a) & 0x7F)                 /* 0 dB'ye karşılık gelen adım */

static void amp(hda_codec_t *c, uint8_t nid, int input, uint32_t index, int mute, uint32_t gain) {
    verb4(c, nid, V4_SET_AMP, (input ? 0x4000u : 0x8000u) | 0x3000u | (index << 8) | (mute ? 0x80u : 0) | (gain & 0x7F));
}

/* Bir ara durak: yalnızca yolun geldiği giriş açık kalır */
static void open_stage(hda_codec_t *c, uint8_t nid, uint8_t sel) {
    hda_widget_t *w = widget(c, nid);
    if (w->caps & CAP_POWER) power_up(c, nid);
    if (w->nconn > 1 && w->type != W_MIXER) verb(c, nid, V_SET_SELECT, sel);
    if ((w->caps & CAP_AMP_OUT)) amp(c, nid, 0, 0, 0, AMP_OFFSET(w->amp_out));
    if ((w->caps & CAP_AMP_IN) && w->type != W_PIN) {
        uint32_t n = (w->type == W_MIXER && w->nconn) ? w->nconn : 1;
        for (uint32_t i = 0; i < n; i++) amp(c, nid, 1, i, n > 1 && i != sel, AMP_OFFSET(w->amp_in));
    }
}

static uint32_t coef_get(hda_codec_t *c, uint32_t idx) {
    verb4(c, 0x20, V4_COEF_INDEX, idx);
    return verb4(c, 0x20, V4_GET_COEF, 0) & 0xFFFF;
}

static void coef_set(hda_codec_t *c, uint32_t idx, uint32_t val) {
    verb4(c, 0x20, V4_COEF_INDEX, idx);
    verb4(c, 0x20, V4_SET_COEF, val);
}

void hda_codec_setup(hda_codec_t *c, uint8_t tag) {
    /* ALC662-VC: EAPD bacağı bu bit silinene kadar V_SET_EAPD'yi dinlemez,
     * harici yükselteçli kartlarda ses çıkmaz */
    if (is_alc662(c) && (coef_get(c, 0) & 0xF0) == 0x30) coef_set(c, 4, coef_get(c, 4) & ~(1u << 10));

    for (uint32_t i = 0; i < c->nout; i++) {
        hda_path_t *p = &c->out[i];
        for (uint32_t k = p->len; k-- > 0; ) open_stage(c, p->nid[k], p->sel[k]);

        uint8_t dac = p->nid[p->len - 1], pin = p->nid[0];
        hda_widget_t *w = widget(c, pin);
        verb4(c, dac, V4_SET_FORMAT, HDA_FMT_48K_S16_STEREO);
        verb(c, dac, V_SET_STREAM, (uint32_t)tag << 4);
        verb(c, pin, V_SET_PINCTL, CTL_OUT | ((w->pincap & PIN_HP) ? CTL_HP : 0));
        if (w->pincap & PIN_EAPD) verb(c, pin, V_SET_EAPD, 0x02);
    }
}

int hda_codec_plugged(hda_codec_t *c, uint8_t nid) {
    hda_widget_t *w = widget(c, nid);
    if (!w || !(w->pincap & PIN_DETECT) || (w->config & (1u << 8))) return -1;
    if (w->pincap & PIN_TRIGGER) { verb(c, nid, V_SET_SENSE, 0); c->delay_us(1000); }
    return (int)(verb(c, nid, V_GET_SENSE, 0) >> 31);
}

/* ── Tanılama ───────────────────────────────────────────────────────────── */

const char *hda_codec_name(uint32_t vendor) {
    if (vendor == 0x10EC0662) return "Realtek ALC662";
    if (vendor >> 16 == REALTEK) return "Realtek";
    if (vendor >> 16 == 0x1AF4) return "QEMU HDA";
    if (vendor >> 16 == 0x8086) return "Intel HDMI";
    return "HD Audio";
}

static const char *const devs[] = { "line-out", "speaker", "headphone", "cd", "spdif-out", "hdmi", "modem", "modem",
                                    "line-in", "aux", "mic", "phone", "spdif-in", "digital", "-", "other" };

const char *hda_codec_output_kind(hda_codec_t *c, uint32_t i) { return devs[CFG_DEV(widget(c, c->out[i].nid[0])->config)]; }

void hda_codec_dump(hda_codec_t *c, char *out, uint32_t max, int all) {
    static const char *const types[] = { "dac", "adc", "mixer", "select", "pin", "power", "knob" };
    cmd_printf(out, max, "  codec %u: %s  id %08x  rev %08x  board %08x%s\n", c->addr, hda_codec_name(c->vendor),
               c->vendor, c->revision, c->subsystem, c->guessed ? "  (no pin info from BIOS)" : "");
    for (uint32_t i = 0; i < c->nout; i++) {
        const hda_path_t *p = &c->out[i];
        int in = hda_codec_plugged(c, p->nid[0]);
        cmd_printf(out, max, "  output %u: %s, %s, path", i, hda_codec_output_kind(c, i),
                   in < 0 ? "jack state unknown" : in ? "plugged in" : "empty");
        for (uint32_t k = 0; k < p->len; k++) cmd_printf(out, max, " %02x", p->nid[k]);
        cmd_printf(out, max, "\n");
        /* Codec'in kendisinden geri okunur: ayar gerçekten yerleşmiş mi? (yükselteç: çıkış/seçili giriş, 80 = sessiz) */
        for (uint32_t k = 0; all && k < p->len; k++) {
            uint8_t nid = p->nid[k];
            cmd_printf(out, max, "    %02x power %02x amp %02x/%02x", nid, verb(c, nid, V_GET_POWER, 0) & 0xFF,
                       verb4(c, nid, V4_GET_AMP, 0xA000) & 0xFF, verb4(c, nid, V4_GET_AMP, 0x2000u | p->sel[k]) & 0xFF);
            if (k + 1 == p->len) cmd_printf(out, max, " stream %02x format %04x", verb(c, nid, V_GET_STREAM, 0) & 0xFF, verb4(c, nid, V4_GET_FORMAT, 0) & 0xFFFF);
            cmd_printf(out, max, "\n");
        }
    }
    if (all) cmd_printf(out, max, "  gpio data %02x enable %02x direction %02x, codec power %02x\n", verb(c, c->afg, V_GET_GPIO, 0) & 0xFF,
                        verb(c, c->afg, V_GET_GPIO_EN, 0) & 0xFF, verb(c, c->afg, V_GET_GPIO_DIR, 0) & 0xFF, verb(c, c->afg, V_GET_POWER, 0) & 0xFF);
    for (uint32_t i = 0; all && i < c->count; i++) {
        const hda_widget_t *w = &c->w[i];
        uint8_t nid = (uint8_t)(c->first + i);
        if (w->type > W_VOLKNOB) continue;
        cmd_printf(out, max, "  %02x %-6s caps %08x", nid, types[w->type], w->caps);
        if (w->type == W_PIN)
            cmd_printf(out, max, " pin %08x cfg %08x %s%s ctl %02x eapd %x", w->pincap, w->config,
                       CFG_NONE(w->config) ? "unused:" : "", devs[CFG_DEV(w->config)],
                       verb(c, nid, V_GET_PINCTL, 0) & 0xFF, verb(c, nid, V_GET_EAPD, 0) & 0xF);
        for (uint32_t k = 0; k < w->nconn; k++) cmd_printf(out, max, k ? " %02x" : " <- %02x", w->conn[k]);
        cmd_printf(out, max, "\n");
    }
}
