#ifndef ASUCKLESS_UI_SURFACE_H
#define ASUCKLESS_UI_SURFACE_H

#include "ui/theme.h"

#include <X11/Xlib.h>
#include <cairo/cairo.h>
#include <pango/pangocairo.h>

typedef struct {
    Display* dpy;
    int screen;
    Window win;
    Pixmap pix;
    GC gc;
    cairo_surface_t* csurf;
    cairo_t* cr;
    PangoLayout* layout;
    int w;
    int h;
} as_surface;

int as_surface_init(as_surface* s, Display* dpy, int screen, Window win, int w, int h);
int as_surface_resize(as_surface* s, int w, int h);
void as_surface_present(as_surface* s);
void as_surface_destroy(as_surface* s);

void as_cairo_set_rgb(cairo_t* cr, as_rgb c);
void as_draw_round_rect(cairo_t* cr, double x, double y, double w, double h, double r);
void as_fill_round_rect(cairo_t* cr, double x, double y, double w, double h, double r,
                        as_rgb fill, as_rgb stroke, double stroke_w);
double as_inner_eff_radius(double w, double h, double r, as_inner_shape shape);
void as_draw_inner_shape(cairo_t* cr, double x, double y, double w, double h, double r,
                         as_inner_shape shape);
void as_fill_inner_shape(cairo_t* cr, double x, double y, double w, double h, double r,
                         as_inner_shape shape, as_rgb fill, as_rgb stroke, double stroke_w);
void as_fill_panel(cairo_t* cr, double x, double y, double w, double h,
                   as_rgb base, as_rgb border, double stroke_w, as_surface_style style);
void as_draw_led_accent(cairo_t* cr, double x, double y, double w, double h,
                        as_rgb accent, as_rgb accent_soft, int vertical);
void as_draw_sparkline(cairo_t* cr, double x, double y, double w, double h,
                       const double* samples, int n, double max_val,
                       as_rgb line_col, as_rgb fill_col);
void as_draw_segmented_bar(cairo_t* cr, double x, double y, double w, double h,
                           double pct, double seg_w, double gap,
                           as_rgb fill_col, as_rgb bg_col);
void as_draw_text(cairo_t* cr, PangoLayout* layout, const char* font_family, double size_px,
                  int bold, as_rgb col, double x, double y, double max_w,
                  const char* text, int* out_w, int* out_h);
void as_draw_text_tail(cairo_t* cr, PangoLayout* layout, const char* font_family, double size_px,
                       int bold, as_rgb col, double x, double y, double max_w,
                       const char* text, int* out_w, int* out_h);

typedef struct {
    int start;
    int end;
} as_span;

void as_draw_text_spans(cairo_t* cr, PangoLayout* layout, const char* font_family, double size_px,
                        int bold, as_rgb col, as_rgb hl_col, int hl_bold,
                        double x, double y, double max_w, const char* text,
                        const as_span* spans, int nspans, int* out_w, int* out_h);
void as_measure_text(PangoLayout* layout, const char* font_family, double size_px,
                     int bold, const char* text, int* out_w, int* out_h);
typedef enum {
    AS_ICON_CLIP = 0,
    AS_ICON_SHOT,
    AS_ICON_NOTIFY,
    AS_ICON_LOCK,
    AS_ICON_SETTINGS,
    AS_ICON_POWER,
    AS_ICON_SEARCH,
    AS_ICON_TERMINAL,
    AS_ICON_FOLDER,
    AS_ICON_CLOSE,
    AS_ICON_HIDE,
    AS_ICON_LEFT,
    AS_ICON_RIGHT,
    AS_ICON_UP,
    AS_ICON_DOWN,
    AS_ICON_MONITOR
} as_icon_kind;

/* Pure Cairo vector drawing of the finalized 3c1 deconstructed tiling rhombus icon. */
void as_draw_brand_icon(cairo_t* cr, double x, double y, double size,
                        as_rgb primary, as_rgb brand);
void as_draw_icon(cairo_t* cr, as_icon_kind kind, double x, double y, double size, as_rgb col);

#endif
