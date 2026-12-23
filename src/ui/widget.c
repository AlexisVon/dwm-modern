/* libdwmui/widget.c - Reusable 0-Alpha chart, progress, card, KV, and scrollbar widgets. */
#include "ui/widget.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static void
format_compact_num(double v, char* out, size_t cap) {
    if (!isfinite(v)) {
        snprintf(out, cap, "0");
        return;
    }
    if (fabs(v) < 1e-9)
        v = 0.0;
    if (fabs(v - round(v)) < 1e-6) {
        snprintf(out, cap, "%.0f", round(v));
        return;
    }
    snprintf(out, cap, "%.2f", v);
    size_t n = strlen(out);
    while (n > 0 && out[n - 1] == '0')
        out[--n] = '\0';
    if (n > 0 && out[n - 1] == '.')
        out[--n] = '\0';
}

void as_draw_text_anchored(cairo_t* cr, PangoLayout* lo, const char* font_family,
                           double size_px, int bold, as_rgb col, double x, double y,
                           const char* anchor, const char* text) {
    if (!text || !text[0])
        return;
    int tw = 0, th = 0;
    as_measure_text(lo, font_family, size_px, bold, text, &tw, &th);
    if (anchor && anchor[0]) {
        if (strcmp(anchor, "c") == 0) {
            x -= tw * 0.5;
            y -= th * 0.5;
        } else {
            if (anchor[0] == 'c') y -= th * 0.5;
            else if (anchor[0] == 'b') y -= th;
            if (anchor[1] == 'c') x -= tw * 0.5;
            else if (anchor[1] == 'r') x -= tw;
        }
    }
    as_draw_text(cr, lo, font_family, size_px, bold, col, x, y, 0, text, NULL, NULL);
}

void as_draw_progress_box(cairo_t* cr, const as_theme* t, int x, int y, int w, int h,
                          double pct, as_rgb fill_col) {
    as_fill_inner_shape(cr, x, y, w, h, t->inner_radius * 0.5, t->inner_shape,
                        t->bg_canvas, t->border_subtle, 1.0);
    as_draw_segmented_bar(cr, x + 2, y + 2, w - 4, h - 4, pct, 5.0, 2.0,
                          fill_col, t->bg_surface);
}

void as_draw_scrollbar(cairo_t* cr, const as_theme* t, int x, int y,
                       int view_h, int content_h, int scroll_y) {
    if (content_h <= view_h || view_h <= 16)
        return;
    int max_scroll = content_h - view_h;
    if (scroll_y < 0) scroll_y = 0;
    if (scroll_y > max_scroll) scroll_y = max_scroll;
    int track_h = view_h - 8;
    int thumb_h = (track_h * view_h) / content_h;
    if (thumb_h < 20)
        thumb_h = 20;
    if (thumb_h > track_h)
        thumb_h = track_h;
    int thumb_y = y + 4 + (int) (((double) scroll_y / (double) max_scroll) * (track_h - thumb_h));
    as_cairo_set_rgb(cr, t->accent);
    cairo_rectangle(cr, x, thumb_y, 2, thumb_h);
    cairo_fill(cr);
}

void as_draw_stat_cards(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                        int x, int y, int w, int h,
                        const as_stat_card* cards, int n) {
    if (n <= 0 || !cards)
        return;
    int gap = 6;
    int card_w = (w - gap * (n - 1)) / n;
    if (card_w < 40)
        card_w = 40;
    for (int i = 0; i < n; i++) {
        const as_stat_card* c = &cards[i];
        int cx = x + i * (card_w + gap);
        as_fill_inner_shape(cr, cx, y, card_w, h, t->inner_radius * 0.5,
                            t->inner_shape, t->bg_canvas, t->border_subtle, 1.0);
        if (c->label && c->label[0])
            as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_muted,
                         cx + 8, y + 5, card_w - 16, c->label, NULL, NULL);
        if (c->value && c->value[0])
            as_draw_text(cr, lo, t->font_mono, t->font_md, 1, c->val_col,
                         cx + 8, y + 19, card_w - 16, c->value, NULL, NULL);
    }
}

void as_draw_bar_chart(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                       int x, int y, int w, int chart_h,
                       double max_v, int show_val,
                       const as_bar_item* items, int n) {
    int base_y = y + chart_h;
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, x, base_y + 0.5);
    cairo_line_to(cr, x + w, base_y + 0.5);
    cairo_stroke(cr);

    if (n <= 0 || !items)
        return;
    double vmax = max_v > 0.0 ? max_v : 0.0;
    if (vmax <= 0.0) {
        for (int i = 0; i < n; i++) {
            if (isfinite(items[i].val) && items[i].val > vmax)
                vmax = items[i].val;
        }
    }
    int gap = (n > 12) ? 3 : 6;
    int bar_w = (w - gap * (n - 1)) / n;
    if (bar_w < 4) bar_w = 4;
    int top_pad = show_val ? 13 : 2;
    int usable_h = chart_h - top_pad;
    if (usable_h < 6) usable_h = 6;

    for (int i = 0; i < n; i++) {
        const as_bar_item* it = &items[i];
        int bx = x + i * (bar_w + gap);
        int bh = 1;
        if (isfinite(vmax) && isfinite(it->val) && vmax > 0.0 && it->val > 0.0) {
            double frac = it->val / vmax;
            if (frac > 1.0) frac = 1.0;
            bh = (int) round(frac * usable_h);
            if (bh < 2) bh = 2;
        } else if (it->is_err) {
            bh = 2;
        }
        as_cairo_set_rgb(cr, it->col);
        cairo_rectangle(cr, bx, base_y - bh, bar_w, bh);
        cairo_fill(cr);

        if (show_val) {
            char vbuf[96];
            const char* vs = it->val_text;
            if (!vs || !vs[0]) {
                format_compact_num(it->val, vbuf, sizeof(vbuf));
                vs = vbuf;
            }
            as_draw_text_anchored(cr, lo, t->font_mono, t->font_xs, 0,
                                  it->is_err ? t->urgent : t->fg_secondary,
                                  bx + bar_w * 0.5, base_y - bh - 1, "bc", vs);
        }
        if (it->label && it->label[0]) {
            as_draw_text_anchored(cr, lo, t->font_mono, t->font_xs, 0, t->fg_muted,
                                  bx + bar_w * 0.5, base_y + 2, "tc", it->label);
        }
    }
}

void as_draw_hbar_list(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                       int x, int y, int w, int row_h,
                       double max_v, const as_hbar_item* items, int n) {
    if (n <= 0 || !items)
        return;
    double vmax = max_v > 0.0 ? max_v : 0.0;
    int lw = 36, vw = 28;
    for (int i = 0; i < n; i++) {
        const as_hbar_item* it = &items[i];
        if (max_v <= 0.0 && isfinite(it->val) && it->val > vmax) vmax = it->val;
        int mw = 0;
        if (it->label && it->label[0]) {
            as_measure_text(lo, t->font_mono, t->font_sm, 0, it->label, &mw, NULL);
            if (mw > lw) lw = mw;
        }
        char vbuf[96];
        const char* vs = it->val_text;
        if (!vs || !vs[0]) {
            format_compact_num(it->val, vbuf, sizeof(vbuf));
            vs = vbuf;
        }
        as_measure_text(lo, t->font_mono, t->font_sm, 0, vs, &mw, NULL);
        if (mw > vw) vw = mw;
    }
    if (lw > 90) lw = 90;
    if (vw > 72) vw = 72;
    int track_x = x + lw + 8;
    int track_w = w - lw - vw - 16;
    if (track_w < 20) track_w = 20;

    for (int i = 0; i < n; i++) {
        const as_hbar_item* it = &items[i];
        int ry = y + i * row_h;
        if (it->label && it->label[0])
            as_draw_text(cr, lo, t->font_mono, t->font_sm, 0, t->fg_muted,
                         x, ry + 2, lw, it->label, NULL, NULL);
        as_cairo_set_rgb(cr, t->bg_canvas);
        cairo_rectangle(cr, track_x, ry + (row_h - 8) / 2, track_w, 8);
        cairo_fill(cr);
        if (isfinite(vmax) && isfinite(it->val) && vmax > 0.0 && it->val > 0.0) {
            double frac = it->val / vmax;
            if (frac > 1.0) frac = 1.0;
            int fw = (int) round(frac * track_w);
            if (fw < 2) fw = 2;
            as_cairo_set_rgb(cr, it->col);
            cairo_rectangle(cr, track_x, ry + (row_h - 8) / 2, fw, 8);
            cairo_fill(cr);
        }
        char vbuf[96];
        const char* vs = it->val_text;
        if (!vs || !vs[0]) {
            format_compact_num(it->val, vbuf, sizeof(vbuf));
            vs = vbuf;
        }
        as_draw_text_anchored(cr, lo, t->font_mono, t->font_sm, 0, t->fg_primary,
                              x + w, ry + 2, "tr", vs);
    }
}

void as_draw_kv_list(cairo_t* cr, PangoLayout* lo, const as_theme* t,
                     int x, int y, int w, int line_h,
                     const as_kv_item* items, int n) {
    if (n <= 0 || !items)
        return;
    int kw = 48;
    for (int i = 0; i < n; i++) {
        int mw = 0;
        if (items[i].key && items[i].key[0]) {
            as_measure_text(lo, t->font_mono, t->font_sm, 0, items[i].key, &mw, NULL);
            if (mw > kw) kw = mw;
        }
    }
    if (kw > 110) kw = 110;
    int vx = x + kw + 10;
    int vw = w - kw - 10;
    if (vw < 40) vw = 40;
    for (int i = 0; i < n; i++) {
        const as_kv_item* it = &items[i];
        int ry = y + i * line_h;
        if (it->key && it->key[0])
            as_draw_text(cr, lo, t->font_mono, t->font_sm, 0, t->fg_muted,
                         x, ry, kw, it->key, NULL, NULL);
        if (it->value && it->value[0])
            as_draw_text(cr, lo, t->font_mono, t->font_sm, 0, it->val_col,
                         vx, ry, vw, it->value, NULL, NULL);
    }
}
