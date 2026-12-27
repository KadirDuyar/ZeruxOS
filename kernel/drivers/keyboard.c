/* =============================================================================
 * ZeruX OS — PS/2 Keyboard Driver Implementasyonu
 * File: kernel/drivers/keyboard.c
 * =============================================================================
 *
 * Scancode Set 1 kodlarını okur ve iki yere yazar: pencere sistemi için olay
 * halkası (tuş kodu + Unicode karakter + değiştiriciler), konsol için UTF-8
 * karakter tamponu. Düzenler: Türkçe Q (varsayılan) ve ABD; boot.cfg keyboard=trq|us.
 * =============================================================================
 */

#include "klog.h"
#include "keyboard.h"
#include "ports.h"
#include "isr.h"
#include "irq.h"
#include "serial.h"
#include "vbe.h"
#include "cpu.h"
#include "libc.h"
#include "timer.h"
#include <zerux/abi.h>
#include <stdbool.h>

#define KBD_BUFFER_SIZE 256
#define KBD_EVENT_SIZE  64

static char     kbd_buffer[KBD_BUFFER_SIZE];
static uint16_t kbd_head = 0;
static uint16_t kbd_tail = 0;

static kbd_event_t kbd_events[KBD_EVENT_SIZE];
static uint16_t    kbd_ev_head = 0;
static uint16_t    kbd_ev_tail = 0;

static bool shift_pressed    = false;
static bool caps_lock_active = false;
static bool ctrl_pressed     = false;
static bool alt_pressed      = false;
static bool altgr_pressed    = false;
static bool num_lock_active  = true;     /* sağdaki sayı takımı rakam yazar */
static bool led_data_pending = false;
static bool layout_tr        = true;
static bool e0_prefix        = false;
volatile bool shell_interrupt_requested = false;

static uint8_t current_mods(void) {
    uint8_t m = 0;
    if (shift_pressed)    m |= ZX_MOD_SHIFT;
    if (ctrl_pressed)     m |= ZX_MOD_CTRL;
    if (caps_lock_active) m |= ZX_MOD_CAPS;
    if (alt_pressed)      m |= ZX_MOD_ALT;
    return m;
}

static void event_put(uint32_t code, uint32_t ch, bool pressed) {
    uint16_t next = (uint16_t)((kbd_ev_head + 1) % KBD_EVENT_SIZE);
    if (next == kbd_ev_tail) {
        /* Dolu: en eski olayı düşür, IRQ asla beklemez */
        kbd_ev_tail = (uint16_t)((kbd_ev_tail + 1) % KBD_EVENT_SIZE);
    }
    kbd_events[kbd_ev_head].code    = code;
    kbd_events[kbd_ev_head].ch      = ch;
    kbd_events[kbd_ev_head].pressed = pressed ? 1u : 0u;
    kbd_events[kbd_ev_head].mods    = current_mods();
    kbd_ev_head = next;
}

static uint32_t map_extended_key(uint8_t sc) {
    switch (sc) {
        case 0x48: return ZX_KEY_UP;
        case 0x50: return ZX_KEY_DOWN;
        case 0x4B: return ZX_KEY_LEFT;
        case 0x4D: return ZX_KEY_RIGHT;
        case 0x47: return ZX_KEY_HOME;
        case 0x4F: return ZX_KEY_END;
        case 0x49: return ZX_KEY_PGUP;
        case 0x51: return ZX_KEY_PGDN;
        case 0x52: return ZX_KEY_INSERT;
        case 0x53: return ZX_KEY_DELETE;
        case 0x37: return ZX_KEY_PRTSC;
        default:   return ZX_KEY_NONE;
    }
}

static uint32_t map_fn_key(uint8_t sc) {
    if (sc >= 0x3B && sc <= 0x44) return ZX_KEY_F1 + (uint32_t)(sc - 0x3B);
    if (sc == 0x57) return ZX_KEY_F11;
    if (sc == 0x58) return ZX_KEY_F12;
    if (sc == 0x54) return ZX_KEY_PRTSC;                  /* PS/2: Alt basılıyken */
    return ZX_KEY_NONE;
}

/* Scancode Set 1 -> ASCII Tablosu (Normal Keys) */
static const char scancode_ascii_normal[128] = {
    0,   27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
  '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
     0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
     0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',   0,
   '*',   0, ' '                                   /* 0x47-0x53 sayı takımı: keyboard_feed */
};

/* Scancode Set 1 -> ASCII Tablosu (Shift Keys) */
static const char scancode_ascii_shift[128] = {
    0,   27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
  '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
     0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
     0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',   0,
   '*',   0, ' '                                   /* 0x47-0x53 sayı takımı: keyboard_feed */
};

/* Tampona Karakter Ekle */
static void buffer_put(char ch) {
    uint16_t next_head = (kbd_head + 1) % KBD_BUFFER_SIZE;
    if (next_head != kbd_tail) {
        kbd_buffer[kbd_head] = ch;
        kbd_head = next_head;
    }
}

/* Türkçe Q'nun ABD düzeninden ayrılan tuşları (Unicode). 0: o birleşim boş */
static const struct { uint8_t sc; uint16_t normal, shift, altgr; } g_trq[] = {
    { 0x02, '1', '!', '>' },  { 0x03, '2', '\'', 0 },   { 0x04, '3', '^', '#' },  { 0x05, '4', '+', '$' },
    { 0x06, '5', '%', 0 },    { 0x07, '6', '&', 0 },    { 0x08, '7', '/', '{' },  { 0x09, '8', '(', '[' },
    { 0x0A, '9', ')', ']' },  { 0x0B, '0', '=', '}' },  { 0x0C, '*', '?', '\\' }, { 0x0D, '-', '_', '|' },
    { 0x10, 'q', 'Q', '@' },
    { 0x17, 0x131, 'I', 0 },                            /* ı I */
    { 0x1A, 0x11F, 0x11E, 0 },                          /* ğ Ğ */
    { 0x1B, 0xFC, 0xDC, '~' },                          /* ü Ü */
    { 0x27, 0x15F, 0x15E, 0 },                          /* ş Ş */
    { 0x28, 'i', 0x130, 0 },                            /* i İ */
    { 0x29, '"', 0, '<' },    { 0x2B, ',', ';', '`' },
    { 0x33, 0xF6, 0xD6, 0 },                            /* ö Ö */
    { 0x34, 0xE7, 0xC7, 0 },                            /* ç Ç */
    { 0x35, '.', ':', 0 },    { 0x56, '<', '>', '|' },
};

static uint32_t layout_char(uint8_t sc) {
    uint32_t normal = (uint8_t)scancode_ascii_normal[sc], shift = (uint8_t)scancode_ascii_shift[sc], altgr = 0;
    if (sc == 0x56) { normal = '\\'; shift = '|'; }     /* sol Shift'in yanındaki ek tuş */
    for (uint32_t i = 0; layout_tr && i < sizeof(g_trq) / sizeof(g_trq[0]); i++) {
        if (g_trq[i].sc != sc) continue;
        normal = g_trq[i].normal; shift = g_trq[i].shift; altgr = g_trq[i].altgr;
    }
    if (layout_tr && altgr_pressed) return altgr;
    bool letter = (normal >= 'a' && normal <= 'z') || normal > 127;       /* Caps Lock yalnızca harflere */
    return (shift_pressed ^ (caps_lock_active && letter)) ? shift : normal;
}

/* Karakteri konsol tamponuna UTF-8 olarak yazar */
static void buffer_put_cp(uint32_t cp) {
    if (cp < 0x80) { buffer_put((char)cp); return; }
    buffer_put((char)(0xC0 | (cp >> 6)));                 /* düzenlerdeki en büyük kod 0x15F */
    buffer_put((char)(0x80 | (cp & 0x3F)));
}

/* Num Lock / Caps Lock ışıkları: 0xED gönderilir, klavye 0xFA ile yanıtlayınca durum gönderilir */
static bool controller_ready(void) {
    for (int i = 0; i < 10000; i++) if (!(inb(KEYBOARD_STATUS_PORT) & 2)) return true;
    return false;
}

static void leds_update(void) {
    static uint32_t sent_ms;
    uint32_t now = timer_get_uptime_ms();
    /* Yanıt beklenirken ikinci 0xED veri sanılırdı; güncel durum zaten yanıt gelince gönderilir */
    if (led_data_pending && now - sent_ms < 500) return;
    if (!controller_ready()) return;
    led_data_pending = true;
    sent_ms = now;
    outb(KEYBOARD_DATA_PORT, 0xED);
}

/* Değiştirici tuşlar; bu tuşlar olay üretmez */
static bool modifier_key(uint8_t sc, bool ext, bool pressed) {
    if (sc == 0x2A || sc == 0x36) { if (!ext) shift_pressed = pressed; return true; }   /* E0 2A: sahte Shift */
    if (sc == 0x1D) { ctrl_pressed = pressed; return true; }
    if (sc == 0x38) { if (ext) altgr_pressed = pressed; else alt_pressed = pressed; return true; }
    if (ext || (sc != 0x3A && sc != 0x45)) return false;
    if (pressed) {
        if (sc == 0x3A) caps_lock_active = !caps_lock_active;
        else            num_lock_active  = !num_lock_active;
        leds_update();
    }
    return true;
}

void keyboard_feed(uint8_t scancode) {
    static uint8_t skip = 0;                              /* Pause: E1 1D 45 E1 9D C5; Ctrl ve Num Lock sanılmasın */
    if (skip) { skip--; return; }
    if (scancode == 0xE1) { skip = 2; return; }
    if (scancode == 0xE0) { e0_prefix = true; return; }
    bool ext = e0_prefix, pressed = !(scancode & 0x80);
    uint8_t sc = scancode & 0x7F;
    e0_prefix = false;
    if (modifier_key(sc, ext, pressed)) return;

    uint32_t code = ZX_KEY_NONE, ch = 0;
    if (sc >= 0x47 && sc <= 0x53) {
        /* Aynı kodlar: E0 ile ok/Home/Delete..., E0'sız sağdaki sayı takımı */
        static const char PAD[] = "789-456+1230.";
        bool sign = sc == 0x4A || sc == 0x4E;             /* - ve + Num Lock'a bakmaz */
        if (!ext && (sign || (num_lock_active ^ shift_pressed))) ch = (uint8_t)PAD[sc - 0x47];
        else code = map_extended_key(sc);
    } else if (ext) {
        if (sc == 0x1C) ch = '\n';                        /* sayı takımının Enter ve / tuşları */
        else if (sc == 0x35) ch = '/';
        else code = map_extended_key(sc);
    } else {
        code = map_fn_key(sc);
        if (code == ZX_KEY_NONE) ch = layout_char(sc);
    }
    if (ch && ch < 128) code = ch;
    if (code == ZX_KEY_NONE && !ch) return;

    if (ctrl_pressed && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))) {
        code = ch | 0x20;                                 /* Ctrl+C -> kod 'c', karakter 0x03 */
        ch &= 0x1F;
        if (pressed && ch == 0x03) shell_interrupt_requested = true;
    }
    event_put(code, ch, pressed);
    if (!pressed) return;
    if (ch) { buffer_put_cp(ch); return; }
    char arrow = code == ZX_KEY_UP ? 'A' : code == ZX_KEY_DOWN ? 'B' : code == ZX_KEY_RIGHT ? 'C' : code == ZX_KEY_LEFT ? 'D' : 0;
    if (arrow) { buffer_put(27); buffer_put('['); buffer_put(arrow); }    /* konsol: VT100 */
}

static void keyboard_callback(registers_t *regs) {
    (void)regs;
    uint8_t b = inb(KEYBOARD_DATA_PORT);
    if (b == 0xFA || b == 0xFE) {                         /* komut yanıtı, tuş değil */
        if (b == 0xFA && led_data_pending && controller_ready())
            outb(KEYBOARD_DATA_PORT, (uint8_t)((num_lock_active ? 2 : 0) | (caps_lock_active ? 4 : 0)));
        led_data_pending = false;
        return;
    }
    keyboard_feed(b);
}

bool keyboard_set_layout(const char *name) {
    bool tr = !kstrcmp(name, "trq");
    if (!tr && kstrcmp(name, "us")) return false;
    layout_tr = tr;
    return true;
}

const char *keyboard_layout(void) { return layout_tr ? "trq" : "us"; }

uint8_t keyboard_leds(void) { return (uint8_t)((num_lock_active ? 1 : 0) | (caps_lock_active ? 2 : 0)); }

void keyboard_sync_leds(void) {
    uint32_t fl = irq_save();
    leds_update();
    irq_restore(fl);
}

/* =============================================================================
 * keyboard_init() — PS/2 Klavye Sürücüsünü Başlat
 * =============================================================================
 */
void keyboard_init(void) {
    kbd_head = 0;
    kbd_tail = 0;
    kbd_ev_head = 0;
    kbd_ev_tail = 0;
    shift_pressed = false;
    caps_lock_active = false;
    ctrl_pressed = false;
    alt_pressed = false;
    altgr_pressed = false;
    num_lock_active = true;
    e0_prefix = false;
    shell_interrupt_requested = false;

    /* IRQ1 (Keyboard) kesmesini IRQ dispatcher'a kaydet */
    irq_install_handler(IRQ1_KEYBOARD, keyboard_callback);

    kdbg("input", "PS/2 keyboard on IRQ1");
}

/* =============================================================================
 * keyboard_getchar() — Tampondan Tuş Oku (Non-blocking)
 * =============================================================================
 */
char keyboard_getchar(void) {
    if (kbd_head == kbd_tail) return 0;

    char ch = kbd_buffer[kbd_tail];
    kbd_tail = (kbd_tail + 1) % KBD_BUFFER_SIZE;
    return ch;
}

/* =============================================================================
 * keyboard_has_char() — Tamponda Okunacak Tuş Var mı?
 * =============================================================================
 */
bool keyboard_has_char(void) {
    return kbd_head != kbd_tail;
}

bool keyboard_get_event(kbd_event_t *out) {
    uint32_t fl = irq_save();
    if (kbd_ev_head == kbd_ev_tail) {
        irq_restore(fl);
        return false;
    }
    if (out) *out = kbd_events[kbd_ev_tail];
    kbd_ev_tail = (uint16_t)((kbd_ev_tail + 1) % KBD_EVENT_SIZE);
    irq_restore(fl);
    return true;
}

uint8_t keyboard_get_mods(void) {
    return current_mods();
}

/* =============================================================================
 * keyboard_set_leds() — PS/2 Klavye LED'lerini Ayarla
 * =============================================================================
 */
/* Kesmeler kapalıyken (panik) kullanılır: klavyenin yanıtı burada okunup atılır. PS/2 yoksa etkisizdir */
void keyboard_set_leds(uint8_t leds) {
    const uint8_t bytes[2] = { 0xED, leds };
    for (int i = 0; i < 2; i++) {
        if (!controller_ready()) return;
        outb(KEYBOARD_DATA_PORT, bytes[i]);
        for (int n = 0; n < 20000 && !(inb(KEYBOARD_STATUS_PORT) & 1); n++) { }
        if (inb(KEYBOARD_STATUS_PORT) & 1) inb(KEYBOARD_DATA_PORT);
    }
}
