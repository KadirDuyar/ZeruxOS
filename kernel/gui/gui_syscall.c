/* =============================================================================
 * ZeruX OS — Kullanıcı Alanı Pencere / Olay Sistemi Syscall'ları (50..56)
 * File: kernel/gui/gui_syscall.c
 * =============================================================================
 * Bu dosya yalnızca docs/ABI.md'deki 50..56 numaralı çağrıları uygular:
 *   50 ZX_SYS_WIN_CREATE   (const struct zx_win_create *) -> win_id | -errno
 *   51 ZX_SYS_WIN_DESTROY  (win_id)                       -> 0 | -errno
 *   52 ZX_SYS_WIN_MAP      (win_id, struct zx_win_surface *) -> 0 | -errno
 *   53 ZX_SYS_WIN_DAMAGE   (win_id, const struct zx_rect *)  -> 0 | -errno
 *   54 ZX_SYS_WIN_EVENT    (win_id, struct zx_event *, timeout_ms) -> 1 | 0 | -errno
 *   55 ZX_SYS_WIN_SET      (win_id, cmd, arg)             -> 0 | -errno
 *   56 ZX_SYS_WIN_GET      (win_id, cmd, arg)             -> değer | -errno
 *
 * Bellek güvenliği:
 *   - Paylaşılan yüzey PTE'leri VMM_FLAG_SHARED (0x200) bitini taşır.
 *   - Süreç çıkınca, öldürülünce veya execve yapınca task.c / elf.c
 *     wm_release_owner_windows() çağırır: eşleme sayfa dizini yaşarken kaldırılır,
 *     pencereyi masaüstü thread'i kapatır. vmm_free_dir() paylaşılan çerçevelere dokunmaz.
 *   - Boyut değişince eski yüzey, program WIN_MAP çağırana kadar haritalı kalır.
 * =============================================================================
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <zerux/abi.h>
#include "net.h"
#include "window.h"
#include "surface.h"
#include "framebuffer.h"
#include "mouse.h"
#include "task.h"
#include "events.h"
#include "security.h"
#include "vmm.h"
#include "object.h"
#include "timer.h"
#include "cpu.h"

static int u_ok_r(task_t *t, uintptr_t addr, uint32_t len) {
    return t && vmm_user_range_ok(t->page_directory, addr, len, 0);
}

static int u_ok_w(task_t *t, uintptr_t addr, uint32_t len) {
    return t && vmm_user_range_ok(t->page_directory, addr, len, 1);
}

static int copy_user_str(task_t *t, const char *ustr, char *dst, uint32_t max_len) {
    if (!t || !ustr || !dst || max_len == 0) return -ZX_EFAULT;
    for (uint32_t i = 0; i < max_len; i++) {
        if (i == 0 || (((uintptr_t)ustr + i) & 0xFFFu) == 0) {
            if (!u_ok_r(t, (uintptr_t)(ustr + i), 1)) return -ZX_EFAULT;
        }
        char c = ustr[i];
        dst[i] = c;
        if (c == '\0') return 0;
    }
    dst[max_len - 1] = '\0';
    return 0;
}

static window_t *get_owned_window(task_t *curr, int32_t win_id) {
    if (!curr || win_id < 0 || win_id >= WM_MAX_WINDOWS) return NULL;
    window_t *w = wm_get_window(win_id);
    if (!w || !w->is_user || w->owner_pid != (int32_t)curr->proc->pid || w->close_requested) {
        return NULL;
    }
    return w;
}

static void fill_win_info(const window_t *w, struct zx_win_info *out) {
    out->id        = w->id;
    out->owner_pid = w->owner_pid;
    out->x         = w->x;
    out->y         = w->y;
    out->w         = w->w;
    out->h         = w->h;
    out->content_w = w->content ? (int32_t)w->content->width : 0;
    out->content_h = w->content ? (int32_t)w->content->height : 0;
    out->flags     = w->flags;
    out->layer     = w->layer;
    out->state     = w->state;
    out->visible   = w->visible ? 1u : 0u;
    out->focused   = w->focused ? 1u : 0u;
    for (int i = 0; i < ZX_WIN_TITLE_MAX; i++) out->title[i] = w->title[i];
    out->title[ZX_WIN_TITLE_MAX - 1] = '\0';
}

/* Handle etiketi: yuva + seri numarası. Yuva bu arada başka programa geçtiyse
 * eski handle'ın kapanması yeni pencereye dokunmaz. */
static void *win_tag(const window_t *w) {
    return (void *)(uintptr_t)((w->serial << 8) | (uint32_t)(w->id + 1));
}

static void gui_user_win_release(void *ptr) {
    int32_t win_id = (int32_t)((uintptr_t)ptr & 0xFFu) - 1;
    uint32_t fl = irq_save();
    window_t *w = wm_get_window(win_id);
    if (w && w->is_user && win_tag(w) == ptr) {
        wm_unmap_owner_surface(w);
        w->owner_pdir = NULL;
        w->close_requested = true;
    }
    irq_restore(fl);
}

_Static_assert(USER_GUI_END <= USER_HEAP_LIMIT, "pencereler yigina degmemeli");

static uintptr_t find_free_gui_va(task_t *curr, uint32_t byte_size) {
    if (byte_size == 0 || (byte_size & 0xFFFu) != 0) return 0;
    if (byte_size > USER_GUI_END - USER_GUI_BASE) return 0;

    page_directory_t *pdir = curr->page_directory;
    uintptr_t limit = USER_GUI_END - byte_size;
    for (uintptr_t cand = USER_GUI_BASE; cand <= limit; ) {
        bool busy = false;
        uintptr_t next = cand;
        for (uint32_t off = 0; off < byte_size; off += VMM_PAGE_SIZE) {
            if (vmm_user_range_ok(pdir, cand + off, 1, 0)) {
                busy = true;
                next = cand + off + VMM_PAGE_SIZE;
                break;
            }
        }
        if (!busy) return cand;
        if (next <= cand) break;
        cand = next;
    }
    return 0;
}

/* 50: ZX_SYS_WIN_CREATE (const struct zx_win_create *req) -> win_id | -errno */
intptr_t sys_win_create_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZX_EPERM;
    if (!u_ok_r(curr, arg1, sizeof(struct zx_win_create))) return -ZX_EFAULT;
    if (!fb_is_ready()) return -ZX_EIO;             /* grafik ekran yok: pencereyi kapatacak thread de yok */

    struct zx_win_create req;
    const struct zx_win_create *ureq = (const struct zx_win_create *)arg1;
    req = *ureq;
    req.title[ZX_WIN_TITLE_MAX - 1] = '\0';

    if (req.w < 1 || req.h < 1 || req.w > ZX_WIN_MAX_DIM || req.h > ZX_WIN_MAX_DIM) {
        return -ZX_EINVAL;
    }
    if (req.layer > ZX_WIN_LAYER_TASKBAR) {
        return -ZX_EINVAL;
    }
    /* Sahte görev çubuğu ya da masaüstü çizilemesin */
    if (req.layer != ZX_WIN_LAYER_NORMAL) {
        int r = sec_check(ZX_CAP_UI_SYSTEM, "window layer");
        if (r < 0) return r;
    }

    if (req.x == ZX_WIN_POS_AUTO || req.y == ZX_WIN_POS_AUTO) {   /* kademeli yerleşim */
        int32_t off = (int32_t)(wm_get_zorder_count() % 8u) * 28;
        struct zx_rect area;
        wm_work_area(&area);
        req.x = 140 + off;
        req.y = area.y + 30 + off;
    }

    int32_t id = wm_create_window_ex(req.title, req.x, req.y, req.w, req.h,
                                     req.flags, req.layer, true,
                                     (int32_t)curr->proc->pid, curr->page_directory);
    if (id < 0) return -ZX_ENOMEM;

    /* Süreç ölürse otomatik kapatılması için handle tablosuna bağla */
    zx_kernel_object_t *obj = zx_obj_create(ZX_OBJ_WINDOW, win_tag(wm_get_window(id)), gui_user_win_release);
    if (!obj) return -ZX_ENOMEM;       /* zx_obj_create pencereyi kapattı */
    uint32_t h = zx_handle_alloc(&curr->proc->handle_table, obj);
    zx_obj_deref(obj);
    if (h == 0xFFFFFFFFu) {
        /* zx_obj_deref zaten gui_user_win_release çağırarak pencereyi kapatır */
        return -ZX_EMFILE;
    }
    return id;
}

/* 51: ZX_SYS_WIN_DESTROY (win_id) -> 0 | -errno */
intptr_t sys_win_destroy_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg2; (void)arg3;
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZX_EPERM;
    int32_t win_id = (int32_t)arg1;
    window_t *w = get_owned_window(curr, win_id);
    if (!w) return -ZX_ENOENT;

    /* Handle kapanınca gui_user_win_release eşlemeyi kaldırır; pencereyi masaüstü thread'i yok eder */
    void *tag = win_tag(w);
    for (uint32_t i = 1; i < MAX_HANDLES_PER_PROCESS; i++) {
        zx_kernel_object_t *obj = curr->proc->handle_table.objects[i];
        if (obj && obj->type == ZX_OBJ_WINDOW && obj->ptr == tag) {
            zx_handle_close(&curr->proc->handle_table, ZX_HANDLE_BASE + i);
            return 0;
        }
    }
    gui_user_win_release(tag);
    return 0;
}

/* 52: ZX_SYS_WIN_MAP (win_id, struct zx_win_surface *out) -> 0 | -errno */
intptr_t sys_win_map_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZX_EPERM;
    if (!u_ok_w(curr, arg2, sizeof(struct zx_win_surface))) return -ZX_EFAULT;

    window_t *w = get_owned_window(curr, (int32_t)arg1);
    if (!w || !w->content || !w->content->is_shared || !w->content->pixels) {
        return -ZX_ENOENT;
    }

    uint32_t fl = irq_save();
    if (w->id == -1 || w->close_requested || !w->content || !w->content->is_shared) {
        irq_restore(fl);
        return -ZX_ENOENT;
    }
    gfx_surface_t *surf = w->content;
    uint32_t byte_size = surf->byte_size;
    uint32_t width = surf->width;
    uint32_t height = surf->height;
    uint32_t pitch = surf->pitch;
    uintptr_t kva = (uintptr_t)surf->pixels;

    if (w->mapped_va != 0 && w->mapped_surf == surf) {
        uintptr_t existing = w->mapped_va;
        irq_restore(fl);
        struct zx_win_surface *out = (struct zx_win_surface *)arg2;
        out->pixels    = existing;
        out->width     = width;
        out->height    = height;
        out->pitch     = pitch;
        out->byte_size = byte_size;
        return 0;
    }

    if (byte_size == 0 || (byte_size & 0xFFFu) != 0) {
        irq_restore(fl);
        return -ZX_EINVAL;
    }

    uintptr_t user_va = find_free_gui_va(curr, byte_size);
    if (user_va == 0) {
        irq_restore(fl);
        return -ZX_ENOMEM;
    }

    page_directory_t *kpdir = vmm_get_kernel_page_directory();
    page_directory_t *updir = curr->page_directory;
    uint32_t mapped = 0;
    for (; mapped < byte_size; mapped += VMM_PAGE_SIZE) {
        uintptr_t phys = vmm_get_physical_address(kpdir, kva + mapped);
        if (phys == 0 ||
            vmm_map_page(updir, user_va + mapped, phys,
                         VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_SHARED | VMM_FLAG_NOEXEC) != 0) {
            for (uint32_t back = 0; back < mapped; back += VMM_PAGE_SIZE) {
                vmm_unmap_page(updir, user_va + back);
            }
            irq_restore(fl);
            return -ZX_ENOMEM;
        }
    }

    wm_unmap_owner_surface(w);          /* yenisi hazır: eski boyutun yüzeyi artık gidebilir */
    w->owner_pdir = updir;
    w->mapped_va = user_va;
    w->mapped_bytes = byte_size;
    w->mapped_surf = surf;
    irq_restore(fl);

    struct zx_win_surface *out = (struct zx_win_surface *)arg2;
    out->pixels    = user_va;
    out->width     = width;
    out->height    = height;
    out->pitch     = pitch;
    out->byte_size = byte_size;
    return 0;
}

/* 53: ZX_SYS_WIN_DAMAGE (win_id, const struct zx_rect *rect) -> 0 | -errno */
intptr_t sys_win_damage_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    (void)arg3;
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZX_EPERM;
    window_t *w = get_owned_window(curr, (int32_t)arg1);
    if (!w) return -ZX_ENOENT;

    if (arg2 == 0) {
        wm_mark_content_damage(w->id, 0, 0, 0, 0);
        return 0;
    }
    if (!u_ok_r(curr, arg2, sizeof(struct zx_rect))) return -ZX_EFAULT;
    const struct zx_rect *r = (const struct zx_rect *)arg2;
    if (r->w < 0 || r->h < 0) return -ZX_EINVAL;
    if (r->w == 0 || r->h == 0) return 0;
    wm_mark_content_damage(w->id, r->x, r->y, r->w, r->h);
    return 0;
}

/* 54: ZX_SYS_WIN_EVENT (win_id, struct zx_event *ev, timeout_ms) -> 1 | 0 | -errno */
intptr_t sys_win_event_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZX_EPERM;
    if (!u_ok_w(curr, arg2, sizeof(struct zx_event))) return -ZX_EFAULT;

    int32_t win_id = (int32_t)arg1;
    if (!get_owned_window(curr, win_id)) return -ZX_ENOENT;

    int32_t timeout_ms = (int32_t)arg3;
    uint32_t start = timer_get_uptime_ms();
    struct zx_event ev;

    for (;;) {
        int32_t r = wm_pop_event(win_id, &ev);
        if (r == 1) {
            *(struct zx_event *)arg2 = ev;
            return 1;
        }
        if (r < 0 || !get_owned_window(curr, win_id)) return -ZX_ENOENT;
        if (timeout_ms == 0) return 0;
        uint32_t passed = timer_get_uptime_ms() - start;
        if (timeout_ms > 0 && passed >= (uint32_t)timeout_ms) return 0;
        win_event_wait(win_id, timeout_ms > 0 ? (uint32_t)timeout_ms - passed : POLL_RECHECK_MS);
    }
}

/* 55: ZX_SYS_WIN_SET (win_id, cmd, arg) -> 0 | -errno */
intptr_t sys_win_set_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZX_EPERM;

    int32_t win_id = (int32_t)arg1;
    uint32_t cmd = (uint32_t)arg2;
    if (win_id < 0 || win_id >= WM_MAX_WINDOWS) return -ZX_EINVAL;
    window_t *w = wm_get_window(win_id);
    if (!w || w->close_requested) return -ZX_ENOENT;

    /* Başkasının penceresini yalnızca görev çubuğu / masaüstü kabuğu öne getirir, küçültür */
    int allowed = sec_check_window(w->owner_pid);
    if (allowed < 0) return allowed;
    if (cmd == ZX_WIN_SET_FOCUS) {
        wm_focus_window(win_id);
        return 0;
    }
    if (cmd == ZX_WIN_SET_RAISE) {
        wm_raise_window(win_id);
        return 0;
    }
    if (cmd == ZX_WIN_SET_MINIMIZE) {
        wm_minimize_window(win_id, arg3 == 0);
        return 0;
    }
    if (cmd == ZX_WIN_SET_CLOSE) {
        if (!w->is_user) return -ZX_EPERM;
        wm_ask_close(win_id);
        return 0;
    }
    if (cmd == ZX_WIN_SET_STATE) {
        if (arg3 > ZX_WIN_STATE_MAXIMIZED) return -ZX_EINVAL;
        wm_set_state(win_id, (uint32_t)arg3);
        return 0;
    }

    /* Diğer ayarlar yalnızca pencere sahibine açıktır */
    if (!w->is_user || w->owner_pid != (int32_t)curr->proc->pid) return -ZX_EPERM;

    switch (cmd) {
        case ZX_WIN_SET_TITLE: {
            char title[ZX_WIN_TITLE_MAX];
            int r = copy_user_str(curr, (const char *)arg3, title, sizeof(title));
            if (r < 0) return r;
            wm_set_title(win_id, title);
            return 0;
        }
        case ZX_WIN_SET_POS: {
            if (!u_ok_r(curr, arg3, sizeof(struct zx_rect))) return -ZX_EFAULT;
            const struct zx_rect *rc = (const struct zx_rect *)arg3;
            wm_move_window(win_id, rc->x, rc->y);
            return 0;
        }
        case ZX_WIN_SET_SIZE: {
            if (!u_ok_r(curr, arg3, sizeof(struct zx_rect))) return -ZX_EFAULT;
            const struct zx_rect *rc = (const struct zx_rect *)arg3;
            if (rc->w < 1 || rc->h < 1 || rc->w > ZX_WIN_MAX_DIM || rc->h > ZX_WIN_MAX_DIM) {
                return -ZX_EINVAL;
            }
            /* Yüzey değişimini masaüstü thread'i güvenli biçimde yapsın */
            w->resize_req_w = rc->w;
            w->resize_req_h = rc->h;
            uint32_t start = timer_get_uptime_ms();
            while (w->resize_req_w != 0 && !w->close_requested && w->id != -1) {
                if (timer_get_uptime_ms() - start > 300u) return -ZX_ETIMEDOUT;
                task_sleep_ms(10);
            }
            return 0;
        }
        case ZX_WIN_SET_MIN_SIZE: {
            if (!u_ok_r(curr, arg3, sizeof(struct zx_rect))) return -ZX_EFAULT;
            const struct zx_rect *rc = (const struct zx_rect *)arg3;
            if (rc->w < 16 || rc->h < 16 || rc->w > ZX_WIN_MAX_DIM || rc->h > ZX_WIN_MAX_DIM) {
                return -ZX_EINVAL;
            }
            wm_set_min_size(win_id, rc->w, rc->h);
            return 0;
        }
        case ZX_WIN_SET_VISIBLE:
            wm_show_window(win_id, arg3 != 0);
            return 0;
        case ZX_WIN_SET_LAYER:
            if (arg3 > ZX_WIN_LAYER_TASKBAR) return -ZX_EINVAL;
            if (arg3 != ZX_WIN_LAYER_NORMAL) {
                int r = sec_check(ZX_CAP_UI_SYSTEM, "window layer");
                if (r < 0) return r;
            }
            wm_set_layer(win_id, (uint32_t)arg3);
            return 0;
        default:
            return -ZX_EINVAL;
    }
}

/* 56: ZX_SYS_WIN_GET (win_id, cmd, arg) -> değer | -errno */
intptr_t sys_win_get_handler(uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
    task_t *curr = task_get_current();
    if (!curr || !curr->is_user) return -ZX_EPERM;

    int32_t win_id = (int32_t)arg1;
    uint32_t cmd = (uint32_t)arg2;

    switch (cmd) {
        case ZX_WIN_GET_SCREEN: {
            if (!u_ok_w(curr, arg3, sizeof(struct zx_screen_info))) return -ZX_EFAULT;
            fb_info_t fb = fb_get_info();
            struct zx_rect area;
            wm_work_area(&area);
            struct zx_screen_info *out = (struct zx_screen_info *)arg3;
            out->width      = fb.width;
            out->height     = fb.height;
            out->bpp        = fb.bpp;
            out->titlebar_h = WM_TITLEBAR_H;
            out->taskbar_h  = (uint32_t)area.y;
            return fb_is_ready() ? 0 : -ZX_EIO;
        }
        case ZX_WIN_GET_MOUSE: {
            if (!u_ok_w(curr, arg3, sizeof(struct zx_mouse_state))) return -ZX_EFAULT;
            struct zx_mouse_state *out = (struct zx_mouse_state *)arg3;
            out->x = mouse_x;
            out->y = mouse_y;
            out->buttons = (mouse_left_btn ? ZX_BTN_LEFT : 0u) |
                           (mouse_right_btn ? ZX_BTN_RIGHT : 0u) |
                           (mouse_middle_btn ? ZX_BTN_MIDDLE : 0u);
            return 0;
        }
        case ZX_WIN_GET_PIXELS: {
            if (!u_ok_r(curr, arg3, sizeof(struct zx_grab))) return -ZX_EFAULT;
            int r = sec_check(ZX_CAP_UI_SYSTEM, "screenshot");
            if (r < 0) return r;
            const gfx_surface_t *scr = fb_get_screen_surface();
            if (!scr) return -ZX_EIO;
            struct zx_grab g = *(const struct zx_grab *)arg3;
            int32_t sw = (int32_t)scr->width, sh = (int32_t)scr->height;
            if (g.rect.x < 0 || g.rect.y < 0 || g.rect.w <= 0 || g.rect.h <= 0 || g.rect.x >= sw || g.rect.y >= sh ||
                g.rect.w > sw - g.rect.x || g.rect.h > sh - g.rect.y) return -ZX_EINVAL;
            if (!u_ok_w(curr, g.pixels, (uint32_t)g.rect.w * (uint32_t)g.rect.h * 4u)) return -ZX_EFAULT;
            for (int32_t y = 0; y < g.rect.h; y++)
                kmemcpy((uint32_t *)g.pixels + y * g.rect.w, scr->pixels + (uint32_t)(g.rect.y + y) * scr->pitch + g.rect.x, (uint32_t)g.rect.w * 4u);
            return 0;
        }
        case ZX_WIN_GET_FOCUSED:
            return wm_get_focused();
        case ZX_WIN_GET_INFO: {
            if (!u_ok_w(curr, arg3, sizeof(struct zx_win_info))) return -ZX_EFAULT;
            window_t *w = wm_get_window(win_id);
            if (!w) return -ZX_ENOENT;
            fill_win_info(w, (struct zx_win_info *)arg3);
            return 0;
        }
        case ZX_WIN_GET_LIST: {
            if (win_id <= 0) return -ZX_EINVAL;
            uint32_t max_n = (uint32_t)win_id;
            if (max_n > ZX_WIN_MAX) max_n = ZX_WIN_MAX;
            uint32_t bytes = max_n * (uint32_t)sizeof(struct zx_win_info);
            if (!u_ok_w(curr, arg3, bytes)) return -ZX_EFAULT;

            struct zx_win_info *items = (struct zx_win_info *)arg3;
            uint32_t fl = irq_save();
            uint32_t count = 0;
            uint32_t zc = wm_get_zorder_count();
            for (uint32_t i = 0; i < zc && count < max_n; i++) {
                window_t *w = wm_get_window_by_zorder(i);
                if (!w || w->close_requested) continue;
                fill_win_info(w, &items[count++]);
            }
            irq_restore(fl);
            return (int32_t)count;
        }
        default:
            return -ZX_EINVAL;
    }
}
