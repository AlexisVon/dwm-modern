/* dwm-shell/switcher.c - Centered 0-Alpha Alt+Tab tag switcher HUD.
 * Rendered from core-driven events; keyboard is owned by dwm-core during switching. */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/util.h"
#include "ui/surface.h"

#include <stdio.h>
#include <string.h>

#define SW_PAD 10
#define SW_ROW_H 32
#define SW_LEFT_W 72
#define SW_WIDTH 560

static Window sw_win = None;
static as_surface sw_surf;
static int sw_open = 0;
static int sw_target = -1;
static int sw_empty_idx = -1;
static int sw_order[AS_MAX_TAGS + 1];
static int sw_norder = 0;
static ShellWmState sw_state;

void switcher_init(AshellCtx* ctx) {
    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = ctx->theme.bg_elevated.pixel;
    swa.event_mask = ExposureMask;
    sw_win = XCreateWindow(ctx->dpy, ctx->root, 0, 0, SW_WIDTH, 160, 0,
                           CopyFromParent, InputOutput, CopyFromParent,
                           CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    as_surface_init(&sw_surf, ctx->dpy, ctx->screen, sw_win, SW_WIDTH, 160);
}

void switcher_close(AshellCtx* ctx) {
    if (!sw_open || sw_win == None)
        return;
    sw_open = 0;
    ctx->dirty_switcher = 0;
    XUnmapWindow(ctx->dpy, sw_win);
    XFlush(ctx->dpy);
}

void switcher_show(AshellCtx* ctx, int target, int empty_idx, const int* order, int norder) {
    if (ctx->locked || sw_win == None || norder <= 0)
        return;
    page_close(ctx);
    menu_close(ctx);
    if (norder > AS_MAX_TAGS + 1)
        norder = AS_MAX_TAGS + 1;
    shell_wm_snapshot(ctx, &sw_state);
    sw_norder = 0;
    for (int i = 0; i < norder; i++) {
        if (order[i] >= 0 && order[i] < AS_MAX_TAGS)
            sw_order[sw_norder++] = order[i];
    }
    if (sw_norder <= 0)
        return;
    sw_target = target;
    sw_empty_idx = empty_idx;

    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    int mx = sw_state.mon_w > 0 ? sw_state.mon_x : mr.x;
    int my = sw_state.mon_h > 0 ? sw_state.mon_y : mr.y;
    int mw = sw_state.mon_w > 0 ? sw_state.mon_w : mr.w;
    int mh = sw_state.mon_h > 0 ? sw_state.mon_h : mr.h;
    int w = SW_WIDTH;
    if (w > mw - 20) w = mw - 20;
    if (w < 200) w = 200;
    int h = sw_norder * SW_ROW_H + 2 * SW_PAD;
    int max_h = mh - 40;
    if (max_h < SW_ROW_H + 2 * SW_PAD) max_h = mh - 20;
    if (h > max_h) h = max_h;
    if (h < SW_ROW_H + 2 * SW_PAD) h = SW_ROW_H + 2 * SW_PAD;
    int x = mx + (mw - w) / 2;
    int y = my + (mh - h) / 2;
    if (x < mx) x = mx;
    if (y < my) y = my;

    XMoveResizeWindow(ctx->dpy, sw_win, x, y, (unsigned int) w, (unsigned int) h);
    as_surface_resize(&sw_surf, w, h);
    sw_open = 1;
    XMapRaised(ctx->dpy, sw_win);
    ctx->dirty_switcher = 1;
}

void switcher_set_target(AshellCtx* ctx, int target) {
    if (!sw_open)
        return;
    sw_target = target;
    ctx->dirty_switcher = 1;
}

void switcher_handle_event(AshellCtx* ctx, XEvent* ev) {
    if (!sw_open)
        return;
    if (ev->type == Expose && ev->xexpose.window == sw_win && ev->xexpose.count == 0)
        ctx->dirty_switcher = 1;
}

static void
build_window_summary(int tag, char* right, size_t cap) {
    if (tag == sw_empty_idx) {
        snprintf(right, cap, "Desktop · tag %d", tag + 1);
        return;
    }
    size_t off = 0;
    right[0] = '\0';
    int shown = 0;
    int total = 0;
    for (int k = 0; k < sw_state.nwins; k++) {
        if (!(sw_state.wins[k].tag_mask & (1U << tag)))
            continue;
        total++;
        if (shown >= 3)
            continue;
        ShellWinState* w = &sw_state.wins[k];
        const char* label = w->title[0] ? w->title : (w->cls[0] ? w->cls : "untitled");
        int n = snprintf(right + off, cap - off, "%s%.60s", shown ? "  ·  " : "", label);
        if (n < 0 || (size_t) n >= cap - off) {
            right[off] = '\0';
            break;
        }
        off += (size_t) n;
        shown++;
    }
    if (total > shown && off < cap - 1)
        snprintf(right + off, cap - off, "  +%d", total - shown);
}

void switcher_render(AshellCtx* ctx) {
    ctx->dirty_switcher = 0;
    if (!sw_open || sw_win == None)
        return;

    cairo_t* cr = sw_surf.cr;
    PangoLayout* lo = sw_surf.layout;
    const as_theme* t = &ctx->theme;
    int w = sw_surf.w;
    int h = sw_surf.h;

    as_fill_panel(cr, 0, 0, w, h, t->bg_elevated, t->border_strong, 1.0, t->surface_style);

    int th = 0;
    as_measure_text(lo, t->font_mono, t->font_sm, 1, "A", NULL, &th);
    for (int i = 0; i < sw_norder; i++) {
        int ry = SW_PAD + i * SW_ROW_H;
        if (ry + SW_ROW_H - 2 > h - SW_PAD)
            break;
        int tag = sw_order[i];
        int is_target = (tag == sw_target);
        int is_empty = (tag == sw_empty_idx);
        if (is_target) {
            as_fill_inner_shape(cr, 6, ry, w - 12, SW_ROW_H - 2, t->inner_radius, t->inner_shape,
                                t->accent_soft, t->accent, 1.0);
            as_draw_led_accent(cr, 6.0, (double) ry, 4.0, SW_ROW_H - 2.0,
                               t->accent, t->accent_soft, 1);
        }
        double ty = ry + (SW_ROW_H - 2 - th) * 0.5;

        char num[16];
        const char* left;
        if (is_empty) {
            left = "Empty";
        } else {
            snprintf(num, sizeof(num), "%d", tag + 1);
            left = num;
        }
        as_rgb lcol = is_target ? t->fg_primary : (is_empty ? t->fg_muted : t->fg_secondary);
        as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, lcol,
                     16, ty, SW_LEFT_W - 12, left, NULL, NULL);

        char right[384];
        build_window_summary(tag, right, sizeof(right));
        as_rgb rcol = is_target ? t->fg_primary : (is_empty ? t->fg_muted : t->fg_secondary);
        as_draw_text(cr, lo, t->font_ui, t->font_sm, is_target, rcol,
                     16 + SW_LEFT_W, ty, w - (16 + SW_LEFT_W) - 14, right, NULL, NULL);
    }
    as_surface_present(&sw_surf);
}

void switcher_destroy(AshellCtx* ctx) {
    switcher_close(ctx);
    as_surface_destroy(&sw_surf);
    if (sw_win != None) {
        XDestroyWindow(ctx->dpy, sw_win);
        sw_win = None;
    }
}
