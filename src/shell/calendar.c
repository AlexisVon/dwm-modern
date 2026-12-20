/* dwm-shell/calendar.c - Digital clock + interactive month calendar (Page Extension). */
#include "shell/page.h"
#include "common/util.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define CAL_W 268
#define CAL_H 276

static int week_start_sunday = 0;
static uint64_t cal_last_ms = 0;
static int view_year = 2026;
static int view_month = 1; /* 1..12 */

static int
days_in_month(int y, int m) {
    static const int mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int d = mdays[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0)))
        d = 29;
    return d;
}

static int
first_weekday_of_month(int y, int m) {
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = y - 1900;
    t.tm_mon = m - 1;
    t.tm_mday = 1;
    t.tm_hour = 12;
    mktime(&t);
    return t.tm_wday;
}

static void
reset_to_today(void) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    view_year = tm.tm_year + 1900;
    view_month = tm.tm_mon + 1;
}

static void
step_month(int delta) {
    view_month += delta;
    while (view_month > 12) {
        view_month -= 12;
        view_year++;
    }
    while (view_month < 1) {
        view_month += 12;
        view_year--;
    }
}

static void
cal_on_open(AshellCtx* ctx) {
    (void) ctx;
    reset_to_today();
    cal_last_ms = as_now_ms();
}

static void
cal_on_tick(AshellCtx* ctx, uint64_t now) {
    if (now - cal_last_ms >= 1000) {
        cal_last_ms = now;
        page_mark_dirty(ctx);
    }
}

static void
cal_on_click(AshellCtx* ctx, int x, int y, unsigned int btn) {
    if (btn == Button3) {
        page_close(ctx);
        return;
    }
    if (btn == Button4) {
        step_month(-1);
        page_mark_dirty(ctx);
        return;
    }
    if (btn == Button5) {
        step_month(+1);
        page_mark_dirty(ctx);
        return;
    }
    if (btn == Button1 && y >= 72 && y <= 98) {
        if (x < 40)
            step_month(-1);
        else if (x > CAL_W - 40)
            step_month(+1);
        else
            reset_to_today();
        page_mark_dirty(ctx);
    }
}

static void
cal_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo, int ox, int oy, int w, int h) {
    (void) w;
    (void) h;
    const as_theme* t = &ctx->theme;

    /* Top clock header block */
    as_cairo_set_rgb(cr, t->bg_bar);
    cairo_rectangle(cr, ox + 1, oy, CAL_W - 2, 68);
    cairo_fill(cr);
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, ox + 1, oy + 68.5);
    cairo_line_to(cr, ox + CAL_W - 1, oy + 68.5);
    cairo_stroke(cr);

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int today_y = tm.tm_year + 1900;
    int today_m = tm.tm_mon + 1;
    int today_d = tm.tm_mday;

    char clk[32], datestr[64];
    strftime(clk, sizeof(clk), "%H:%M:%S", &tm);
    strftime(datestr, sizeof(datestr), "%Y-%m-%d  %A", &tm);

    int cw = 0, ch = 0, dw = 0;
    as_measure_text(lo, t->font_mono, 26.0, 1, clk, &cw, &ch);
    as_draw_text(cr, lo, t->font_mono, 26.0, 1, t->fg_primary,
                 ox + (CAL_W - cw) * 0.5, oy + 8, 0, clk, NULL, NULL);
    as_measure_text(lo, t->font_ui, t->font_xs, 0, datestr, &dw, NULL);
    as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->brand,
                 ox + (CAL_W - dw) * 0.5, oy + 46, 0, datestr, NULL, NULL);

    /* Month navigation bar: <  YYYY-MM  > */
    char ym[32];
    snprintf(ym, sizeof(ym), "%04d-%02d", view_year, view_month);
    int mw = 0, mh = 0;
    as_measure_text(lo, t->font_mono, t->font_sm, 1, ym, &mw, &mh);
    as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                 ox + (CAL_W - mw) * 0.5, oy + 76, 0, ym, NULL, NULL);
    as_draw_icon(cr, AS_ICON_LEFT, ox + 12, oy + 77, 13, t->fg_secondary);
    as_draw_icon(cr, AS_ICON_RIGHT, ox + CAL_W - 25, oy + 77, 13, t->fg_secondary);

    /* Weekday headers */
    static const char* hdr_mon[7] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
    static const char* hdr_sun[7] = {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"};
    const char* const* hdr = week_start_sunday ? hdr_sun : hdr_mon;

    int pad_x = 10;
    int cell_w = (CAL_W - pad_x * 2) / 7;
    int cell_h = 24;
    int y_hdr = oy + 100;

    for (int col = 0; col < 7; col++) {
        int is_wknd = week_start_sunday ? (col == 0 || col == 6) : (col >= 5);
        int tw = 0;
        as_measure_text(lo, t->font_mono, t->font_xs, 1, hdr[col], &tw, NULL);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, 1,
                     is_wknd ? t->warning : t->fg_muted,
                     ox + pad_x + col * cell_w + (cell_w - tw) * 0.5, y_hdr, 0, hdr[col],
                     NULL, NULL);
    }

    /* Day grid (up to 6 rows) */
    int first_wday = first_weekday_of_month(view_year, view_month);
    int offset = week_start_sunday ? first_wday : ((first_wday + 6) % 7);
    int ndays = days_in_month(view_year, view_month);

    int y_grid = oy + 122;
    for (int d = 1; d <= ndays; d++) {
        int slot = offset + (d - 1);
        int row = slot / 7;
        int col = slot % 7;
        int cx = ox + pad_x + col * cell_w;
        int cy = y_grid + row * cell_h;

        int is_today = (view_year == today_y && view_month == today_m && d == today_d);
        int is_wknd = week_start_sunday ? (col == 0 || col == 6) : (col >= 5);

        if (is_today) {
            as_fill_round_rect(cr, cx + 2, cy + 1, cell_w - 4, cell_h - 3, 0,
                               t->accent, t->accent, 1.0);
        }

        char ds[8];
        snprintf(ds, sizeof(ds), "%d", d);
        int tw = 0, th = 0;
        as_measure_text(lo, t->font_mono, t->font_xs, is_today, ds, &tw, &th);
        as_rgb col_fg = is_today ? t->bg_canvas : (is_wknd ? t->fg_secondary : t->fg_primary);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, is_today, col_fg,
                     cx + (cell_w - tw) * 0.5, cy + (cell_h - th) * 0.5, 0, ds, NULL, NULL);
    }
}

static const ShellPageDef cal_page_def = {
    .id = "calendar",
    .title = "Calendar",
    .w = CAL_W,
    .h = CAL_H,
    .auto_close_leave = 1,
    .on_open = cal_on_open,
    .on_close = NULL,
    .on_render = cal_on_render,
    .on_click = cal_on_click,
    .on_key = NULL,
    .on_tick = cal_on_tick,
};

void calendar_init(AshellCtx* ctx) {
    calendar_reload(ctx);
    reset_to_today();
    page_register(&cal_page_def);
}

void calendar_reload(AshellCtx* ctx) {
    const char* ws = as_cfg_get(&ctx->cfg, "calendar.week_start", "monday");
    week_start_sunday = (strcmp(ws, "sunday") == 0);
    if (page_is_open("calendar"))
        page_mark_dirty(ctx);
}

void calendar_toggle(AshellCtx* ctx) {
    page_toggle(ctx, "calendar");
}

void calendar_close(AshellCtx* ctx) {
    if (page_is_open("calendar"))
        page_close(ctx);
}
