/* =============================================================================
 * ZeruX OS — Intel High Definition Audio sürücüsü (yalnızca çalma)
 * File: kernel/drivers/hda.c
 * =============================================================================
 * Hedef: Foxconn H55MXV-LE (H55 PCH 8086:3B56 + Realtek ALC662); QEMU'da intel-hda ve
 * ich9-intel-hda. Kaynak: Intel High Definition Audio Specification 1.0a, bölüm 3 ve 4.
 *
 * Denetleyici codec'e komutları CORB halkasıyla yollar, yanıtları RIRB halkasından okur;
 * sesi bir akış motoru (SD) bellekteki halkadan DMA ile taşır. Çalınan bölüm hemen
 * sıfırlanır: program geç kalırsa eski ses yinelenmez, sessizlik duyulur.
 */
#include "hda.h"
#include "hda_codec.h"
#include "boot_cfg.h"
#include "cpu.h"
#include "irq.h"
#include "klog.h"
#include "pci.h"
#include "pmm.h"
#include "ports.h"
#include "shell_cmd.h"
#include "vmm.h"
#include <stddef.h>

#define R_GCAP       0x00
#define R_GCTL       0x08
#define R_WAKEEN     0x0C
#define R_STATESTS   0x0E
#define R_INTCTL     0x20
#define R_INTSTS     0x24
#define R_CORBLBASE  0x40
#define R_CORBUBASE  0x44
#define R_CORBWP     0x48
#define R_CORBRP     0x4A
#define R_CORBCTL    0x4C
#define R_CORBSIZE   0x4E
#define R_RIRBLBASE  0x50
#define R_RIRBUBASE  0x54
#define R_RIRBWP     0x58
#define R_RINTCNT    0x5A
#define R_RIRBCTL    0x5C
#define R_RIRBSTS    0x5D
#define R_RIRBSIZE   0x5E
#define R_ICOI       0x60
#define R_ICII       0x64
#define R_ICIS       0x68
#define R_DPLBASE    0x70
#define R_DPUBASE    0x74

/* Akış tanımlayıcısı (her biri 0x20 bayt) */
#define SD_BASE(n)   (0x80u + (n) * 0x20u)
#define SD_CTL       0x00
#define SD_STS       0x03
#define SD_LPIB      0x04
#define SD_CBL       0x08
#define SD_LVI       0x0C
#define SD_FMT       0x12
#define SD_BDPL      0x18
#define SD_BDPU      0x1C

#define SDCTL_RESET  0x01u
#define SDCTL_RUN    0x02u
#define SDCTL_IOCE   0x04u
#define SDSTS_ALL    0x1Cu

#define RING_BYTES   (HDA_RING_FRAMES * 4u)
#define PERIODS      8u
#define TAG          1u
#define START_AT     2048u             /* bu kadar kare birikince çalmaya başla */
#define FIFO         64u               /* denetleyicinin önceden okumuş olabileceği kareler */
#define MARGIN       256u              /* geç kalan verinin konacağı uzaklık */

typedef struct { uint32_t lo, hi, len, ioc; } bdl_t;

static volatile uint8_t *g_mmio;
static uint32_t  g_corb_n, g_rirb_n, g_rirb_rp;
static uint32_t *g_corb, *g_rirb;              /* aynı sayfa: CORB 0, RIRB 0x800 */
static uint32_t *g_pos;                        /* denetleyicinin yazdığı DMA konumları */
static bdl_t    *g_bdl;
static uint32_t  g_sd;                         /* ilk çıkış akışının sırası */
static int       g_use_irq, g_immediate, g_dead, g_ready;
static hda_codec_t g_codec;
static int       g_state = HDA_NO_CARD;
static uint32_t  g_gain = 32768;

/* Kare cinsinden zaman çizgisi; DMA her başladığında ikisi de 0'dan sayar.
 * Halkadaki yer = değer % HDA_RING_FRAMES */
static uint32_t *g_ring;                       /* kare başına bir sözcük: sol | sağ << 16 */
static uint32_t  g_hw, g_w;                    /* DMA'nın geçtiği, en ileri yazma yeri */
static uint32_t  g_epoch = 1;                  /* motor durup yerler sıfırlandıkça artar */
static uint32_t  g_last_pos, g_total, g_underruns;
static int       g_running;
static volatile uint32_t g_irqs;
static void    (*g_notify)(void);

static inline uint8_t  r8(uint32_t o)  { return *(volatile uint8_t  *)(g_mmio + o); }
static inline uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(g_mmio + o); }
static inline uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(g_mmio + o); }
static inline void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t  *)(g_mmio + o) = v; }
static inline void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(g_mmio + o) = v; }
static inline void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(g_mmio + o) = v; }

/* Zamanlayıcıya bağlı değildir: syscall içinde (kesmeler kapalı) de çalışır */
static void delay_us(uint32_t us) { while (us--) io_wait(); }

#define WAIT_FOR(cond, us) ({ uint32_t n_ = (us); while (!(cond) && n_) { io_wait(); n_--; } (cond); })

/* DMA belleği: ardışık, 1 GB altında, sıfırlanmış ve önbelleksiz. Önbelleksiz olması
 * PCH'nin önbelleği izlemediği (no-snoop) ayarda da doğru veri okumasını sağlar. */
static void *dma_alloc(uint32_t bytes) {
    uint32_t pages = (bytes + VMM_PAGE_SIZE - 1) / VMM_PAGE_SIZE;
    uint8_t *mem = pmm_alloc_blocks(pages);
    if (!mem) return NULL;
    __asm__ volatile ("wbinvd" ::: "memory");
    if (!vmm_map_mmio((uint32_t)mem, pages * VMM_PAGE_SIZE)) return NULL;
    for (uint32_t i = 0; i < pages * VMM_PAGE_SIZE / 4; i++) ((volatile uint32_t *)mem)[i] = 0;
    return mem;
}

/* ── Codec komutları ────────────────────────────────────────────────────── */

static int cmd_immediate(uint32_t verb, uint32_t *resp) {
    if (!WAIT_FOR(!(r16(R_ICIS) & 1), 1000)) return -1;
    w16(R_ICIS, 2);                            /* eski yanıtı temizle */
    w32(R_ICOI, verb);
    w16(R_ICIS, 3);
    if (!WAIT_FOR((r16(R_ICIS) & 3) == 2, 1000)) return -1;
    *resp = r32(R_ICII);
    return 0;
}

static int cmd_ring(uint8_t addr, uint32_t verb, uint32_t *resp) {
    uint32_t wp = (r16(R_CORBWP) + 1u) % g_corb_n;
    g_corb[wp] = verb;
    w16(R_CORBWP, (uint16_t)wp);
    for (uint32_t tries = 0; tries < 8; tries++) {
        if (!WAIT_FOR((r16(R_RIRBWP) & 0xFFu) != g_rirb_rp, 5000)) break;
        g_rirb_rp = (g_rirb_rp + 1) % g_rirb_n;
        uint32_t data = ((volatile uint32_t *)g_rirb)[g_rirb_rp * 2];
        uint32_t from = ((volatile uint32_t *)g_rirb)[g_rirb_rp * 2 + 1];
        w8(R_RIRBSTS, 5);
        if ((from & 0x10) || (from & 0xF) != addr) continue;    /* istenmemiş yanıt */
        *resp = data;
        return 0;
    }
    w8(R_RIRBSTS, 5);
    return -1;
}

static int hda_cmd(hda_codec_t *c, uint32_t verb, uint32_t *resp) {
    if (g_dead > 8) return -1;                 /* codec sustu: her komutta yeniden bekleme */
    uint32_t fl = irq_save();
    int r = g_immediate ? cmd_immediate(verb, resp) : cmd_ring(c->addr, verb, resp);
    if (r < 0 && !g_immediate) {
        w8(R_CORBCTL, 0);                      /* doğrudan komut, CORB durmuşken geçerlidir */
        w8(R_RIRBCTL, 0);
        delay_us(100);
        r = cmd_immediate(verb, resp);
        if (r == 0) { g_immediate = 1; kwarn("hda", "command ring is silent, using immediate commands"); }
        else { w8(R_RIRBCTL, 3); w8(R_CORBCTL, 2); }
    }
    g_dead = r < 0 ? g_dead + 1 : 0;
    irq_restore(fl);
    return r;
}

static uint32_t ring_size(uint32_t reg) {
    uint8_t cap = r8(reg) >> 4;
    uint8_t sel = (cap & 4) ? 2 : (cap & 2) ? 1 : 0;
    w8(reg, (uint8_t)((r8(reg) & ~3u) | sel));
    return sel == 2 ? 256 : sel == 1 ? 16 : 2;
}

static void rings_start(void) {
    w8(R_CORBCTL, 0);
    w8(R_RIRBCTL, 0);
    WAIT_FOR(!(r8(R_CORBCTL) & 2) && !(r8(R_RIRBCTL) & 2), 1000);
    g_corb_n = ring_size(R_CORBSIZE);
    g_rirb_n = ring_size(R_RIRBSIZE);
    w32(R_CORBLBASE, (uint32_t)g_corb);
    w32(R_CORBUBASE, 0);
    w32(R_RIRBLBASE, (uint32_t)g_rirb);
    w32(R_RIRBUBASE, 0);
    w16(R_CORBWP, 0);
    w16(R_CORBRP, 0x8000);                     /* okuma işaretçisini sıfırla (iki adımlı) */
    WAIT_FOR(r16(R_CORBRP) & 0x8000, 1000);
    w16(R_CORBRP, 0);
    WAIT_FOR(!(r16(R_CORBRP) & 0x8000), 1000);
    w16(R_RIRBWP, 0x8000);
    g_rirb_rp = 0;
    w16(R_RINTCNT, 1);
    /* Bit 0 yalnızca durum bayrağını açar (QEMU onsuz ilk yanıttan sonra durur);
     * INTCTL.CIE kapalı olduğundan işlemciye kesme gitmez */
    w8(R_RIRBCTL, 3);
    w8(R_CORBCTL, 2);
}

/* ── Akış motoru ────────────────────────────────────────────────────────── */

static uint32_t sd(uint32_t reg) { return SD_BASE(g_sd) + reg; }

static void dma_stop(void) {
    w32(R_INTCTL, 0);
    w32(sd(SD_CTL), r32(sd(SD_CTL)) & 0x00FFFFFFu & ~(SDCTL_RUN | SDCTL_IOCE));
    WAIT_FOR(!(r32(sd(SD_CTL)) & SDCTL_RUN), 1000);
    w8(sd(SD_STS), SDSTS_ALL);
    g_running = 0;
}

static void dma_start(void) {
    dma_stop();
    w32(sd(SD_CTL), SDCTL_RESET);
    WAIT_FOR(r32(sd(SD_CTL)) & SDCTL_RESET, 1000);
    delay_us(5);
    w32(sd(SD_CTL), 0);
    WAIT_FOR(!(r32(sd(SD_CTL)) & SDCTL_RESET), 1000);

    ((volatile uint32_t *)g_pos)[g_sd * 2] = 0;
    w32(sd(SD_CTL), TAG << 20);
    w32(sd(SD_CBL), RING_BYTES);
    w16(sd(SD_LVI), PERIODS - 1);
    w16(sd(SD_FMT), HDA_FMT_48K_S16_STEREO);
    w32(sd(SD_BDPL), (uint32_t)g_bdl);
    w32(sd(SD_BDPU), 0);
    w8(sd(SD_STS), SDSTS_ALL);
    if (g_use_irq) w32(R_INTCTL, (1u << 31) | (1u << g_sd));
    g_last_pos = 0;
    g_running = 1;
    w32(sd(SD_CTL), (TAG << 20) | (g_use_irq ? SDCTL_IOCE : 0) | SDCTL_RUN);
}

static uint32_t dma_position(void) {
    uint32_t p = r32(sd(SD_LPIB));
    if (p == 0) p = ((volatile uint32_t *)g_pos)[g_sd * 2];        /* LPIB'i yürümeyen denetleyiciler */
    return p < RING_BYTES ? p / 4 : 0;
}

static void rewind_ring(void) { g_hw = g_w = 0; g_epoch++; }
static uint32_t ahead(const hda_stream_t *s) { return s->epoch == g_epoch && (int32_t)(s->w - g_hw) > 0 ? s->w - g_hw : 0; }
static uint32_t queued(void) { return (int32_t)(g_w - g_hw) > 0 ? g_w - g_hw : 0; }

/* DMA'nın ilerlemesini işle (kesmeler kapalı) */
static void track(void) {
    if (!g_running) return;
    uint32_t pos = dma_position(), n = (pos - g_last_pos) & (HDA_RING_FRAMES - 1);
    for (uint32_t i = 0; i < n; i++) ((volatile uint32_t *)g_ring)[(g_last_pos + i) & (HDA_RING_FRAMES - 1)] = 0;
    g_last_pos = pos;
    g_hw += n;
    /* Bir süredir veri yok: halka baştan sona sessiz, motoru durdur */
    if ((int32_t)(g_hw - g_w) > (int32_t)HDA_RING_FRAMES) { dma_stop(); rewind_ring(); }
}

static void hda_irq(registers_t *regs) {
    (void)regs;
    uint32_t st = r32(R_INTSTS);
    if (st == 0xFFFFFFFF || !(st & (1u << g_sd))) return;          /* hat paylaşımlı: başkasının kesmesi */
    w8(sd(SD_STS), SDSTS_ALL);
    g_irqs++;
    track();
    if (g_notify) g_notify();
}

/* ── PCM arayüzü ────────────────────────────────────────────────────────── */

/* Halkadaki örneğe genel düzeyle çarpılmış v'yi ekler; taşan örnek sınırda kalır */
static uint32_t added(uint32_t old, int16_t v) {
    int32_t s = (int16_t)old + ((v * (int32_t)g_gain) >> 15);
    return (uint16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
}

uint32_t hda_pcm_write(hda_stream_t *s, const int16_t *frames, uint32_t n) {
    if (!g_ready || !frames) return 0;
    uint32_t fl = irq_save();
    track();
    if (s->epoch != g_epoch) {                                     /* yeni ses: başka ses çalıyorsa arada pay bırak */
        s->epoch = g_epoch;
        s->w = g_running ? g_hw + START_AT : 0;
    } else if (g_running && (int32_t)(s->w - g_hw) < (int32_t)FIFO) {      /* geç kalındı: DMA'nın önüne geç */
        if ((int32_t)(s->w - g_hw) <= 0) g_underruns++;
        s->w = g_hw + MARGIN;
    }
    uint32_t room = HDA_QUEUE_MAX - ahead(s), at = s->w;
    if (n > room) n = room;
    for (uint32_t i = 0; i < n; i++) {                             /* geçilen kareler track() ile sıfırlanır */
        volatile uint32_t *c = &((volatile uint32_t *)g_ring)[(at + i) & (HDA_RING_FRAMES - 1)];
        uint32_t old = *c;
        *c = added(old, frames[i * 2]) | (added(old >> 16, frames[i * 2 + 1]) << 16);
    }
    s->w = at + n;
    if ((int32_t)(s->w - g_w) > 0) {                               /* iki sesin çakıştığı kare bir kez sayılır */
        g_total += (int32_t)(at - g_w) > 0 ? n : s->w - g_w;
        g_w = s->w;
    }
    if (!g_running && queued() >= START_AT) dma_start();
    irq_restore(fl);
    return n;
}

void hda_pcm_start(void) {
    uint32_t fl = irq_save();
    if (g_ready && !g_running && queued()) dma_start();
    irq_restore(fl);
}

void hda_pcm_stop(void) {
    if (!g_ready) return;
    uint32_t fl = irq_save();
    track();
    dma_stop();
    uint32_t left = queued();
    g_total -= left < g_total ? left : g_total;
    rewind_ring();
    for (uint32_t i = 0; i < HDA_RING_FRAMES; i++) ((volatile uint32_t *)g_ring)[i] = 0;
    irq_restore(fl);
}

uint32_t hda_pcm_queued(void) {
    uint32_t fl = irq_save();
    track();
    uint32_t q = queued();
    irq_restore(fl);
    return q;
}

uint32_t hda_pcm_space(const hda_stream_t *s) {
    if (!g_ready) return 0;
    uint32_t fl = irq_save();
    track();
    uint32_t q = ahead(s);
    irq_restore(fl);
    return HDA_QUEUE_MAX - q;
}

uint32_t hda_pcm_played(void) {
    uint32_t fl = irq_save();
    track();
    uint32_t q = queued(), p = q < g_total ? g_total - q : 0;
    irq_restore(fl);
    return p;
}

void hda_pcm_poll(void) {
    uint32_t fl = irq_save(), before = g_hw;
    int was = g_running;
    track();
    if (was && g_hw != before && g_notify) g_notify();
    irq_restore(fl);
}

uint32_t hda_pcm_underruns(void)            { return g_underruns; }
uint32_t hda_irq_count(void)                { return g_irqs; }
void     hda_set_notify(void (*fn)(void))   { g_notify = fn; }
int      hda_present(void)                  { return g_ready; }
int      hda_state(void)                    { return g_ready ? HDA_READY : g_state; }
const char *hda_name(void)                  { return g_ready ? hda_codec_name(g_codec.vendor) : ""; }
void     hda_set_gain(uint32_t q15)         { g_gain = q15 > 32768 ? 32768 : q15; }

const char *hda_output(uint32_t i, int *plugged) {
    if (!g_ready || i >= g_codec.nout) return NULL;
    *plugged = hda_codec_plugged(&g_codec, g_codec.out[i].nid[0]);
    return hda_codec_output_kind(&g_codec, i);
}

void hda_dump(char *out, uint32_t max, int all) {
    if (!g_ready) return;
    hda_codec_dump(&g_codec, out, max, all);
    if (!all) return;
    uint32_t fl = irq_save();
    uint32_t loud = 0;                                             /* halkada sıfırdan farklı kare: DMA'nın çalacağı ses */
    for (uint32_t i = 0; i < HDA_RING_FRAMES; i++) loud += ((volatile uint32_t *)g_ring)[i] != 0;
    irq_restore(fl);
    cmd_printf(out, max, "  dma: %s, stream %u, ctl %08x, format %04x, at %u / %u, ring %u frames of sound, gain %u, gcap %04x%s\n",
               g_running ? "running" : "stopped", g_sd, r32(sd(SD_CTL)), r16(sd(SD_FMT)), r32(sd(SD_LPIB)), RING_BYTES, loud, g_gain, r16(R_GCAP),
               g_immediate ? ", immediate commands" : "");
}

/* ── Açılış ─────────────────────────────────────────────────────────────── */

static uint32_t cfg_r(const pci_device_t *p, uint8_t o) { return pci_config_read32(p->bus, p->device, p->function, o); }
static void cfg_w(const pci_device_t *p, uint8_t o, uint32_t v) { pci_config_write32(p->bus, p->device, p->function, o, v); }

static void pci_prepare(const pci_device_t *p) {
    /* BIOS aygıtı uykuda (D3) bırakmış olabilir */
    if (cfg_r(p, 0x04) & (1u << 20)) {
        uint8_t cap = (uint8_t)(cfg_r(p, 0x34) & 0xFC);
        for (int i = 0; i < 48 && cap; i++) {
            uint32_t h = cfg_r(p, cap);
            if ((h & 0xFF) == 1) {
                uint32_t pm = cfg_r(p, (uint8_t)(cap + 4));
                if (pm & 3) { cfg_w(p, (uint8_t)(cap + 4), (pm & ~3u) & 0x7FFFu); delay_us(10000); }
                break;
            }
            cap = (uint8_t)((h >> 8) & 0xFC);
        }
    }
    /* Bellek erişimi + DMA açık, INTx yasağı kapalı (üst yarı: durum bitleri, yazma) */
    cfg_w(p, 0x04, (cfg_r(p, 0x04) & 0xFFFFu & ~(1u << 10)) | 0x6u);
    if (p->vendor_id == 0x8086) {
        cfg_w(p, 0x44, cfg_r(p, 0x44) & ~7u);                      /* TCSEL: varsayılan trafik sınıfı */
        if (p->device_id == 0x3B56 || p->device_id == 0x3B57)
            cfg_w(p, 0x78, cfg_r(p, 0x78) & 0xFFFFu & ~(1u << 11));  /* DEVC: önbelleği izle */
    }
}

static int controller_reset(void) {
    uint32_t gcap = r16(R_GCAP), n = ((gcap >> 8) & 0xF) + ((gcap >> 12) & 0xF) + ((gcap >> 3) & 0x1F);
    if (r32(R_GCTL) & 1) {                                         /* BIOS'tan kalan DMA'yı durdur */
        w32(R_INTCTL, 0);
        for (uint32_t i = 0; i < n; i++) w32(SD_BASE(i) + SD_CTL, 0);
        w8(R_CORBCTL, 0);
        w8(R_RIRBCTL, 0);
        delay_us(100);
    }
    w32(R_GCTL, r32(R_GCTL) & ~1u);
    if (!WAIT_FOR(!(r32(R_GCTL) & 1), 100000)) return -1;
    delay_us(200);
    w32(R_GCTL, r32(R_GCTL) | 1u);
    if (!WAIT_FOR(r32(R_GCTL) & 1, 100000)) return -1;
    delay_us(2000);                                                /* codec'lerin kendini bildirmesi: en az 521 us */
    w16(R_WAKEEN, 0);
    return 0;
}

static int try_controller(const pci_device_t *p) {
    uint32_t phys = p->bar0 & ~0xFu;
    if (!phys || (p->bar0 & 1) || (((p->bar0 >> 1) & 3) == 2 && p->bar1)) {
        kwarn("hda", "%x:%x: unusable BAR0", p->vendor_id, p->device_id);
        return -1;
    }
    pci_prepare(p);
    g_mmio = vmm_map_mmio(phys, 0x4000);
    if (!g_mmio) return -1;

    if (r16(R_GCAP) == 0xFFFF || controller_reset() < 0) {
        kwarn("hda", "%x:%x: controller does not reset", p->vendor_id, p->device_id);
        return -1;
    }
    uint32_t found = r16(R_STATESTS) & 0x7FFF;
    w16(R_STATESTS, (uint16_t)found);
    g_immediate = g_dead = 0;
    rings_start();

    /* H55'te aynı hatta iki codec vardır: 0 = ALC662, 3 = tümleşik ekran kartının HDMI sesi.
     * Analog çıkışı olan seçilir. */
    for (uint8_t a = 0; a < 15; a++) {
        if (!(found & (1u << a))) continue;
        g_codec.cmd = hda_cmd;
        g_codec.delay_us = delay_us;
        g_codec.addr = a;
        g_dead = 0;
        int r = hda_codec_probe(&g_codec);
        kdbg("hda", "codec %u: %s %x, %u outputs", a, r < 0 ? "no answer" : hda_codec_name(g_codec.vendor),
             g_codec.vendor, g_codec.nout);
        if (r == 0 && g_codec.nout) return 0;
    }
    if (!found) kwarn("hda", "%x:%x: no analog codec (onboard audio off in BIOS?)", p->vendor_id, p->device_id);
    controller_reset();
    return -1;
}

int hda_init(void) {
    if (g_ready) return 0;
    if (!boot_cfg_int("sound", 1)) { g_state = HDA_OFF; kinfo("hda", "disabled in boot.cfg"); return -1; }

    /* Takılı bir ekran kartının HDMI sesi de aynı sınıftadır: analog çıkışı olan ilk denetleyici */
    const pci_device_t *dev;
    uint32_t *page = NULL;
    for (uint32_t i = 0; (dev = pci_get(i)); i++) {
        if (dev->class_id != 0x04 || dev->subclass_id != 0x03) continue;
        g_state = HDA_FAILED;                                      /* kart var; hazır olunca g_ready geçerlidir */
        if (!page && !(page = dma_alloc(3 * VMM_PAGE_SIZE))) { kerr("hda", "out of memory"); return -1; }
        g_corb = page;
        g_rirb = page + 0x200;                                     /* 0x800 bayt */
        g_pos = page + 0x400;                                      /* 2. sayfa */
        g_bdl = (bdl_t *)(page + 0x800);                           /* 3. sayfa */
        if (try_controller(dev) == 0) break;
    }
    if (!dev) return -1;

    uint32_t gcap = r16(R_GCAP);
    g_sd = (gcap >> 8) & 0xF;                                      /* sıra: giriş akışları, sonra çıkışlar */
    if (!((gcap >> 12) & 0xF)) { kerr("hda", "no output stream"); return -1; }
    g_ring = dma_alloc(RING_BYTES);
    if (!g_ring) { kerr("hda", "out of memory"); return -1; }
    for (uint32_t i = 0; i < PERIODS; i++)
        g_bdl[i] = (bdl_t){ (uint32_t)g_ring + i * (RING_BYTES / PERIODS), 0, RING_BYTES / PERIODS, 1 };
    w32(R_DPUBASE, 0);
    w32(R_DPLBASE, (uint32_t)g_pos | 1);
    hda_codec_setup(&g_codec, TAG);

    g_use_irq = dev->interrupt_line > 0 && dev->interrupt_line < 16;
    if (g_use_irq) irq_install_handler(dev->interrupt_line, hda_irq);
    g_ready = 1;
    kinfo("hda", "%s, %u outputs, IRQ %u%s", hda_codec_name(g_codec.vendor), g_codec.nout, dev->interrupt_line,
          g_use_irq ? "" : " (none: polled)");
    return 0;
}
