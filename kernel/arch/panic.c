/* =============================================================================
 * ZeruX OS — Panik ekranı (bkz. panic.h)
 * File: kernel/arch/panic.c
 * =============================================================================
 * Heap, dosya sistemi, zamanlayıcı ve kilit kullanılmaz: hepsi bozulmuş olabilir.
 */
#include "panic.h"
#include "boot_cfg.h"
#include "keyboard.h"
#include "ports.h"
#include "usb.h"
#include "vbe.h"
#include "vfs.h"
#include "vga.h"

#define LEDS_ALL 7
#define SPIN_MAX 8000000                 /* RTC ilerlemiyorsa bir saniye yerine bu kadar okuma */

enum { T_TITLE, T_WHY, T_WHAT, T_ERROR, T_TASK, T_SERIAL, T_REBOOT, T_COUNT };

static const char *const TEXT[2][T_COUNT] = {
    { "The system crashed", "ZeruX was stopped so that your files are not damaged.", "Restart the computer. Unsaved work is lost.",
      "Kernel panic: ", "Running: ", "The full report was written to the serial port (COM1).", "The computer will restart by itself." },
    { "Sistem çöktü", "Dosyalarınız zarar görmesin diye ZeruX durduruldu.", "Bilgisayarı yeniden başlatın. Kaydedilmemiş işler kayboldu.",
      "Kernel panic: ", "Çalışan: ", "Ayrıntılı rapor seri porta (COM1) yazıldı.", "Bilgisayar kendiliğinden yeniden başlayacak." },
};
static int g_tr;

const char *panic_language(const char *code) {
    if (code && !code[2] && ((code[0] == 't' && code[1] == 'r') || (code[0] == 'e' && code[1] == 'n'))) g_tr = code[0] == 't';
    return g_tr ? "tr" : "en";
}

void panic_load_language(void) {
    uint8_t b[8] = { 0 };
    vfs_node_t *n = vfs_lookup("/disk/fat0/cfg/lang.cfg");
    if (!n || !n->ops || !n->ops->read || n->ops->read(n, 0, 7, b) < 7 || b[4] != '=') return;
    panic_language((char[]){ (char)b[5], (char)b[6], 0 });
}

typedef struct { char s[112]; uint32_t n; } line_t;

static void add(line_t *l, const char *s) {
    while (*s && l->n < sizeof(l->s) - 1) l->s[l->n++] = *s++;
    l->s[l->n] = '\0';
}

static void add_hex(line_t *l, const char *name, uintptr_t v) {
    char h[2 * sizeof(v) + 3] = "0x";
    int n = 2 * sizeof(v);
    for (int i = 0; i < n; i++) h[2 + i] = "0123456789abcdef"[v >> (4 * (n - 1 - i)) & 0xF];
    h[2 + n] = '\0';
    add(l, name);
    add(l, h);
}

static void screen(const char *reason, const registers_t *regs, const task_t *t, uintptr_t cr2, int reboot) {
    const char *const *text = TEXT[g_vbe_enabled ? g_tr : 0];            /* VGA metin yazı tipinde ş, ğ, ı yok */
    line_t why = { .n = 0 }, task = { .n = 0 }, where = { .n = 0 };
    add(&why, text[T_ERROR]);
    add(&why, reason);
    if (t) { add(&task, text[T_TASK]); add(&task, t->name); }
    if (regs) {
        add_hex(&where, ARCH_IP_NAME " ", regs_ip(regs));
        add_hex(&where, "   ERR ", regs->err_code);
        if (regs->int_no == 14) add_hex(&where, "   CR2 ", cr2);
    }
    const char *last = text[reboot ? T_REBOOT : T_WHAT];

    if (!g_vbe_enabled) {
        vga_init(COLOR_LIGHT_GREY, COLOR_BLACK);
        vga_puts_centered(5, ":(", vga_attr(COLOR_WHITE, COLOR_BLACK));
        vga_puts_centered(7, text[T_TITLE], vga_attr(COLOR_WHITE, COLOR_BLACK));
        vga_puts_centered(9, last, vga_attr(COLOR_LIGHT_GREY, COLOR_BLACK));
        vga_puts_centered(12, why.s, vga_attr(COLOR_LIGHT_CYAN, COLOR_BLACK));
        vga_puts_centered(13, task.s, vga_attr(COLOR_LIGHT_GREY, COLOR_BLACK));
        vga_puts_centered(14, where.s, vga_attr(COLOR_LIGHT_GREY, COLOR_BLACK));
        return;
    }

    const uint32_t bg = 0x000000, white = 0xFFFFFF, soft = 0xC8D2DC, dim = 0x7D8A99, accent = 0x35B8F0;
    uint32_t x = g_vbe_width / 8, y = g_vbe_height / 6;
    vbe_fill_rect(0, 0, g_vbe_width, g_vbe_height, bg);
    vbe_draw_big(x, y, ":(", 8, white);                                  y += 160;
    vbe_draw_big(x, y, text[T_TITLE], 3, white);                         y += 72;
    vbe_draw_string(x, y, text[T_WHY], soft, bg);                        y += 24;
    vbe_draw_string(x, y, last, soft, bg);                               y += 56;
    vbe_draw_string(x, y, why.s, accent, bg);                            y += 24;
    vbe_draw_string(x, y, task.s, dim, bg);                              y += 20;
    vbe_draw_string(x, y, where.s, dim, bg);                             y += 40;
    vbe_draw_string(x, y, text[T_SERIAL], dim, bg);
    vbe_flush_rect(0, 0, (int32_t)g_vbe_width, (int32_t)g_vbe_height);   /* vbe_refresh_screen yalnızca işaretli alanları kopyalar */
}

static void leds(uint8_t v) {
    keyboard_set_leds(v);
    usb_hid_panic_leds(v);
}

static uint8_t rtc_second(void) { outb(0x70, 0x80); return inb(0x71); }

void panic_show(const char *reason, const registers_t *regs, const task_t *t, uintptr_t cr2) {
    int left = boot_cfg_int("panic_reboot", 0), reboot = left > 0;
    screen(reason, regs, t, cr2, reboot);

    /* Zamanlayıcı durdu, saniye RTC'den sayılır. Işıklar saniyenin yarısında yanar, yarısında söner:
     * yarısının kaç okuma sürdüğü bir önceki saniyeden bilinir */
    for (int half = SPIN_MAX / 2;;) {
        uint8_t sec = rtc_second();
        int n = 0;
        leds(LEDS_ALL);
        for (; n < SPIN_MAX && rtc_second() == sec; n++) if (n == half) leds(0);
        if (n <= half) leds(0);
        half = n / 2;
        if (reboot && --left <= 0) outb(0x64, 0xFE);                     /* 8042: işlemciyi sıfırla */
    }
}
