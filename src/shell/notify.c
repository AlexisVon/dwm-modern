/* dwm-shell/notify.c - org.freedesktop.Notifications D-Bus server with sharp 0-Alpha toasts,
 * lock-screen silent queuing, and right-aligned notification center drawer (history + DND). */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/util.h"
#include "ui/surface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <X11/keysym.h>

#define MAX_NOTIFS 16
#define MAX_HISTORY 32
#define NOTIF_W 300
#define NOTIF_H 64
#define NOTIF_GAP 6

#define CENTER_W 330
#define CENTER_H 380
#define CENTER_BODY_H (CENTER_H - PAGE_HDR_H)
#define CENTER_REM_H 34
#define CENTER_LIST_Y (6 + CENTER_REM_H)
#define CENTER_ITEM_H 58

typedef struct {
    uint32_t id;
    char app[64];
    char summary[128];
    char body[256];
    uint64_t expire_ms;
    int duration_ms;
    int queued; /* held silently during lock screen */
    Window win;
    as_surface surf;
    int mapped;
} NotifItem;

typedef struct {
    uint32_t id;
    char app[64];
    char summary[128];
    char body[256];
    char time_str[16];
} HistItem;

static NotifItem notifs[MAX_NOTIFS];
static int nnotifs = 0;
static uint32_t next_notif_id = 1;
static int max_visible = 4;
static int default_timeout_ms = 5000;

/* Notification Center history & drawer window */
static HistItem history[MAX_HISTORY];
static int nhistory = 0;
static int unread_cnt = 0;
static int dnd_mode = 0;
static int center_scroll = 0;
static char center_title[64] = "Notifications (0)";

static void
update_center_title(void) {
    snprintf(center_title, sizeof(center_title), "Notifications (%d)", nhistory);
}

static void
hist_push(uint32_t id, const char* app, const char* summary, const char* body) {
    if (nhistory >= MAX_HISTORY)
        nhistory = MAX_HISTORY - 1;
    memmove(&history[1], &history[0], (size_t) nhistory * sizeof(HistItem));
    nhistory++;

    HistItem* h = &history[0];
    memset(h, 0, sizeof(*h));
    h->id = id;
    snprintf(h->app, sizeof(h->app), "%s", (app && app[0]) ? app : "System");
    snprintf(h->summary, sizeof(h->summary), "%s", summary ? summary : "");
    snprintf(h->body, sizeof(h->body), "%s", body ? body : "");

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(h->time_str, sizeof(h->time_str), "%H:%M", &tm);
}

static void
notif_destroy_slot(AshellCtx* ctx, int idx) {
    NotifItem* n = &notifs[idx];
    as_surface_destroy(&n->surf);
    if (n->win != None) {
        XDestroyWindow(ctx->dpy, n->win);
        n->win = None;
    }
    memmove(&notifs[idx], &notifs[idx + 1], (size_t) (nnotifs - idx - 1) * sizeof(NotifItem));
    nnotifs--;
}

static void
notif_layout_windows(AshellCtx* ctx) {
    int vis = 0;
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    int bar_bot = (strcmp(as_cfg_get(&ctx->cfg, "bar.position", "top"), "bottom") == 0);
    int base_y = bar_bot ? (mr.y + 8) : (mr.y + bar_height() + 8);
    int x = mr.x + mr.w - NOTIF_W - 8;
    if (x < mr.x) x = mr.x;

    for (int i = 0; i < nnotifs; i++) {
        NotifItem* n = &notifs[i];
        if (ctx->locked || n->queued || dnd_mode || page_is_open("notify") || vis >= max_visible) {
            if (n->mapped) {
                XUnmapWindow(ctx->dpy, n->win);
                n->mapped = 0;
            }
            continue;
        }
        int y = base_y + vis * (NOTIF_H + NOTIF_GAP);
        XMoveResizeWindow(ctx->dpy, n->win, x, y, NOTIF_W, NOTIF_H);
        if (!n->mapped) {
            XMapRaised(ctx->dpy, n->win);
            n->mapped = 1;
        }
        vis++;
    }
}

static uint32_t
notif_push(AshellCtx* ctx, const char* app, uint32_t replace_id,
           const char* summary, const char* body, int32_t expire_timeout) {
    int dur = (expire_timeout > 0) ? expire_timeout : default_timeout_ms;
    uint32_t id = replace_id ? replace_id : next_notif_id++;

    hist_push(id, app, summary, body);
    update_center_title();
    if (!page_is_open("notify"))
        unread_cnt++;
    else
        page_mark_dirty(ctx);
    ctx->dirty_bar = 1;

    if (dnd_mode) {
        ctx->dirty_notify = 1;
        return id;
    }

    int slot = -1;
    if (replace_id != 0) {
        for (int i = 0; i < nnotifs; i++) {
            if (notifs[i].id == replace_id) {
                slot = i;
                break;
            }
        }
    }

    if (slot < 0) {
        if (nnotifs >= MAX_NOTIFS)
            notif_destroy_slot(ctx, 0);
        slot = nnotifs++;
        memset(&notifs[slot], 0, sizeof(NotifItem));
        notifs[slot].id = id;

        XSetWindowAttributes swa;
        swa.override_redirect = True;
        swa.background_pixel = ctx->theme.bg_elevated.pixel;
        swa.event_mask = ExposureMask | ButtonPressMask;
        ShellMonRect mr = shell_get_active_monitor_rect(ctx);
        notifs[slot].win = XCreateWindow(ctx->dpy, ctx->root,
                                         mr.x + mr.w - NOTIF_W - 8, mr.y + bar_height() + 8,
                                         NOTIF_W, NOTIF_H, 0, CopyFromParent, InputOutput, CopyFromParent,
                                         CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
        as_surface_init(&notifs[slot].surf, ctx->dpy, ctx->screen,
                        notifs[slot].win, NOTIF_W, NOTIF_H);
    }

    NotifItem* n = &notifs[slot];
    snprintf(n->app, sizeof(n->app), "%s", app ? app : "");
    snprintf(n->summary, sizeof(n->summary), "%s", summary ? summary : "");
    snprintf(n->body, sizeof(n->body), "%s", body ? body : "");
    n->duration_ms = dur;
    n->queued = ctx->locked ? 1 : 0;
    n->expire_ms = ctx->locked ? 0 : (as_now_ms() + (uint64_t) dur);

    notif_layout_windows(ctx);
    ctx->dirty_notify = 1;
    return n->id;
}

static DBusHandlerResult
notify_dbus_handler(DBusConnection* conn, DBusMessage* msg, void* data) {
    AshellCtx* ctx = (AshellCtx*) data;
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "GetServerInformation")) {
        DBusMessage* reply = dbus_message_new_method_return(msg);
        const char *name = "dwm-shell", *vendor = "dwm-modern", *ver = "0.2.0", *spec = "1.2";
        dbus_message_append_args(reply,
                                 DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &vendor,
                                 DBUS_TYPE_STRING, &ver, DBUS_TYPE_STRING, &spec, DBUS_TYPE_INVALID);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "GetCapabilities")) {
        DBusMessage* reply = dbus_message_new_method_return(msg);
        DBusMessageIter it, arr;
        const char* cap = "body";
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &cap);
        dbus_message_iter_close_container(&it, &arr);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "Notify")) {
        DBusMessageIter it;
        const char *app = "", *icon = "", *summary = "", *body = "";
        uint32_t replaces_id = 0;
        int32_t timeout = -1;
        if (dbus_message_iter_init(msg, &it)) {
            if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&it, &app);
                dbus_message_iter_next(&it);
            }
            if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32) {
                dbus_message_iter_get_basic(&it, &replaces_id);
                dbus_message_iter_next(&it);
            }
            if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&it, &icon);
                dbus_message_iter_next(&it);
            }
            if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&it, &summary);
                dbus_message_iter_next(&it);
            }
            if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&it, &body);
                dbus_message_iter_next(&it);
            }
            dbus_message_iter_next(&it);
            dbus_message_iter_next(&it);
            if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32)
                dbus_message_iter_get_basic(&it, &timeout);
        }
        (void) icon;
        uint32_t id = notif_push(ctx, app, replaces_id, summary, body, timeout);
        DBusMessage* reply = dbus_message_new_method_return(msg);
        dbus_message_append_args(reply, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications", "CloseNotification")) {
        uint32_t id = 0;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID)) {
            for (int i = 0; i < nnotifs; i++) {
                if (notifs[i].id == id) {
                    notif_destroy_slot(ctx, i);
                    notif_layout_windows(ctx);
                    ctx->dirty_notify = 1;
                    break;
                }
            }
        }
        DBusMessage* reply = dbus_message_new_method_return(msg);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static void center_on_open(AshellCtx* ctx);
static void center_on_close(AshellCtx* ctx);
static void center_on_render_header(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo, int w, int hdr_h);
static void center_on_header_click(AshellCtx* ctx, int x, int y, unsigned int btn);
static void center_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo, int ox, int oy, int w, int h);
static void center_on_click(AshellCtx* ctx, int x, int y, unsigned int btn);
static void center_on_key(AshellCtx* ctx, XKeyEvent* kev);

static ShellPageDef notify_page_def = {
    .id = "notify",
    .title = center_title,
    .w = CENTER_W,
    .h = CENTER_BODY_H,
    .on_open = center_on_open,
    .on_close = center_on_close,
    .on_render_header = center_on_render_header,
    .on_header_click = center_on_header_click,
    .on_render = center_on_render,
    .on_click = center_on_click,
    .on_key = center_on_key,
    .on_tick = NULL,
};

void notify_init(AshellCtx* ctx) {
    page_register(&notify_page_def);

    notify_reload(ctx);
    if (!ctx->dbus)
        return;
    static const DBusObjectPathVTable vt = {
        .unregister_function = NULL,
        .message_function = notify_dbus_handler,
    };
    dbus_connection_register_object_path(ctx->dbus, "/org/freedesktop/Notifications", &vt, ctx);
    dbus_bus_request_name(ctx->dbus, "org.freedesktop.Notifications",
                          DBUS_NAME_FLAG_REPLACE_EXISTING, NULL);
}

void notify_reload(AshellCtx* ctx) {
    max_visible = as_cfg_get_int(&ctx->cfg, "notify.max", 4);
    if (max_visible < 1) max_visible = 1;
    if (max_visible > MAX_NOTIFS) max_visible = MAX_NOTIFS;
    default_timeout_ms = as_cfg_get_int(&ctx->cfg, "notify.timeout_ms", 5000);
    if (default_timeout_ms < 500) default_timeout_ms = 500;
    notif_layout_windows(ctx);
    ctx->dirty_notify = 1;
}

void notify_set_locked(AshellCtx* ctx, int locked) {
    if (locked && page_is_open("notify"))
        page_close(ctx);
    if (!locked) {
        uint64_t now = as_now_ms();
        for (int i = 0; i < nnotifs; i++) {
            if (notifs[i].queued) {
                notifs[i].queued = 0;
                notifs[i].expire_ms = now + (uint64_t) notifs[i].duration_ms;
            }
        }
    }
    notif_layout_windows(ctx);
    ctx->dirty_notify = 1;
}

static void
center_on_open(AshellCtx* ctx) {
    unread_cnt = 0;
    center_scroll = 0;
    update_center_title();
    notif_layout_windows(ctx);
    ctx->dirty_bar = 1;
}

static void
center_on_close(AshellCtx* ctx) {
    notif_layout_windows(ctx);
    ctx->dirty_notify = 1;
}

static void
center_on_header_click(AshellCtx* ctx, int x, int y, unsigned int btn) {
    (void) y;
    if (btn != Button1)
        return;
    /* Header buttons: [DND] [Clear] */
    if (x >= CENTER_W - 54 && x < CENTER_W - 8) {
        nhistory = 0;
        unread_cnt = 0;
        center_scroll = 0;
        update_center_title();
        ctx->dirty_bar = 1;
        page_mark_dirty(ctx);
    } else if (x >= CENTER_W - 102 && x < CENTER_W - 60) {
        dnd_mode = !dnd_mode;
        ctx->dirty_bar = 1;
        page_mark_dirty(ctx);
    }
}

static void
center_on_key(AshellCtx* ctx, XKeyEvent* kev) {
    KeySym ks = XLookupKeysym(kev, 0);
    if (ks == XK_Up || ks == XK_k) {
        if (center_scroll > 0) {
            center_scroll--;
            page_mark_dirty(ctx);
        }
    } else if (ks == XK_Down || ks == XK_j) {
        if (center_scroll + 1 < nhistory) {
            center_scroll++;
            page_mark_dirty(ctx);
        }
    }
}

static void
center_on_click(AshellCtx* ctx, int x, int y, unsigned int btn) {
    if (btn == Button4) {
        if (center_scroll > 0) {
            center_scroll--;
            page_mark_dirty(ctx);
        }
        return;
    }
    if (btn == Button5) {
        if (center_scroll + 1 < nhistory) {
            center_scroll++;
            page_mark_dirty(ctx);
        }
        return;
    }
    if (btn != Button1)
        return;

    /* Reminders row: click row or [+] to open Reminder subpage */
    if (y >= 6 && y < 36) {
        page_open(ctx, "reminder");
        return;
    }
    /* Individual history row dismiss button on right */
    if (y >= CENTER_LIST_Y) {
        int max_vis = (CENTER_BODY_H - CENTER_LIST_Y - 4) / (CENTER_ITEM_H + 4);
        int rel_y = y - CENTER_LIST_Y;
        int row = rel_y / (CENTER_ITEM_H + 4);
        int off_y = rel_y % (CENTER_ITEM_H + 4);
        int idx = center_scroll + row;
        if (row >= 0 && row < max_vis && off_y < CENTER_ITEM_H &&
            idx < nhistory && x >= CENTER_W - 28) {
            memmove(&history[idx], &history[idx + 1],
                    (size_t) (nhistory - idx - 1) * sizeof(HistItem));
            nhistory--;
            update_center_title();
            if (center_scroll > 0 && center_scroll >= nhistory)
                center_scroll--;
            page_mark_dirty(ctx);
        }
    }
}

static void
center_on_render_header(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo, int w, int hdr_h) {
    const as_theme* t = &ctx->theme;
    int by = (hdr_h - 20) / 2;
    int th = 0;
    as_measure_text(lo, t->font_mono, t->font_xs, 1, "A", NULL, &th);

    /* [DND] button */
    as_fill_inner_shape(cr, w - 102, by, 42, 20, t->inner_radius, t->inner_shape,
                        dnd_mode ? t->warning : t->bg_surface, t->border_subtle, 1.0);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1,
                 dnd_mode ? t->bg_canvas : t->fg_secondary,
                 w - 94, by + (20 - th) * 0.5, 36, "DND", NULL, NULL);

    /* [Clear] button */
    as_fill_inner_shape(cr, w - 54, by, 46, 20, t->inner_radius, t->inner_shape,
                        t->bg_surface, t->border_subtle, 1.0);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_secondary,
                 w - 47, by + (20 - th) * 0.5, 40, "Clear", NULL, NULL);
}

static void
center_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                 int ox, int oy, int w, int h) {
    const as_theme* t = &ctx->theme;

    /* Reminders entry row with [+] button */
    {
        int rem_cnt = reminder_active_count();
        int ry = oy + 6;
        as_fill_inner_shape(cr, ox + 6, ry, w - 12, 30, t->inner_radius, t->inner_shape,
                            t->bg_surface, t->border_subtle, 1.0);
        as_draw_led_accent(cr, ox + 6, ry, 4, 30,
                           rem_cnt > 0 ? t->brand : t->border_strong, t->accent_soft, 1);

        char rlabel[48];
        if (rem_cnt > 0)
            snprintf(rlabel, sizeof(rlabel), "Reminders (%d)", rem_cnt);
        else
            snprintf(rlabel, sizeof(rlabel), "Reminders");
        int th = 0;
        as_measure_text(lo, t->font_ui, t->font_sm, 0, "A", NULL, &th);
        as_draw_text(cr, lo, t->font_ui, t->font_sm, rem_cnt > 0,
                     rem_cnt > 0 ? t->fg_primary : t->fg_secondary,
                     ox + 14, ry + (30 - th) * 0.5, w - 60, rlabel, NULL, NULL);

        int bx = ox + w - 36;
        int by = ry + 5;
        as_fill_inner_shape(cr, bx, by, 24, 20, t->inner_radius, t->inner_shape,
                            t->accent_soft, t->accent, 1.0);
        int pw = 0, ph = 0;
        as_measure_text(lo, t->font_mono, t->font_sm, 1, "+", &pw, &ph);
        as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                     bx + (24 - pw) * 0.5, by + (20 - ph) * 0.5, 0, "+", NULL, NULL);
    }

    if (nhistory == 0) {
        as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_muted,
                     ox + 16, oy + CENTER_LIST_Y + 18, w - 32, "No notifications", NULL, NULL);
        return;
    }

    int max_vis = (h - CENTER_LIST_Y - 4) / (CENTER_ITEM_H + 4);
    for (int r = 0; r < max_vis && center_scroll + r < nhistory; r++) {
        HistItem* hi = &history[center_scroll + r];
        int ry = oy + CENTER_LIST_Y + r * (CENTER_ITEM_H + 4);
        as_fill_inner_shape(cr, ox + 6, ry, w - 12, CENTER_ITEM_H, t->inner_radius, t->inner_shape,
                            t->bg_surface, t->border_subtle, 1.0);
        as_draw_led_accent(cr, ox + 6, ry, 4, CENTER_ITEM_H, t->accent, t->accent_soft, 1);

        char meta[96];
        snprintf(meta, sizeof(meta), "%.48s  %s", hi->app, hi->time_str);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_muted,
                     ox + 14, ry + 5, w - 46, meta, NULL, NULL);
        as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                     ox + 14, ry + 20, w - 42, hi->summary, NULL, NULL);
        as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_secondary,
                     ox + 14, ry + 38, w - 30, hi->body, NULL, NULL);
        as_draw_icon(cr, AS_ICON_CLOSE, ox + w - 24, ry + 6, 12, t->fg_muted);
    }
}

int notify_unread_count(void) { return unread_cnt; }
int notify_dnd(void) { return dnd_mode; }

void notify_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    for (int i = 0; i < nnotifs; i++) {
        if (ev->type == Expose && ev->xexpose.window == notifs[i].win) {
            if (ev->xexpose.count == 0)
                ctx->dirty_notify = 1;
            return;
        }
        if (ev->type == ButtonPress && ev->xbutton.window == notifs[i].win) {
            notif_destroy_slot(ctx, i);
            notif_layout_windows(ctx);
            ctx->dirty_notify = 1;
            return;
        }
    }
}

void notify_tick(AshellCtx* ctx, uint64_t now) {
    if (ctx->locked)
        return;
    int changed = 0;
    for (int i = 0; i < nnotifs;) {
        if (!notifs[i].queued && notifs[i].expire_ms > 0 && now >= notifs[i].expire_ms) {
            notif_destroy_slot(ctx, i);
            changed = 1;
        } else {
            i++;
        }
    }
    if (changed) {
        notif_layout_windows(ctx);
        ctx->dirty_notify = 1;
    }
}

int notify_next_timeout_ms(uint64_t now) {
    int best = -1;
    for (int i = 0; i < nnotifs; i++) {
        if (notifs[i].queued || notifs[i].expire_ms == 0)
            continue;
        int rem = (notifs[i].expire_ms > now) ? (int) (notifs[i].expire_ms - now) : 0;
        if (best < 0 || rem < best)
            best = rem;
    }
    return best;
}

void notify_render(AshellCtx* ctx) {
    ctx->dirty_notify = 0;
    const as_theme* t = &ctx->theme;

    for (int i = 0; i < nnotifs; i++) {
        NotifItem* n = &notifs[i];
        if (!n->mapped)
            continue;
        cairo_t* cr = n->surf.cr;
        PangoLayout* lo = n->surf.layout;

        as_fill_panel(cr, 0, 0, NOTIF_W, NOTIF_H,
                      t->bg_elevated, t->border_strong, 1.0, t->surface_style);
        as_draw_led_accent(cr, 1, 1, 4, NOTIF_H - 2, t->accent, t->accent_soft, 1);

        as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                     12, 8, NOTIF_W - 20, n->summary, NULL, NULL);
        as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_secondary,
                     12, 30, NOTIF_W - 20, n->body, NULL, NULL);
        as_surface_present(&n->surf);
    }
}

void notify_destroy(AshellCtx* ctx) {
    while (nnotifs > 0)
        notif_destroy_slot(ctx, 0);
}

void notify_push_local(AshellCtx* ctx, const char* app, const char* summary, const char* body) {
    notif_push(ctx, app, 0, summary, body, 0);
}
