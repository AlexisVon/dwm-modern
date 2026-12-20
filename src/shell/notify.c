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
#include <unistd.h>

#include <X11/keysym.h>

#define MAX_NOTIFS 16
#define MAX_HISTORY 32
#define NOTIF_W 300
#define NOTIF_H 64
#define NOTIF_GAP 6

#define CENTER_W 330
#define CENTER_H 380
#define CENTER_HDR_H 30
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
static int center_open = 0;
static int center_modal = 0;
static int center_entered = 0;
static int center_scroll = 0;
static Window center_win = None;
static Window center_prev_focus = None;
static as_surface center_surf;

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
        if (ctx->locked || n->queued || dnd_mode || center_open || vis >= max_visible) {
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
    if (!center_open)
        unread_cnt++;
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
        const char *name = "dwm-shell", *vendor = "dwm-modern", *ver = "0.1.0", *spec = "1.2";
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

void notify_init(AshellCtx* ctx) {
    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = ctx->theme.bg_elevated.pixel;
    swa.event_mask = ExposureMask | ButtonPressMask | KeyPressMask |
                     EnterWindowMask | LeaveWindowMask | FocusChangeMask;
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    center_win = XCreateWindow(ctx->dpy, ctx->root,
                               mr.x + mr.w - CENTER_W, mr.y + bar_height(),
                               CENTER_W, CENTER_H, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    as_surface_init(&center_surf, ctx->dpy, ctx->screen, center_win, CENTER_W, CENTER_H);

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
    if (locked && center_open)
        notify_close_center(ctx);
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

void notify_open_center(AshellCtx* ctx, int modal) {
    if (ctx->locked || center_win == None)
        return;
    if (center_open) {
        notify_close_center(ctx);
        return;
    }

    menu_close(ctx);
    sysmon_close(ctx);
    page_close(ctx);
    center_open = 1;
    center_modal = modal ? 1 : 0;
    center_entered = 0;
    unread_cnt = 0;
    center_scroll = 0;

    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    int bar_bot = (strcmp(as_cfg_get(&ctx->cfg, "bar.position", "top"), "bottom") == 0);
    int x = mr.x + mr.w - CENTER_W;
    if (x < mr.x) x = mr.x;
    int y = bar_bot ? (mr.y + mr.h - bar_height() - CENTER_H) : (mr.y + bar_height());
    XMoveResizeWindow(ctx->dpy, center_win, x, y, CENTER_W, CENTER_H);
    center_prev_focus = shell_save_focus(ctx->dpy);
    XMapRaised(ctx->dpy, center_win);
    XSync(ctx->dpy, False);

    if (center_modal) {
        for (int i = 0; i < 50; i++) {
            if (XGrabKeyboard(ctx->dpy, center_win, True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess)
                break;
            usleep(10000);
        }
        XSetInputFocus(ctx->dpy, center_win, RevertToPointerRoot, CurrentTime);
        for (int i = 0; i < 20; i++) {
            if (XGrabPointer(ctx->dpy, center_win, False, ButtonPressMask,
                             GrabModeAsync, GrabModeAsync, None, None, CurrentTime) == GrabSuccess)
                break;
            usleep(5000);
        }
    } else {
        XSetInputFocus(ctx->dpy, center_win, RevertToPointerRoot, CurrentTime);
    }

    notif_layout_windows(ctx);
    ctx->dirty_bar = 1;
    ctx->dirty_notify = 1;
}

void notify_toggle_center(AshellCtx* ctx) {
    if (center_open)
        notify_close_center(ctx);
    else
        notify_open_center(ctx, 0);
}

void notify_close_center(AshellCtx* ctx) {
    if (!center_open || center_win == None)
        return;
    if (center_modal) {
        XUngrabPointer(ctx->dpy, CurrentTime);
        XUngrabKeyboard(ctx->dpy, CurrentTime);
    }
    center_open = 0;
    center_modal = 0;
    center_entered = 0;
    XUnmapWindow(ctx->dpy, center_win);
    shell_restore_focus(ctx->dpy, center_prev_focus);
    center_prev_focus = None;
    XFlush(ctx->dpy);
    notif_layout_windows(ctx);
    ctx->dirty_notify = 1;
}

int notify_unread_count(void) { return unread_cnt; }
int notify_dnd(void) { return dnd_mode; }

void notify_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    if (center_open && ev->type == Expose && ev->xexpose.window == center_win) {
        if (ev->xexpose.count == 0)
            ctx->dirty_notify = 1;
        return;
    }
    if (center_open && !center_modal) {
        if (ev->type == EnterNotify && ev->xcrossing.window == center_win) {
            center_entered = 1;
            return;
        }
        if (ev->type == LeaveNotify && ev->xcrossing.window == center_win) {
            if (center_entered && ev->xcrossing.mode == NotifyNormal &&
                ev->xcrossing.detail != NotifyInferior)
                notify_close_center(ctx);
            return;
        }
        if (ev->type == FocusOut && ev->xfocus.window == center_win) {
            if (ev->xfocus.mode == NotifyNormal)
                notify_close_center(ctx);
            return;
        }
    }
    if (center_open && ev->type == KeyPress) {
        KeySym ks = XLookupKeysym(&ev->xkey, 0);
        if (ks == XK_Escape) {
            notify_close_center(ctx);
            return;
        }
        if (ks == XK_Up || ks == XK_k) {
            if (center_scroll > 0) {
                center_scroll--;
                ctx->dirty_notify = 1;
            }
            return;
        }
        if (ks == XK_Down || ks == XK_j) {
            if (center_scroll + 1 < nhistory) {
                center_scroll++;
                ctx->dirty_notify = 1;
            }
            return;
        }
        return;
    }
    if (center_open && ev->type == ButtonPress) {
        if (ev->xbutton.window != center_win) {
            notify_close_center(ctx);
            return;
        }
        int x = ev->xbutton.x;
        int y = ev->xbutton.y;
        unsigned int btn = ev->xbutton.button;
        if (x < 0 || y < 0 || x >= CENTER_W || y >= CENTER_H) {
            notify_close_center(ctx);
            return;
        }

        if (btn == Button4) {
            if (center_scroll > 0) {
                center_scroll--;
                ctx->dirty_notify = 1;
            }
            return;
        }
        if (btn == Button5) {
            if (center_scroll + 1 < nhistory) {
                center_scroll++;
                ctx->dirty_notify = 1;
            }
            return;
        }
        if (btn == Button3) {
            notify_toggle_center(ctx);
            return;
        }
        if (btn == Button1) {
            /* Header buttons: [DND] [Clear] */
            if (y < CENTER_HDR_H) {
                if (x >= CENTER_W - 54 && x < CENTER_W - 8) {
                    nhistory = 0;
                    unread_cnt = 0;
                    center_scroll = 0;
                    ctx->dirty_bar = 1;
                    ctx->dirty_notify = 1;
                } else if (x >= CENTER_W - 102 && x < CENTER_W - 60) {
                    dnd_mode = !dnd_mode;
                    ctx->dirty_bar = 1;
                    ctx->dirty_notify = 1;
                }
                return;
            }
            /* Individual history row dismiss button on right */
            int row = (y - CENTER_HDR_H - 6) / (CENTER_ITEM_H + 4);
            int idx = center_scroll + row;
            if (row >= 0 && idx < nhistory && x >= CENTER_W - 28) {
                memmove(&history[idx], &history[idx + 1],
                        (size_t) (nhistory - idx - 1) * sizeof(HistItem));
                nhistory--;
                if (center_scroll > 0 && center_scroll >= nhistory)
                    center_scroll--;
                ctx->dirty_notify = 1;
            }
        }
        return;
    }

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

static void
render_center_drawer(AshellCtx* ctx) {
    cairo_t* cr = center_surf.cr;
    PangoLayout* lo = center_surf.layout;
    const as_theme* t = &ctx->theme;

    as_fill_round_rect(cr, 0, 0, CENTER_W, CENTER_H, 0,
                       t->bg_elevated, t->border_strong, 1.0);

    /* Header bar */
    as_cairo_set_rgb(cr, t->bg_bar);
    cairo_rectangle(cr, 1, 1, CENTER_W - 2, CENTER_HDR_H - 1);
    cairo_fill(cr);
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 1, CENTER_HDR_H - 0.5);
    cairo_line_to(cr, CENTER_W - 1, CENTER_HDR_H - 0.5);
    cairo_stroke(cr);

    char hdr[64];
    snprintf(hdr, sizeof(hdr), "Notifications (%d)", nhistory);
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                 10, 7, 180, hdr, NULL, NULL);

    /* [DND] button */
    as_fill_round_rect(cr, CENTER_W - 102, 5, 42, 20, 0,
                       dnd_mode ? t->warning : t->bg_surface, t->border_subtle, 1.0);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1,
                 dnd_mode ? t->bg_canvas : t->fg_secondary,
                 CENTER_W - 94, 8, 36, "DND", NULL, NULL);

    /* [Clear] button */
    as_fill_round_rect(cr, CENTER_W - 54, 5, 46, 20, 0,
                       t->bg_surface, t->border_subtle, 1.0);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_secondary,
                 CENTER_W - 47, 8, 40, "Clear", NULL, NULL);

    if (nhistory == 0) {
        as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_muted,
                     16, CENTER_HDR_H + 24, CENTER_W - 32, "No notifications", NULL, NULL);
        as_surface_present(&center_surf);
        return;
    }

    int max_vis = (CENTER_H - CENTER_HDR_H - 10) / (CENTER_ITEM_H + 4);
    for (int r = 0; r < max_vis && center_scroll + r < nhistory; r++) {
        HistItem* h = &history[center_scroll + r];
        int ry = CENTER_HDR_H + 6 + r * (CENTER_ITEM_H + 4);
        as_fill_round_rect(cr, 6, ry, CENTER_W - 12, CENTER_ITEM_H, 0,
                           t->bg_surface, t->border_subtle, 1.0);
        as_cairo_set_rgb(cr, t->accent);
        cairo_rectangle(cr, 6, ry, 2, CENTER_ITEM_H);
        cairo_fill(cr);

        char meta[96];
        snprintf(meta, sizeof(meta), "%.48s  %s", h->app, h->time_str);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_muted,
                     14, ry + 5, CENTER_W - 46, meta, NULL, NULL);
        as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                     14, ry + 20, CENTER_W - 42, h->summary, NULL, NULL);
        as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_secondary,
                     14, ry + 38, CENTER_W - 30, h->body, NULL, NULL);
        as_draw_icon(cr, AS_ICON_CLOSE, CENTER_W - 24, ry + 6, 12, t->fg_muted);
    }

    as_surface_present(&center_surf);
}

void notify_render(AshellCtx* ctx) {
    ctx->dirty_notify = 0;
    const as_theme* t = &ctx->theme;

    if (center_open)
        render_center_drawer(ctx);

    for (int i = 0; i < nnotifs; i++) {
        NotifItem* n = &notifs[i];
        if (!n->mapped)
            continue;
        cairo_t* cr = n->surf.cr;
        PangoLayout* lo = n->surf.layout;

        as_fill_round_rect(cr, 0, 0, NOTIF_W, NOTIF_H, 0,
                           t->bg_elevated, t->border_strong, 1.0);
        as_cairo_set_rgb(cr, t->accent);
        cairo_rectangle(cr, 1, 1, 3, NOTIF_H - 2);
        cairo_fill(cr);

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
    as_surface_destroy(&center_surf);
    if (center_win != None) {
        XDestroyWindow(ctx->dpy, center_win);
        center_win = None;
    }
}

void notify_push_local(AshellCtx* ctx, const char* app, const char* summary, const char* body) {
    notif_push(ctx, app, 0, summary, body, 0);
}
