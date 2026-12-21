/* dwm-shell/ime.c - Native fcitx5 kimpanel1/kimpanel2 D-Bus host (org.kde.impanel)
 * providing sharp 0-Alpha integrated candidate UI and live EN/中 bar indicator. */
#include "shell/shell.h"
#include "ui/surface.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define MAX_CANDS 10

static Window ime_win = None;
static as_surface ime_surf;
static int ime_mapped = 0;
static int ime_x = 120, ime_y = 120;
static int ime_vertical = 0;
static char ime_font[256] = "";

static char preedit_text[256] = "";
static char aux_text[256] = "";
static char cand_labels[MAX_CANDS][16];
static char cand_texts[MAX_CANDS][128];
static int ncands = 0;
static int cand_cursor = 0;
static int show_preedit = 0;
static int show_aux = 0;
static int show_lookup = 0;

static uint64_t last_im_poll_ms = 0;
static int got_kimpanel_prop = 0;

static void
update_ime_label_from_str(AshellCtx* ctx, const char* s) {
    if (!s || !s[0])
        return;
    const char* next = NULL;
    if (strcasestr(s, "pinyin") || strcasestr(s, "rime") || strcasestr(s, "shuangpin") ||
        strcasestr(s, "wubi") || strcasestr(s, "zh") || strstr(s, "拼") ||
        strstr(s, "五笔") || strstr(s, "中")) {
        next = "中";
    } else if (strcasestr(s, "keyboard") || strcasestr(s, "english") || strcasestr(s, "us") ||
               strcasestr(s, "en")) {
        next = "EN";
    }
    if (next && strcmp(ctx->ime_label, next) != 0) {
        snprintf(ctx->ime_label, sizeof(ctx->ime_label), "%s", next);
        ctx->dirty_bar = 1;
    }
}

static void
sync_ime_visibility(AshellCtx* ctx) {
    int want = (!ctx->locked) &&
               ((show_lookup && ncands > 0) ||
                (show_preedit && preedit_text[0] != '\0') ||
                (show_aux && aux_text[0] != '\0'));
    if (want) {
        if (!ime_mapped) {
            XMapRaised(ctx->dpy, ime_win);
            ime_mapped = 1;
        }
        ctx->dirty_ime = 1;
    } else if (ime_mapped) {
        XUnmapWindow(ctx->dpy, ime_win);
        ime_mapped = 0;
    }
}

static void
parse_lookup_table(DBusMessage* msg, int has_cursor_arg) {
    DBusMessageIter it, arr;
    ncands = 0;
    cand_cursor = 0;
    if (!dbus_message_iter_init(msg, &it) ||
        dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY)
        return;

    /* 1. labels (as) */
    dbus_message_iter_recurse(&it, &arr);
    int idx = 0;
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING && idx < MAX_CANDS) {
        const char* s = "";
        dbus_message_iter_get_basic(&arr, &s);
        snprintf(cand_labels[idx++], sizeof(cand_labels[0]), "%s", s);
        dbus_message_iter_next(&arr);
    }

    /* 2. texts (as) */
    if (!dbus_message_iter_next(&it) ||
        dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY)
        return;
    dbus_message_iter_recurse(&it, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING && ncands < MAX_CANDS) {
        const char* s = "";
        dbus_message_iter_get_basic(&arr, &s);
        snprintf(cand_texts[ncands++], sizeof(cand_texts[0]), "%s", s);
        dbus_message_iter_next(&arr);
    }

    if (has_cursor_arg) {
        /* Skip attrs(as), has_prev(b), has_next(b) -> cursor(i) */
        if (dbus_message_iter_next(&it) && dbus_message_iter_next(&it) &&
            dbus_message_iter_next(&it) && dbus_message_iter_next(&it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32) {
            int32_t cur = 0;
            dbus_message_iter_get_basic(&it, &cur);
            if (cur >= 0 && cur < ncands)
                cand_cursor = cur;
        }
    }
}

/* Handle kimpanel2 method calls on /org/kde/impanel */
static DBusHandlerResult
impanel_obj_handler(DBusConnection* conn, DBusMessage* msg, void* data) {
    AshellCtx* ctx = (AshellCtx*) data;
    if (dbus_message_is_method_call(msg, "org.kde.impanel2", "SetSpotRect")) {
        int32_t x = 0, y = 0, w = 0, h = 0;
        if (dbus_message_get_args(msg, NULL,
                                  DBUS_TYPE_INT32, &x, DBUS_TYPE_INT32, &y,
                                  DBUS_TYPE_INT32, &w, DBUS_TYPE_INT32, &h,
                                  DBUS_TYPE_INVALID)) {
            ime_x = x;
            ime_y = y + (h > 0 ? h : 20) + 4;
            if (ime_mapped)
                ctx->dirty_ime = 1;
        }
        DBusMessage* reply = dbus_message_new_method_return(msg);
        if (reply) {
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_method_call(msg, "org.kde.impanel2", "SetLookupTable")) {
        parse_lookup_table(msg, 1);
        sync_ime_visibility(ctx);
        DBusMessage* reply = dbus_message_new_method_return(msg);
        if (reply) {
            dbus_connection_send(conn, reply, NULL);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static DBusHandlerResult
kimpanel_filter(DBusConnection* conn, DBusMessage* msg, void* data) {
    (void) conn;
    AshellCtx* ctx = (AshellCtx*) data;
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    const char* iface = dbus_message_get_interface(msg);
    if (!iface || strcmp(iface, "org.kde.kimpanel.inputmethod") != 0)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    const char* member = dbus_message_get_member(msg);
    if (!member)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    if (strcmp(member, "UpdateSpotLocation") == 0) {
        int32_t x = 0, y = 0;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_INT32, &x,
                                  DBUS_TYPE_INT32, &y, DBUS_TYPE_INVALID)) {
            ime_x = x;
            ime_y = y + 22;
            if (ime_mapped)
                ctx->dirty_ime = 1;
        }
    } else if (strcmp(member, "UpdatePreeditText") == 0) {
        const char* text = "";
        const char* attr = "";
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &text,
                                  DBUS_TYPE_STRING, &attr, DBUS_TYPE_INVALID) ||
            dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID)) {
            snprintf(preedit_text, sizeof(preedit_text), "%s", text);
            sync_ime_visibility(ctx);
        }
    } else if (strcmp(member, "UpdateAux") == 0) {
        const char* text = "";
        const char* attr = "";
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &text,
                                  DBUS_TYPE_STRING, &attr, DBUS_TYPE_INVALID) ||
            dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID)) {
            snprintf(aux_text, sizeof(aux_text), "%s", text);
            sync_ime_visibility(ctx);
        }
    } else if (strcmp(member, "ShowPreedit") == 0) {
        dbus_bool_t show = FALSE;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_BOOLEAN, &show, DBUS_TYPE_INVALID)) {
            show_preedit = show ? 1 : 0;
            sync_ime_visibility(ctx);
        }
    } else if (strcmp(member, "ShowAux") == 0) {
        dbus_bool_t show = FALSE;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_BOOLEAN, &show, DBUS_TYPE_INVALID)) {
            show_aux = show ? 1 : 0;
            sync_ime_visibility(ctx);
        }
    } else if (strcmp(member, "ShowLookupTable") == 0) {
        dbus_bool_t show = FALSE;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_BOOLEAN, &show, DBUS_TYPE_INVALID)) {
            show_lookup = show ? 1 : 0;
            sync_ime_visibility(ctx);
        }
    } else if (strcmp(member, "UpdateLookupTable") == 0) {
        parse_lookup_table(msg, 0);
        sync_ime_visibility(ctx);
    } else if (strcmp(member, "UpdateProperty") == 0) {
        const char* prop = "";
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID)) {
            if (strncmp(prop, "/Fcitx/im", 9) == 0 || strstr(prop, ":fcitx-")) {
                got_kimpanel_prop = 1;
                update_ime_label_from_str(ctx, prop);
            }
        }
    } else if (strcmp(member, "RegisterProperties") == 0) {
        DBusMessageIter it, arr;
        if (dbus_message_iter_init(msg, &it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
                const char* prop = "";
                dbus_message_iter_get_basic(&arr, &prop);
                if (strncmp(prop, "/Fcitx/im", 9) == 0 || strstr(prop, ":fcitx-")) {
                    got_kimpanel_prop = 1;
                    update_ime_label_from_str(ctx, prop);
                }
                dbus_message_iter_next(&arr);
            }
        }
    }
    return DBUS_HANDLER_RESULT_HANDLED;
}

static void
emit_panel_created(DBusConnection* conn) {
    DBusMessage* sig1 = dbus_message_new_signal("/org/kde/impanel", "org.kde.impanel", "PanelCreated");
    if (sig1) {
        dbus_connection_send(conn, sig1, NULL);
        dbus_message_unref(sig1);
    }
    DBusMessage* sig2 = dbus_message_new_signal("/org/kde/impanel", "org.kde.impanel2", "PanelCreated2");
    if (sig2) {
        dbus_connection_send(conn, sig2, NULL);
        dbus_message_unref(sig2);
    }
    dbus_connection_flush(conn);
}

/* Fallback query via org.fcitx.Fcitx5 Controller1 when kimpanel property hasn't fired yet */
static void
poll_fcitx5_current_im(AshellCtx* ctx) {
    if (!ctx->dbus)
        return;
    DBusMessage* msg = dbus_message_new_method_call(
        "org.fcitx.Fcitx5", "/controller", "org.fcitx.Fcitx.Controller1", "CurrentInputMethod");
    if (!msg)
        return;
    DBusError err;
    dbus_error_init(&err);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(ctx->dbus, msg, 40, &err);
    dbus_message_unref(msg);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        return;
    }
    if (reply) {
        const char* im = "";
        if (dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &im, DBUS_TYPE_INVALID))
            update_ime_label_from_str(ctx, im);
        dbus_message_unref(reply);
    }
}

void ime_init(AshellCtx* ctx) {
    ime_reload(ctx);

    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = ctx->theme.bg_elevated.pixel;
    swa.event_mask = ExposureMask;
    ime_win = XCreateWindow(ctx->dpy, ctx->root, ime_x, ime_y, 260, 52, 0,
                            CopyFromParent, InputOutput, CopyFromParent,
                            CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    as_surface_init(&ime_surf, ctx->dpy, ctx->screen, ime_win, 260, 52);

    if (ctx->dbus) {
        static const DBusObjectPathVTable vt = {
            .unregister_function = NULL,
            .message_function = impanel_obj_handler,
        };
        dbus_connection_register_object_path(ctx->dbus, "/org/kde/impanel", &vt, ctx);
        dbus_bus_request_name(ctx->dbus, "org.kde.impanel",
                              DBUS_NAME_FLAG_REPLACE_EXISTING, NULL);
        dbus_bus_add_match(ctx->dbus,
                           "type='signal',interface='org.kde.kimpanel.inputmethod'", NULL);
        dbus_connection_add_filter(ctx->dbus, kimpanel_filter, ctx, NULL);
        emit_panel_created(ctx->dbus);
        poll_fcitx5_current_im(ctx);
    }
}

void ime_reload(AshellCtx* ctx) {
    const char* ori = as_cfg_get(&ctx->cfg, "ime.orientation", "horizontal");
    ime_vertical = (strcmp(ori, "vertical") == 0);
    const char* f = as_cfg_get(&ctx->cfg, "ime.font", "");
    if (f && f[0]) {
        snprintf(ime_font, sizeof(ime_font), "%s", f);
    } else {
        snprintf(ime_font, sizeof(ime_font),
                 "%s, Noto Sans CJK SC, Noto Sans CJK TC, WenQuanYi Micro Hei, WenQuanYi Zen Hei, Source Han Sans SC, sans-serif",
                 ctx->theme.font_ui);
    }
    ctx->dirty_ime = 1;
}

void ime_tick(AshellCtx* ctx, uint64_t now) {
    if (!ctx->dbus || got_kimpanel_prop)
        return;
    if (now - last_im_poll_ms >= 1000) {
        last_im_poll_ms = now;
        poll_fcitx5_current_im(ctx);
    }
}

void ime_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    if (ev->type == Expose && ev->xexpose.window == ime_win && ev->xexpose.count == 0)
        ctx->dirty_ime = 1;
}

void ime_render(AshellCtx* ctx) {
    ctx->dirty_ime = 0;
    if (!ime_mapped)
        return;

    const as_theme* t = &ctx->theme;
    PangoLayout* lo = ime_surf.layout;

    int pw = 0, aw = 0, hh = 0;
    const char* fnt = ime_font[0] ? ime_font : t->font_ui;
    if (preedit_text[0])
        as_measure_text(lo, fnt, t->font_sm, 1, preedit_text, &pw, &hh);
    if (aux_text[0])
        as_measure_text(lo, fnt, t->font_sm, 0, aux_text, &aw, &hh);
    int hw = pw + ((preedit_text[0] && aux_text[0]) ? 12 : 0) + aw;

    int w = hw + 20;
    int h = (preedit_text[0] || aux_text[0]) ? 24 : 4;
    if (ncands > 0) {
        if (ime_vertical) {
            for (int i = 0; i < ncands; i++) {
                char row[160];
                snprintf(row, sizeof(row), "%.15s %.127s", cand_labels[i], cand_texts[i]);
                int rw = 0;
                as_measure_text(lo, fnt, t->font_sm, i == cand_cursor, row, &rw, NULL);
                if (rw + 24 > w) w = rw + 24;
            }
            h += ncands * 22 + 6;
        } else {
            int cw = 12;
            for (int i = 0; i < ncands; i++) {
                char item[160];
                snprintf(item, sizeof(item), "%.15s%.127s", cand_labels[i], cand_texts[i]);
                int iw = 0;
                as_measure_text(lo, fnt, t->font_sm, i == cand_cursor, item, &iw, NULL);
                cw += iw + 14;
            }
            if (cw > w) w = cw;
            h += 26;
        }
    }
    if (w < 120) w = 120;
    if (w > 640) w = 640;
    if (h < 28) h = 28;

    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    int x = ime_x;
    int y = ime_y;
    if (x + w > mr.x + mr.w - 4) x = mr.x + mr.w - w - 4;
    if (x < mr.x + 4) x = mr.x + 4;
    if (y + h > mr.y + mr.h - 4) y = ime_y - h - 28;
    if (y < mr.y + bar_height() + 2) y = mr.y + bar_height() + 2;

    XMoveResizeWindow(ctx->dpy, ime_win, x, y, (unsigned int) w, (unsigned int) h);
    as_surface_resize(&ime_surf, w, h);

    cairo_t* cr = ime_surf.cr;
    lo = ime_surf.layout;

    as_fill_panel(cr, 0, 0, w, h, t->bg_elevated, t->border_strong, 1.0, t->surface_style);

    int cy = 4;
    if (preedit_text[0] || aux_text[0]) {
        int hx = 8;
        if (preedit_text[0]) {
            as_draw_text(cr, lo, fnt, t->font_sm, 1, t->brand,
                         hx, cy, w - 16, preedit_text, NULL, NULL);
            hx += pw + 12;
        }
        if (aux_text[0] && hx < w - 12) {
            as_draw_text(cr, lo, fnt, t->font_sm, 0, t->fg_secondary,
                         hx, cy, w - hx - 8, aux_text, NULL, NULL);
        }
        cy += 20;
        if (ncands > 0) {
            as_cairo_set_rgb(cr, t->border_subtle);
            cairo_set_line_width(cr, 1.0);
            cairo_move_to(cr, 1, cy - 1.5);
            cairo_line_to(cr, w - 1, cy - 1.5);
            cairo_stroke(cr);
        }
    }

    if (ncands > 0) {
        if (ime_vertical) {
            for (int i = 0; i < ncands; i++) {
                int sel = (i == cand_cursor);
                if (sel) {
                    as_fill_inner_shape(cr, 3, cy, w - 6, 20, t->inner_radius, t->inner_shape,
                                        t->accent_soft, t->accent, 1.0);
                }
                char row[160];
                snprintf(row, sizeof(row), "%.15s %.127s", cand_labels[i], cand_texts[i]);
                as_draw_text(cr, lo, fnt, t->font_sm, sel,
                             sel ? t->fg_primary : t->fg_secondary,
                             8, cy + 2, w - 16, row, NULL, NULL);
                cy += 22;
            }
        } else {
            int cx = 6;
            for (int i = 0; i < ncands && cx < w - 10; i++) {
                int sel = (i == cand_cursor);
                char item[160];
                snprintf(item, sizeof(item), "%.15s%.127s", cand_labels[i], cand_texts[i]);
                int iw = 0, ih = 0;
                as_measure_text(lo, fnt, t->font_sm, sel, item, &iw, &ih);
                if (sel) {
                    as_fill_inner_shape(cr, cx - 2, cy + 1, iw + 8, 20, t->inner_radius, t->inner_shape,
                                        t->accent_soft, t->accent, 1.0);
                }
                as_draw_text(cr, lo, fnt, t->font_sm, sel,
                             sel ? t->fg_primary : t->fg_secondary,
                             cx + 2, cy + 3, 0, item, NULL, NULL);
                cx += iw + 12;
            }
        }
    }
    as_surface_present(&ime_surf);
}

void ime_destroy(AshellCtx* ctx) {
    as_surface_destroy(&ime_surf);
    if (ime_win != None) {
        XDestroyWindow(ctx->dpy, ime_win);
        ime_win = None;
    }
}
