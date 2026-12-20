/* dwm-shell/reminder.c - Session-only in-memory reminder (Page Extension).
 * Fixed array, zero disk persistence, zero CalDAV/recurrence; fires via notify.c Toast. */
#include "shell/page.h"
#include "common/util.h"

#include <stdio.h>
#include <string.h>

#include <X11/Xutil.h>
#include <X11/keysym.h>

#define MAX_REMINDERS 16
#define REM_W 300
#define REM_H 276

typedef struct {
    int active;
    char text[128];
    uint64_t due_ms;
} ReminderItem;

static ReminderItem items[MAX_REMINDERS];
static char rem_text[128] = "";
static size_t rem_len = 0;
static int rem_mins = 5;
static int rem_focus_mins = 0; /* 0 = text input, 1 = minutes */
static uint64_t last_redraw_ms = 0;

static void
add_reminder(AshellCtx* ctx) {
    if (rem_len == 0)
        return;
    int slot = -1;
    for (int i = 0; i < MAX_REMINDERS; i++) {
        if (!items[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return;
    items[slot].active = 1;
    snprintf(items[slot].text, sizeof(items[slot].text), "%s", rem_text);
    items[slot].due_ms = as_now_ms() + (uint64_t) rem_mins * 60000ULL;
    rem_text[0] = '\0';
    rem_len = 0;
    ctx->dirty_bar = 1;
    page_mark_dirty(ctx);
}

static void
rem_on_open(AshellCtx* ctx) {
    (void) ctx;
    rem_focus_mins = 0;
    last_redraw_ms = as_now_ms();
}

static void
rem_on_tick(AshellCtx* ctx, uint64_t now) {
    if (reminder_active_count() > 0 && now - last_redraw_ms >= 1000) {
        last_redraw_ms = now;
        page_mark_dirty(ctx);
    }
}

static void
rem_on_click(AshellCtx* ctx, int x, int y, unsigned int btn) {
    if (btn != Button1)
        return;
    /* Row 1: text input */
    if (y >= 10 && y <= 38) {
        rem_focus_mins = 0;
        page_mark_dirty(ctx);
        return;
    }
    /* Row 2: - [mins] +   [Add] */
    if (y >= 46 && y <= 74) {
        if (x >= 10 && x <= 42) {
            if (rem_mins > 1) rem_mins--;
        } else if (x >= 108 && x <= 140) {
            if (rem_mins < 1440) rem_mins++;
        } else if (x >= REM_W - 76 && x <= REM_W - 10) {
            add_reminder(ctx);
            return;
        } else {
            rem_focus_mins = 1;
        }
        page_mark_dirty(ctx);
        return;
    }
    /* List rows: delete [x] */
    int ly = 86;
    for (int i = 0; i < MAX_REMINDERS && ly + 24 < REM_H; i++) {
        if (!items[i].active)
            continue;
        if (y >= ly && y < ly + 24 && x >= REM_W - 30 && x <= REM_W - 8) {
            items[i].active = 0;
            ctx->dirty_bar = 1;
            page_mark_dirty(ctx);
            return;
        }
        ly += 26;
    }
}

static void
rem_on_key(AshellCtx* ctx, XKeyEvent* kev) {
    char buf[32] = "";
    KeySym ks = NoSymbol;
    int n = XLookupString(kev, buf, sizeof(buf) - 1, &ks, NULL);
    buf[n] = '\0';

    if (ks == XK_Tab) {
        rem_focus_mins = !rem_focus_mins;
        page_mark_dirty(ctx);
        return;
    }
    if (ks == XK_Return || ks == XK_KP_Enter) {
        add_reminder(ctx);
        return;
    }
    if (rem_focus_mins) {
        if (ks == XK_Up || ks == XK_Right || ks == XK_plus || ks == XK_equal) {
            if (rem_mins < 1440) rem_mins++;
            page_mark_dirty(ctx);
        } else if (ks == XK_Down || ks == XK_Left || ks == XK_minus) {
            if (rem_mins > 1) rem_mins--;
            page_mark_dirty(ctx);
        }
        return;
    }
    if (ks == XK_BackSpace) {
        if (rem_len > 0) {
            rem_text[--rem_len] = '\0';
            page_mark_dirty(ctx);
        }
        return;
    }
    if (n > 0 && (unsigned char) buf[0] >= 0x20 && rem_len + (size_t) n < sizeof(rem_text) - 1) {
        memcpy(rem_text + rem_len, buf, (size_t) n);
        rem_len += (size_t) n;
        rem_text[rem_len] = '\0';
        page_mark_dirty(ctx);
    }
}

static void
rem_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo, int ox, int oy, int w, int h) {
    (void) h;
    const as_theme* t = &ctx->theme;

    /* Row 1: Reminder text input */
    as_fill_round_rect(cr, ox + 10, oy + 10, w - 20, 28, 0,
                       t->bg_canvas, rem_focus_mins ? t->border_subtle : t->accent, 1.0);
    char disp[140];
    if (rem_len > 0)
        snprintf(disp, sizeof(disp), "%s%s", rem_text, rem_focus_mins ? "" : "_");
    else
        snprintf(disp, sizeof(disp), "%s", rem_focus_mins ? "Reminder text..." : "Type reminder..._");
    int th = 0;
    as_measure_text(lo, t->font_ui, t->font_sm, 0, "A", NULL, &th);
    as_draw_text_tail(cr, lo, t->font_ui, t->font_sm, 0,
                      rem_len > 0 ? t->fg_primary : t->fg_muted,
                      ox + 16, oy + 10 + (28 - th) * 0.5, w - 32, disp, NULL, NULL);

    /* Row 2: Minutes stepper + Add button */
    as_fill_round_rect(cr, ox + 10, oy + 46, 32, 28, 0, t->bg_surface, t->border_strong, 1.0);
    as_draw_text(cr, lo, t->font_mono, t->font_md, 1, t->fg_primary, ox + 22, oy + 51, 0, "-", NULL, NULL);

    char mbuf[24];
    snprintf(mbuf, sizeof(mbuf), "%d min", rem_mins);
    as_fill_round_rect(cr, ox + 44, oy + 46, 62, 28, 0,
                       t->bg_canvas, rem_focus_mins ? t->accent : t->border_subtle, 1.0);
    int mw = 0;
    as_measure_text(lo, t->font_mono, t->font_xs, 1, mbuf, &mw, &th);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->fg_primary,
                 ox + 44 + (62 - mw) * 0.5, oy + 46 + (28 - th) * 0.5, 0, mbuf, NULL, NULL);

    as_fill_round_rect(cr, ox + 108, oy + 46, 32, 28, 0, t->bg_surface, t->border_strong, 1.0);
    as_draw_text(cr, lo, t->font_mono, t->font_md, 1, t->fg_primary, ox + 120, oy + 51, 0, "+", NULL, NULL);

    as_fill_round_rect(cr, ox + w - 76, oy + 46, 66, 28, 0, t->accent_soft, t->accent, 1.0);
    as_measure_text(lo, t->font_ui, t->font_sm, 1, "Add", &mw, &th);
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                 ox + w - 76 + (66 - mw) * 0.5, oy + 46 + (28 - th) * 0.5, 0, "Add", NULL, NULL);

    /* Divider */
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, ox + 10, oy + 81.5);
    cairo_line_to(cr, ox + w - 10, oy + 81.5);
    cairo_stroke(cr);

    /* Active reminders list */
    uint64_t now = as_now_ms();
    int ly = oy + 86;
    int count = 0;
    for (int i = 0; i < MAX_REMINDERS && ly + 24 < oy + REM_H; i++) {
        if (!items[i].active)
            continue;
        count++;
        as_fill_round_rect(cr, ox + 10, ly, w - 20, 24, 0, t->bg_surface, t->border_subtle, 1.0);
        uint64_t rem_s = (items[i].due_ms > now) ? (items[i].due_ms - now + 999) / 1000 : 0;
        char tbuf[24];
        snprintf(tbuf, sizeof(tbuf), "%llum%02llus",
                 (unsigned long long) (rem_s / 60), (unsigned long long) (rem_s % 60));
        as_measure_text(lo, t->font_mono, t->font_xs, 0, tbuf, &mw, &th);
        as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_primary,
                     ox + 16, ly + (24 - th) * 0.5, w - 98, items[i].text, NULL, NULL);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->brand,
                     ox + w - 34 - mw, ly + (24 - th) * 0.5, 0, tbuf, NULL, NULL);
        as_draw_icon(cr, AS_ICON_CLOSE, ox + w - 24, ly + 6, 12, t->fg_muted);
        ly += 26;
    }
    if (count == 0) {
        as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_muted,
                     ox + 14, oy + 96, w - 28, "No active reminders (session-only)", NULL, NULL);
    }
}

static const ShellPageDef rem_page_def = {
    .id = "reminder",
    .title = "Reminder",
    .w = REM_W,
    .h = REM_H,
    .auto_close_leave = 0,
    .on_open = rem_on_open,
    .on_close = NULL,
    .on_render = rem_on_render,
    .on_click = rem_on_click,
    .on_key = rem_on_key,
    .on_tick = rem_on_tick,
};

void reminder_init(AshellCtx* ctx) {
    (void) ctx;
    memset(items, 0, sizeof(items));
    page_register(&rem_page_def);
}

void reminder_toggle(AshellCtx* ctx) {
    page_toggle(ctx, "reminder");
}

void reminder_close(AshellCtx* ctx) {
    if (page_is_open("reminder"))
        page_close(ctx);
}

void reminder_tick(AshellCtx* ctx, uint64_t now) {
    int fired = 0;
    for (int i = 0; i < MAX_REMINDERS; i++) {
        if (items[i].active && now >= items[i].due_ms) {
            items[i].active = 0;
            notify_push_local(ctx, "Reminder", "Reminder", items[i].text);
            fired = 1;
        }
    }
    if (fired) {
        ctx->dirty_bar = 1;
        page_mark_dirty(ctx);
    }
}

int reminder_next_timeout_ms(uint64_t now) {
    int best = -1;
    for (int i = 0; i < MAX_REMINDERS; i++) {
        if (!items[i].active)
            continue;
        int rem = (now >= items[i].due_ms) ? 0 : (int) (items[i].due_ms - now);
        if (best < 0 || rem < best)
            best = rem;
    }
    return best;
}

int reminder_active_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_REMINDERS; i++) {
        if (items[i].active)
            n++;
    }
    return n;
}
