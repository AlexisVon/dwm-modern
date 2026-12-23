#ifndef ASUCKLESS_UI_WIDGET_H
#define ASUCKLESS_UI_WIDGET_H

#include "ui/surface.h"

void as_draw_text_anchored(cairo_t* cr, PangoLayout* lo, const char* font_family,
                           double size_px, int bold, as_rgb col, double x, double y,
                           const char* anchor, const char* text);
void as_draw_progress_box(cairo_t* cr, const as_theme* t, int x, int y, int w, int h,
                          double pct, as_rgb fill_col);
void as_draw_scrollbar(cairo_t* cr, const as_theme* t, int x, int y,
                       int view_h, int content_h, int scroll_y);

typedef struct {
    const char* label;
    const char* value;
    as_rgb val_col;
} as_stat_card;

void as_draw_stat_cards(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                        int x, int y, int w, int h,
                        const as_stat_card* cards, int n);

typedef struct {
    double val;
    const char* val_text;
    const char* label;
    as_rgb col;
    int is_err;
} as_bar_item;

void as_draw_bar_chart(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                       int x, int y, int w, int chart_h,
                       double max_v, int show_val,
                       const as_bar_item* items, int n);

typedef struct {
    const char* label;
    double val;
    const char* val_text;
    as_rgb col;
} as_hbar_item;

void as_draw_hbar_list(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                       int x, int y, int w, int row_h,
                       double max_v, const as_hbar_item* items, int n);

typedef struct {
    const char* key;
    const char* value;
    as_rgb val_col;
} as_kv_item;

void as_draw_kv_list(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                     int x, int y, int w, int line_h,
                     const as_kv_item* items, int n);

#endif
