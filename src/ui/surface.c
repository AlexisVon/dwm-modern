#include "ui/surface.h"

#include <cairo/cairo-xlib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#    define M_PI 3.14159265358979323846
#endif

static int
surface_alloc_backing(as_surface* s, int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;

    s->pix = XCreatePixmap(s->dpy, s->win, (unsigned int) w, (unsigned int) h,
                           (unsigned int) DefaultDepth(s->dpy, s->screen));
    if (!s->pix)
        return -1;

    s->csurf = cairo_xlib_surface_create(s->dpy, s->pix,
                                         DefaultVisual(s->dpy, s->screen), w, h);
    s->cr = cairo_create(s->csurf);
    s->layout = pango_cairo_create_layout(s->cr);
    s->w = w;
    s->h = h;
    return 0;
}

static void
surface_free_backing(as_surface* s) {
    if (s->layout) {
        g_object_unref(s->layout);
        s->layout = NULL;
    }
    if (s->cr) {
        cairo_destroy(s->cr);
        s->cr = NULL;
    }
    if (s->csurf) {
        cairo_surface_destroy(s->csurf);
        s->csurf = NULL;
    }
    if (s->pix) {
        XFreePixmap(s->dpy, s->pix);
        s->pix = None;
    }
}

int as_surface_init(as_surface* s, Display* dpy, int screen, Window win, int w, int h) {
    memset(s, 0, sizeof(*s));
    s->dpy = dpy;
    s->screen = screen;
    s->win = win;
    s->gc = XCreateGC(dpy, win, 0, NULL);
    return surface_alloc_backing(s, w, h);
}

int as_surface_resize(as_surface* s, int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (s->w == w && s->h == h && s->pix != None)
        return 0;
    surface_free_backing(s);
    return surface_alloc_backing(s, w, h);
}

void as_surface_present(as_surface* s) {
    if (!s->dpy || s->pix == None || s->win == None)
        return;
    cairo_surface_flush(s->csurf);
    XCopyArea(s->dpy, s->pix, s->win, s->gc, 0, 0,
              (unsigned int) s->w, (unsigned int) s->h, 0, 0);
}

void as_surface_destroy(as_surface* s) {
    surface_free_backing(s);
    if (s->gc && s->dpy) {
        XFreeGC(s->dpy, s->gc);
        s->gc = NULL;
    }
}

void as_cairo_set_rgb(cairo_t* cr, as_rgb c) {
    cairo_set_source_rgb(cr, c.r, c.g, c.b);
}

void as_draw_round_rect(cairo_t* cr, double x, double y, double w, double h, double r) {
    (void) r;
    cairo_rectangle(cr, x, y, w, h);
}

void as_fill_round_rect(cairo_t* cr, double x, double y, double w, double h, double r,
                        as_rgb fill, as_rgb stroke, double stroke_w) {
    as_draw_round_rect(cr, x, y, w, h, r);
    as_cairo_set_rgb(cr, fill);
    cairo_fill(cr);

    if (stroke_w > 0.0) {
        double half = stroke_w * 0.5;
        as_draw_round_rect(cr, x + half, y + half, w - stroke_w, h - stroke_w,
                           r > half ? r - half : 0.0);
        as_cairo_set_rgb(cr, stroke);
        cairo_set_line_width(cr, stroke_w);
        cairo_stroke(cr);
    }
}

static PangoFontDescription*
make_font_desc(const char* family, double size_px, int bold) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%s %s%.1fpx",
             family ? family : "sans-serif", bold ? "Bold " : "", size_px);
    return pango_font_description_from_string(buf);
}

void as_draw_text(cairo_t* cr, PangoLayout* layout, const char* font_family, double size_px,
                  int bold, as_rgb col, double x, double y, double max_w,
                  const char* text, int* out_w, int* out_h) {
    PangoFontDescription* desc = make_font_desc(font_family, size_px, bold);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text ? text : "", -1);
    if (max_w > 0.0) {
        pango_layout_set_width(layout, (int) (max_w * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    } else {
        pango_layout_set_width(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    }

    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    if (out_w) *out_w = pw;
    if (out_h) *out_h = ph;

    as_cairo_set_rgb(cr, col);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    pango_font_description_free(desc);
}

void as_draw_text_tail(cairo_t* cr, PangoLayout* layout, const char* font_family, double size_px,
                       int bold, as_rgb col, double x, double y, double max_w,
                       const char* text, int* out_w, int* out_h) {
    const char* s = text ? text : "";
    if (max_w > 0.0) {
        int w = 0;
        as_measure_text(layout, font_family, size_px, bold, s, &w, NULL);
        while (w > (int) max_w && *s) {
            s++;
            while (*s && ((unsigned char) *s & 0xC0) == 0x80)
                s++;
            as_measure_text(layout, font_family, size_px, bold, s, &w, NULL);
        }
    }
    as_draw_text(cr, layout, font_family, size_px, bold, col, x, y, max_w, s, out_w, out_h);
}

static guint16
rgb_channel_to_16(double v) {
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    return (guint16) (v * 65535.0 + 0.5);
}

void as_draw_text_spans(cairo_t* cr, PangoLayout* layout, const char* font_family, double size_px,
                        int bold, as_rgb col, as_rgb hl_col, int hl_bold,
                        double x, double y, double max_w, const char* text,
                        const as_span* spans, int nspans, int* out_w, int* out_h) {
    PangoFontDescription* desc = make_font_desc(font_family, size_px, bold);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text ? text : "", -1);
    if (max_w > 0.0) {
        pango_layout_set_width(layout, (int) (max_w * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    } else {
        pango_layout_set_width(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    }

    if (text && spans && nspans > 0) {
        int len = (int) strlen(text);
        PangoAttrList* attrs = pango_attr_list_new();
        for (int i = 0; i < nspans; i++) {
            int a = spans[i].start;
            int b = spans[i].end;
            if (a < 0) a = 0;
            if (b > len) b = len;
            if (a >= b)
                continue;
            PangoAttribute* fg = pango_attr_foreground_new(rgb_channel_to_16(hl_col.r),
                                                           rgb_channel_to_16(hl_col.g),
                                                           rgb_channel_to_16(hl_col.b));
            fg->start_index = (guint) a;
            fg->end_index = (guint) b;
            pango_attr_list_insert(attrs, fg);
            if (hl_bold) {
                PangoAttribute* wt = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
                wt->start_index = (guint) a;
                wt->end_index = (guint) b;
                pango_attr_list_insert(attrs, wt);
            }
        }
        pango_layout_set_attributes(layout, attrs);
        pango_attr_list_unref(attrs);
    }

    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    if (out_w) *out_w = pw;
    if (out_h) *out_h = ph;

    as_cairo_set_rgb(cr, col);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    pango_layout_set_attributes(layout, NULL);
    pango_font_description_free(desc);
}

void as_measure_text(PangoLayout* layout, const char* font_family, double size_px,
                     int bold, const char* text, int* out_w, int* out_h) {
    PangoFontDescription* desc = make_font_desc(font_family, size_px, bold);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_text(layout, text ? text : "", -1);
    pango_layout_get_pixel_size(layout, out_w, out_h);
    pango_font_description_free(desc);
}

void as_draw_brand_icon(cairo_t* cr, double x, double y, double size,
                        as_rgb primary, as_rgb brand) {
    double cx = x + size * 0.5;
    double cy = y + size * 0.5;
    double r = size * 0.42;
    double lw = size * 0.11;

    cairo_save(cr);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, lw);

    /* Outer deconstructed rhombus frame (top-left & bottom-right chevrons) */
    as_cairo_set_rgb(cr, primary);
    cairo_move_to(cr, cx, cy - r);
    cairo_line_to(cr, cx - r, cy);
    cairo_line_to(cr, cx - r * 0.25, cy + r * 0.75);
    cairo_stroke(cr);

    cairo_move_to(cr, cx + r * 0.25, cy - r * 0.75);
    cairo_line_to(cr, cx + r, cy);
    cairo_line_to(cr, cx, cy + r);
    cairo_stroke(cr);

    /* Inner tiling split accent line */
    as_cairo_set_rgb(cr, brand);
    cairo_move_to(cr, cx - r * 0.35, cy + r * 0.1);
    cairo_line_to(cr, cx + r * 0.35, cy - r * 0.1);
    cairo_stroke(cr);
    cairo_restore(cr);
}

void as_draw_icon(cairo_t* cr, as_icon_kind kind, double x, double y, double size, as_rgb col) {
    double s = size;
    double cx = floor(x + s * 0.5) + 0.5;
    double cy = floor(y + s * 0.5) + 0.5;
    double lw = (s >= 14.0) ? 1.3 : 1.0;

    cairo_save(cr);
    cairo_new_path(cr);
    as_cairo_set_rgb(cr, col);
    cairo_set_line_width(cr, lw);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);

    switch (kind) {
    case AS_ICON_CLIP: {
        double bx = floor(x + s * 0.22) + 0.5;
        double by = floor(y + s * 0.22) + 0.5;
        double bw = floor(s * 0.56);
        double bh = floor(s * 0.68);
        cairo_rectangle(cr, bx, by, bw, bh);
        cairo_stroke(cr);
        double cw = floor(s * 0.28);
        cairo_rectangle(cr, floor(x + (s - cw) * 0.5) + 0.5, floor(y + s * 0.12) + 0.5, cw, floor(s * 0.16));
        cairo_fill(cr);
        cairo_move_to(cr, bx + 2.0, by + bh * 0.45);
        cairo_line_to(cr, bx + bw - 2.0, by + bh * 0.45);
        cairo_move_to(cr, bx + 2.0, by + bh * 0.72);
        cairo_line_to(cr, bx + bw - 3.0, by + bh * 0.72);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_SHOT: {
        double l = floor(x + s * 0.15) + 0.5;
        double t = floor(y + s * 0.15) + 0.5;
        double r = floor(x + s * 0.85) + 0.5;
        double b = floor(y + s * 0.85) + 0.5;
        double k = floor(s * 0.22);
        /* 4 corner brackets */
        cairo_move_to(cr, l, t + k);
        cairo_line_to(cr, l, t);
        cairo_line_to(cr, l + k, t);
        cairo_move_to(cr, r - k, t);
        cairo_line_to(cr, r, t);
        cairo_line_to(cr, r, t + k);
        cairo_move_to(cr, l, b - k);
        cairo_line_to(cr, l, b);
        cairo_line_to(cr, l + k, b);
        cairo_move_to(cr, r - k, b);
        cairo_line_to(cr, r, b);
        cairo_line_to(cr, r, b - k);
        cairo_stroke(cr);
        /* center crosshair */
        cairo_move_to(cr, cx - 2.0, cy);
        cairo_line_to(cr, cx + 2.0, cy);
        cairo_move_to(cr, cx, cy - 2.0);
        cairo_line_to(cr, cx, cy + 2.0);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_NOTIFY: {
        double top = y + s * 0.16;
        double bot = y + s * 0.74;
        double w = s * 0.30;
        cairo_move_to(cr, cx - w, bot);
        cairo_line_to(cr, cx - w * 0.78, top + s * 0.14);
        cairo_arc(cr, cx, top + s * 0.18, w * 0.78, M_PI, 0.0);
        cairo_line_to(cr, cx + w, bot);
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - w * 1.15, bot);
        cairo_line_to(cr, cx + w * 1.15, bot);
        cairo_stroke(cr);
        cairo_arc(cr, cx, bot + s * 0.11, s * 0.07, 0.0, 2.0 * M_PI);
        cairo_fill(cr);
        break;
    }
    case AS_ICON_LOCK: {
        /* Crisp proportional padlock: U-shaped shackle with vertical legs + solid body */
        double bw = floor(s * 0.62);
        double bh = floor(s * 0.44);
        double bx = floor(x + (s - bw) * 0.5) + 0.5;
        double by = floor(y + s * 0.46) + 0.5;
        cairo_rectangle(cr, bx, by, bw, bh);
        cairo_stroke(cr);

        double sr = s * 0.20;
        double leg_top = y + s * 0.16 + sr;
        cairo_new_sub_path(cr);
        cairo_move_to(cr, cx - sr, by);
        cairo_line_to(cr, cx - sr, leg_top);
        cairo_arc(cr, cx, leg_top, sr, M_PI, 0.0);
        cairo_line_to(cr, cx + sr, by);
        cairo_stroke(cr);

        cairo_rectangle(cr, floor(cx - 0.5), floor(by + bh * 0.30), 2.0, floor(bh * 0.40));
        cairo_fill(cr);
        break;
    }
    case AS_ICON_SETTINGS: {
        double rad = s * 0.27;
        cairo_arc(cr, cx, cy, rad, 0.0, 2.0 * M_PI);
        cairo_stroke(cr);
        for (int i = 0; i < 8; i++) {
            double a = i * (M_PI / 4.0);
            cairo_move_to(cr, cx + cos(a) * rad, cy + sin(a) * rad);
            cairo_line_to(cr, cx + cos(a) * (s * 0.42), cy + sin(a) * (s * 0.42));
        }
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_POWER: {
        cairo_arc(cr, cx, cy + s * 0.04, s * 0.30, -M_PI * 0.28, M_PI * 1.28);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, y + s * 0.12);
        cairo_line_to(cr, cx, cy);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_SEARCH: {
        double r = s * 0.24;
        double gx = x + s * 0.42;
        double gy = y + s * 0.42;
        cairo_arc(cr, gx, gy, r, 0.0, 2.0 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, gx + r * 0.72, gy + r * 0.72);
        cairo_line_to(cr, x + s * 0.84, y + s * 0.84);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_TERMINAL: {
        double l = floor(x + s * 0.14) + 0.5;
        double t = floor(y + s * 0.18) + 0.5;
        cairo_rectangle(cr, l, t, floor(s * 0.72), floor(s * 0.64));
        cairo_stroke(cr);
        cairo_move_to(cr, l + s * 0.14, t + s * 0.20);
        cairo_line_to(cr, l + s * 0.30, t + s * 0.33);
        cairo_line_to(cr, l + s * 0.14, t + s * 0.46);
        cairo_move_to(cr, l + s * 0.36, t + s * 0.46);
        cairo_line_to(cr, l + s * 0.56, t + s * 0.46);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_FOLDER: {
        double l = floor(x + s * 0.14) + 0.5;
        double t = floor(y + s * 0.24) + 0.5;
        double r = floor(x + s * 0.86) + 0.5;
        double b = floor(y + s * 0.80) + 0.5;
        cairo_move_to(cr, l, t);
        cairo_line_to(cr, l + s * 0.26, t);
        cairo_line_to(cr, l + s * 0.34, t + s * 0.10);
        cairo_line_to(cr, r, t + s * 0.10);
        cairo_line_to(cr, r, b);
        cairo_line_to(cr, l, b);
        cairo_close_path(cr);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_CLOSE: {
        double d = s * 0.26;
        cairo_move_to(cr, cx - d, cy - d);
        cairo_line_to(cr, cx + d, cy + d);
        cairo_move_to(cr, cx + d, cy - d);
        cairo_line_to(cr, cx - d, cy + d);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_HIDE: {
        double d = s * 0.28;
        cairo_move_to(cr, cx - d, cy + s * 0.15);
        cairo_line_to(cr, cx + d, cy + s * 0.15);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_LEFT: {
        double d = s * 0.22;
        cairo_move_to(cr, cx + d * 0.5, cy - d);
        cairo_line_to(cr, cx - d * 0.6, cy);
        cairo_line_to(cr, cx + d * 0.5, cy + d);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_RIGHT: {
        double d = s * 0.22;
        cairo_move_to(cr, cx - d * 0.5, cy - d);
        cairo_line_to(cr, cx + d * 0.6, cy);
        cairo_line_to(cr, cx - d * 0.5, cy + d);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_UP: {
        double d = s * 0.26;
        cairo_move_to(cr, cx, y + s * 0.20);
        cairo_line_to(cr, cx, y + s * 0.82);
        cairo_move_to(cr, cx - d, y + s * 0.44);
        cairo_line_to(cr, cx, y + s * 0.20);
        cairo_line_to(cr, cx + d, y + s * 0.44);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_DOWN: {
        double d = s * 0.26;
        cairo_move_to(cr, cx, y + s * 0.18);
        cairo_line_to(cr, cx, y + s * 0.80);
        cairo_move_to(cr, cx - d, y + s * 0.56);
        cairo_line_to(cr, cx, y + s * 0.80);
        cairo_line_to(cr, cx + d, y + s * 0.56);
        cairo_stroke(cr);
        break;
    }
    case AS_ICON_MONITOR: {
        double l = floor(x + s * 0.12) + 0.5;
        double t = floor(y + s * 0.16) + 0.5;
        double rw = floor(s * 0.76);
        double rh = floor(s * 0.68);
        cairo_rectangle(cr, l, t, rw, rh);
        cairo_stroke(cr);
        /* Activity pulse line inside box */
        double my = t + rh * 0.55;
        cairo_move_to(cr, l + 1.5, my);
        cairo_line_to(cr, l + rw * 0.28, my);
        cairo_line_to(cr, l + rw * 0.44, t + rh * 0.22);
        cairo_line_to(cr, l + rw * 0.60, t + rh * 0.78);
        cairo_line_to(cr, l + rw * 0.74, my);
        cairo_line_to(cr, l + rw - 1.5, my);
        cairo_stroke(cr);
        break;
    }
    }
    cairo_restore(cr);
}
