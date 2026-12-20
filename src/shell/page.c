/* dwm-shell/page.c - Unified 0-Alpha single-host popup drawer.
 * All bar drawers share one window, chrome, 0px anchoring, and dismissal contract:
 * click-outside, Esc, right-click, FocusOut, tag switch, or opening another overlay. */
#include "shell/page.h"
#include "common/util.h"

#include <string.h>
#include <unistd.h>

#include <X11/keysym.h>

#define MAX_PAGES 16

static const ShellPageDef* pages[MAX_PAGES];
static int npages = 0;

static Window page_win = None;
static Window page_prev_focus = None;
static as_surface page_surf;
static const ShellPageDef* active_page = NULL;
static int page_ptr_grabbed = 0;

static const ShellPageDef*
find_page(const char* id) {
    if (!id) return NULL;
    for (int i = 0; i < npages; i++) {
        if (strcmp(pages[i]->id, id) == 0)
            return pages[i];
    }
    return NULL;
}

void page_init(AshellCtx* ctx) {
    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = ctx->theme.bg_elevated.pixel;
    swa.event_mask = ExposureMask | ButtonPressMask | KeyPressMask | FocusChangeMask;
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    page_win = XCreateWindow(ctx->dpy, ctx->root, mr.x, mr.y, 280, 260, 0,
                             CopyFromParent, InputOutput, CopyFromParent,
                             CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    as_surface_init(&page_surf, ctx->dpy, ctx->screen, page_win, 280, 260);
}

int page_register(const ShellPageDef* def) {
    if (!def || !def->id || npages >= MAX_PAGES)
        return -1;
    pages[npages++] = def;
    return 0;
}

int page_open(AshellCtx* ctx, const char* id) {
    if (ctx->locked || page_win == None)
        return -1;
    const ShellPageDef* def = find_page(id);
    if (!def)
        return -1;

    menu_close(ctx);
    switcher_close(ctx);

    const ShellPageDef* prev = active_page;
    int was_open = (prev != NULL);
    active_page = def;
    if (prev && prev != def && prev->on_close)
        prev->on_close(ctx);
    if (active_page->on_open)
        active_page->on_open(ctx);

    int w = def->w > 120 ? def->w : 280;
    int h = PAGE_HDR_H + (def->h > 80 ? def->h : 200);
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    int bar_bot = (strcmp(as_cfg_get(&ctx->cfg, "bar.position", "top"), "bottom") == 0);
    int x = mr.x + mr.w - w;
    int y = bar_bot ? (mr.y + mr.h - bar_height() - h) : (mr.y + bar_height());
    if (x < mr.x) x = mr.x;
    if (y < mr.y) y = mr.y;

    XMoveResizeWindow(ctx->dpy, page_win, x, y, (unsigned int) w, (unsigned int) h);
    as_surface_resize(&page_surf, w, h);

    if (!was_open) {
        page_prev_focus = shell_save_focus(ctx->dpy);
        XMapRaised(ctx->dpy, page_win);
    } else {
        XRaiseWindow(ctx->dpy, page_win);
    }
    XSync(ctx->dpy, False);

    /* Focus without grabbing keyboard so global WM hotkeys still fire and close the drawer. */
    XSetInputFocus(ctx->dpy, page_win, RevertToPointerRoot, CurrentTime);

    if (!page_ptr_grabbed) {
        for (int i = 0; i < 20; i++) {
            if (XGrabPointer(ctx->dpy, page_win, True, ButtonPressMask,
                             GrabModeAsync, GrabModeAsync, None, None, CurrentTime) == GrabSuccess) {
                page_ptr_grabbed = 1;
                break;
            }
            usleep(5000);
        }
        if (!page_ptr_grabbed)
            as_log("dwm-shell", "page_open: XGrabPointer failed; click-outside disabled");
    }
    ctx->dirty_page = 1;
    return 0;
}

void page_toggle(AshellCtx* ctx, const char* id) {
    if (page_is_open(id))
        page_close(ctx);
    else
        page_open(ctx, id);
}

void page_close(AshellCtx* ctx) {
    if (!active_page)
        return;
    const ShellPageDef* closing = active_page;
    active_page = NULL;
    ctx->dirty_page = 0;
    if (page_ptr_grabbed) {
        XUngrabPointer(ctx->dpy, CurrentTime);
        page_ptr_grabbed = 0;
    }
    if (closing->on_close)
        closing->on_close(ctx);
    if (page_win != None)
        XUnmapWindow(ctx->dpy, page_win);
    shell_restore_focus(ctx->dpy, page_prev_focus);
    page_prev_focus = None;
    XFlush(ctx->dpy);
}

int page_is_open(const char* id) {
    return (active_page && id && strcmp(active_page->id, id) == 0);
}

int page_is_any_open(void) {
    return active_page != NULL;
}

void page_mark_dirty(AshellCtx* ctx) {
    if (active_page)
        ctx->dirty_page = 1;
}

int page_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    if (!active_page || page_win == None)
        return 0;

    if (ev->type == ButtonPress) {
        int x = ev->xbutton.x;
        int y = ev->xbutton.y;
        if (ev->xbutton.window != page_win ||
            x < 0 || y < 0 || x >= page_surf.w || y >= page_surf.h) {
            page_close(ctx);
            return 1;
        }
        if (ev->xbutton.button == Button3) {
            page_close(ctx);
            return 1;
        }
        if (y < PAGE_HDR_H) {
            if (active_page->on_header_click)
                active_page->on_header_click(ctx, x, y, ev->xbutton.button);
            return 1;
        }
        if (active_page->on_click)
            active_page->on_click(ctx, x, y - PAGE_HDR_H, ev->xbutton.button);
        return 1;
    }

    if (ev->xany.window != page_win)
        return 0;

    if (ev->type == Expose && ev->xexpose.count == 0) {
        ctx->dirty_page = 1;
        return 1;
    }
    if (ev->type == FocusOut) {
        if (ev->xfocus.mode == NotifyNormal &&
            ev->xfocus.detail != NotifyInferior)
            page_close(ctx);
        return 1;
    }
    if (ev->type == KeyPress) {
        KeySym ks = XLookupKeysym(&ev->xkey, 0);
        if (ks == XK_Escape) {
            page_close(ctx);
            return 1;
        }
        if (active_page->on_key)
            active_page->on_key(ctx, &ev->xkey);
        return 1;
    }
    return 0;
}

void page_tick(AshellCtx* ctx, uint64_t now) {
    if (active_page && active_page->on_tick)
        active_page->on_tick(ctx, now);
}

void page_render(AshellCtx* ctx) {
    ctx->dirty_page = 0;
    if (!active_page || page_win == None)
        return;

    cairo_t* cr = page_surf.cr;
    PangoLayout* lo = page_surf.layout;
    const as_theme* t = &ctx->theme;
    int w = page_surf.w;
    int h = page_surf.h;

    /* Unified 0-Alpha frame: 1px border_strong + bg_bar header, no accent strip */
    as_fill_round_rect(cr, 0, 0, w, h, 0, t->bg_elevated, t->border_strong, 1.0);

    as_cairo_set_rgb(cr, t->bg_bar);
    cairo_rectangle(cr, 1, 1, w - 2, PAGE_HDR_H - 1);
    cairo_fill(cr);
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 1, PAGE_HDR_H - 0.5);
    cairo_line_to(cr, w - 1, PAGE_HDR_H - 0.5);
    cairo_stroke(cr);

    int th = 0;
    int title_max_w = active_page->on_render_header ? (w - 120) : (w - 20);
    as_measure_text(lo, t->font_ui, t->font_sm, 1, "A", NULL, &th);
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                 10, 1 + (PAGE_HDR_H - 1 - th) * 0.5, title_max_w,
                 active_page->title ? active_page->title : active_page->id, NULL, NULL);

    if (active_page->on_render_header)
        active_page->on_render_header(ctx, cr, lo, w, PAGE_HDR_H);

    if (active_page->on_render) {
        cairo_save(cr);
        cairo_rectangle(cr, 1, PAGE_HDR_H, w - 2, h - PAGE_HDR_H - 1);
        cairo_clip(cr);
        active_page->on_render(ctx, cr, lo, 0, PAGE_HDR_H, w, h - PAGE_HDR_H);
        cairo_restore(cr);
    }

    as_surface_present(&page_surf);
}

void page_destroy(AshellCtx* ctx) {
    if (active_page)
        page_close(ctx);
    as_surface_destroy(&page_surf);
    if (page_win != None) {
        XDestroyWindow(ctx->dpy, page_win);
        page_win = None;
    }
}
