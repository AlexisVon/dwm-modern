/* dwm-shell/wallpaper.c - Native Root Window Pixmap wallpaper manager.
 * Default: solid #000000. Supports solid, PNG image, dir_random, and builtin_svg (Cairo vector). */
#include "shell/shell.h"
#include "common/util.h"
#include "ui/surface.h"

#include <cairo/cairo-xlib.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <X11/Xatom.h>

static Pixmap root_pix = None;
static uint64_t last_rotate_ms = 0;
static char last_picked_png[512] = "";

static void
draw_builtin_geometry(cairo_t* cr, int w, int h, const as_theme* t) {
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    as_rgb glow1 = as_rgb_mix(t->bg_canvas, t->accent, 0.16);
    cairo_pattern_t* p1 = cairo_pattern_create_radial(w * 0.22, h * 0.26, 0.0,
                                                      w * 0.22, h * 0.26, span * 0.55);
    cairo_pattern_add_color_stop_rgba(p1, 0.0, glow1.r, glow1.g, glow1.b, 1.0);
    cairo_pattern_add_color_stop_rgba(p1, 1.0, t->bg_canvas.r, t->bg_canvas.g, t->bg_canvas.b, 0.0);
    cairo_set_source(cr, p1);
    cairo_paint(cr);
    cairo_pattern_destroy(p1);

    as_rgb glow2 = as_rgb_mix(t->bg_canvas, t->brand, 0.13);
    cairo_pattern_t* p2 = cairo_pattern_create_radial(w * 0.78, h * 0.76, 0.0,
                                                      w * 0.78, h * 0.76, span * 0.50);
    cairo_pattern_add_color_stop_rgba(p2, 0.0, glow2.r, glow2.g, glow2.b, 1.0);
    cairo_pattern_add_color_stop_rgba(p2, 1.0, t->bg_canvas.r, t->bg_canvas.g, t->bg_canvas.b, 0.0);
    cairo_set_source(cr, p2);
    cairo_paint(cr);
    cairo_pattern_destroy(p2);

    as_rgb dot_col = as_rgb_mix(t->bg_canvas, t->border_subtle, 0.55);
    as_cairo_set_rgb(cr, dot_col);
    for (int y = 48; y < h; y += 48) {
        for (int x = 48; x < w; x += 48) {
            cairo_rectangle(cr, x, y, 1.0, 1.0);
        }
    }
    cairo_fill(cr);

    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    for (int y = 192; y < h; y += 192) {
        for (int x = 192; x < w; x += 192) {
            cairo_move_to(cr, x - 3.0, y + 0.5);
            cairo_line_to(cr, x + 4.0, y + 0.5);
            cairo_move_to(cr, x + 0.5, y - 3.0);
            cairo_line_to(cr, x + 0.5, y + 4.0);
        }
    }
    cairo_stroke(cr);

    double sz = (double) (w < h ? w : h) * 0.16;
    double cx = w * 0.5;
    double cy = h * 0.5;
    double fr = sz * 0.92;
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, cx, cy - fr);
    cairo_line_to(cr, cx + fr, cy);
    cairo_line_to(cr, cx, cy + fr);
    cairo_line_to(cr, cx - fr, cy);
    cairo_close_path(cr);
    cairo_stroke(cr);

    as_draw_brand_icon(cr, cx - sz * 0.5, cy - sz * 0.5, sz, t->fg_secondary, t->brand);
}

static int
draw_png_file(cairo_t* cr, int w, int h, const char* path, const char* fit, as_rgb bg) {
    cairo_surface_t* img = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(img);
        return -1;
    }
    int iw = cairo_image_surface_get_width(img);
    int ih = cairo_image_surface_get_height(img);
    if (iw <= 0 || ih <= 0) {
        cairo_surface_destroy(img);
        return -1;
    }

    as_cairo_set_rgb(cr, bg);
    cairo_paint(cr);

    cairo_save(cr);
    if (strcmp(fit, "tile") == 0) {
        cairo_pattern_t* pat = cairo_pattern_create_for_surface(img);
        cairo_pattern_set_extend(pat, CAIRO_EXTEND_REPEAT);
        cairo_set_source(cr, pat);
        cairo_paint(cr);
        cairo_pattern_destroy(pat);
    } else if (strcmp(fit, "center") == 0) {
        cairo_set_source_surface(cr, img, (w - iw) * 0.5, (h - ih) * 0.5);
        cairo_paint(cr);
    } else {
        double sx = (double) w / (double) iw;
        double sy = (double) h / (double) ih;
        double sc = (strcmp(fit, "fit") == 0) ? (sx < sy ? sx : sy) : (sx > sy ? sx : sy);
        double dx = (w - iw * sc) * 0.5;
        double dy = (h - ih * sc) * 0.5;
        cairo_translate(cr, dx, dy);
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_paint(cr);
    }
    cairo_restore(cr);
    cairo_surface_destroy(img);
    return 0;
}

static void
expand_path(const char* in, char* out, size_t cap) {
    if (!in || !in[0]) {
        out[0] = '\0';
        return;
    }
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char* home = getenv("HOME");
        if (home && home[0]) {
            snprintf(out, cap, "%s%s", home, in + 1);
            return;
        }
    }
    snprintf(out, cap, "%s", in);
}

static int
pick_random_png(const char* dir_path, char* out, size_t cap) {
    DIR* d = opendir(dir_path);
    if (!d)
        return -1;

    char** files = NULL;
    size_t count = 0, fcap = 0;
    struct dirent* ent;
    while ((ent = readdir(d))) {
        size_t l = strlen(ent->d_name);
        if (l < 5 || strcmp(ent->d_name + l - 4, ".png") != 0)
            continue;
        if (count == fcap) {
            fcap = fcap ? fcap * 2 : 16;
            files = as_xrealloc(files, fcap * sizeof(char*));
        }
        files[count++] = as_xstrdup(ent->d_name);
    }
    closedir(d);

    int rc = -1;
    if (count > 0) {
        size_t idx = (size_t) (rand() % (int) count);
        if (count > 1) {
            char cand[512];
            snprintf(cand, sizeof(cand), "%s/%s", dir_path, files[idx]);
            if (strcmp(cand, last_picked_png) == 0)
                idx = (idx + 1) % count;
        }
        snprintf(out, cap, "%s/%s", dir_path, files[idx]);
        snprintf(last_picked_png, sizeof(last_picked_png), "%s", out);
        rc = 0;
    }
    for (size_t i = 0; i < count; i++)
        free(files[i]);
    free(files);
    return rc;
}

void wallpaper_init(AshellCtx* ctx) {
    srand((unsigned int) (time(NULL) ^ getpid()));
    wallpaper_apply(ctx);
}

void wallpaper_apply(AshellCtx* ctx) {
    Pixmap new_pix = XCreatePixmap(ctx->dpy, ctx->root,
                                   (unsigned int) ctx->sw, (unsigned int) ctx->sh,
                                   (unsigned int) DefaultDepth(ctx->dpy, ctx->screen));
    cairo_surface_t* cs = cairo_xlib_surface_create(ctx->dpy, new_pix,
                                                    DefaultVisual(ctx->dpy, ctx->screen), ctx->sw, ctx->sh);
    cairo_t* cr = cairo_create(cs);

    const char* mode = as_cfg_get(&ctx->cfg, "wallpaper.mode", "solid");
    const char* col_hex = as_cfg_get(&ctx->cfg, "wallpaper.color", "#1D2021");
    const char* raw_path = as_cfg_get(&ctx->cfg, "wallpaper.path", "");
    const char* fit = as_cfg_get(&ctx->cfg, "wallpaper.fit", "fill");
    char path[512];
    expand_path(raw_path, path, sizeof(path));
    as_rgb solid = as_rgb_from_hex(col_hex, ctx->theme.bg_canvas);

    if (strcmp(mode, "builtin_svg") == 0) {
        draw_builtin_geometry(cr, ctx->sw, ctx->sh, &ctx->theme);
    } else if (strcmp(mode, "image") == 0 && path[0] != '\0') {
        if (draw_png_file(cr, ctx->sw, ctx->sh, path, fit, solid) != 0) {
            as_cairo_set_rgb(cr, solid);
            cairo_paint(cr);
        }
    } else if (strcmp(mode, "dir_random") == 0 && path[0] != '\0') {
        char picked[512];
        if (pick_random_png(path, picked, sizeof(picked)) == 0) {
            if (draw_png_file(cr, ctx->sw, ctx->sh, picked, fit, solid) != 0) {
                as_cairo_set_rgb(cr, solid);
                cairo_paint(cr);
            }
        } else {
            as_cairo_set_rgb(cr, solid);
            cairo_paint(cr);
        }
    } else {
        as_cairo_set_rgb(cr, solid);
        cairo_paint(cr);
    }

    cairo_surface_flush(cs);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    Atom a_rootpmap = XInternAtom(ctx->dpy, "_XROOTPMAP_ID", False);
    Atom a_esetroot = XInternAtom(ctx->dpy, "ESETROOT_PMAP_ID", False);
    XChangeProperty(ctx->dpy, ctx->root, a_rootpmap, XA_PIXMAP, 32, PropModeReplace,
                    (unsigned char*) &new_pix, 1);
    XChangeProperty(ctx->dpy, ctx->root, a_esetroot, XA_PIXMAP, 32, PropModeReplace,
                    (unsigned char*) &new_pix, 1);
    XSetWindowBackgroundPixmap(ctx->dpy, ctx->root, new_pix);
    XClearWindow(ctx->dpy, ctx->root);
    XFlush(ctx->dpy);
    if (root_pix != None)
        XFreePixmap(ctx->dpy, root_pix);
    root_pix = new_pix;
    last_rotate_ms = as_now_ms();
}

void wallpaper_tick(AshellCtx* ctx, uint64_t now) {
    int interval = as_cfg_get_int(&ctx->cfg, "wallpaper.interval_sec", 0);
    if (interval <= 0)
        return;
    const char* mode = as_cfg_get(&ctx->cfg, "wallpaper.mode", "solid");
    if (strcmp(mode, "dir_random") != 0)
        return;
    if (now - last_rotate_ms >= (uint64_t) interval * 1000ULL)
        wallpaper_apply(ctx);
}

void wallpaper_destroy(AshellCtx* ctx) {
    if (root_pix != None) {
        XFreePixmap(ctx->dpy, root_pix);
        root_pix = None;
    }
}
