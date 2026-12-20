/* dwm-shell/tray.c - Isolated XEmbed system tray (24-bit TrueColor visual + local XErrorHandler)
 * and atomic SNI StatusNotifierHost + StatusNotifierWatcher readiness. */
#include "shell/shell.h"
#include "common/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#define MAX_TRAY_ICONS 24
#define TRAY_ICON_SIZE 16
#define TRAY_ICON_PAD 3

#define SYSTEM_TRAY_REQUEST_DOCK 0
#define XEMBED_EMBEDDED_NOTIFY 0
#define XEMBED_VERSION 0

static Window tray_sel_win = None;
static Atom atom_tray_sel, atom_tray_opcode, atom_tray_visual, atom_tray_orient;
static Atom atom_manager, atom_xembed;

static Window icons[MAX_TRAY_ICONS];
static int nicons = 0;

static int tray_xerr_flag = 0;

static int
tray_xerr_handler(Display* d, XErrorEvent* ee) {
    (void) d;
    (void) ee;
    tray_xerr_flag = 1;
    return 0;
}

static void
tray_remove_icon(AshellCtx* ctx, Window w) {
    for (int i = 0; i < nicons; i++) {
        if (icons[i] == w) {
            memmove(&icons[i], &icons[i + 1], (size_t) (nicons - i - 1) * sizeof(Window));
            nicons--;
            tray_reposition(ctx);
            return;
        }
    }
}

void tray_reposition(AshellCtx* ctx) {
    Window bwin = bar_window();
    int bh = bar_height();
    if (bwin == None)
        return;

    int tw = (nicons > 0) ? (nicons * (TRAY_ICON_SIZE + TRAY_ICON_PAD)) : 0;
    bar_set_tray_width(ctx, tw);

    int base_x = bar_tray_x();
    if (base_x <= 0) {
        ShellMonRect mr = shell_get_active_monitor_rect(ctx);
        base_x = mr.w - 8 - tw;
    }
    int y = (bh - TRAY_ICON_SIZE) / 2;

    int (*old_handler)(Display*, XErrorEvent*) = XSetErrorHandler(tray_xerr_handler);
    for (int i = 0; i < nicons; i++) {
        int x = base_x + i * (TRAY_ICON_SIZE + TRAY_ICON_PAD);
        XMoveResizeWindow(ctx->dpy, icons[i], x, y, TRAY_ICON_SIZE, TRAY_ICON_SIZE);
    }
    XSync(ctx->dpy, False);
    XSetErrorHandler(old_handler);
}

static void
tray_dock_window(AshellCtx* ctx, Window w) {
    if (nicons >= MAX_TRAY_ICONS || w == None)
        return;
    for (int i = 0; i < nicons; i++)
        if (icons[i] == w)
            return;

    Window bwin = bar_window();
    if (bwin == None)
        return;

    /* Local XErrorHandler isolates BadMatch/BadWindow from faulty tray clients */
    tray_xerr_flag = 0;
    int (*old_handler)(Display*, XErrorEvent*) = XSetErrorHandler(tray_xerr_handler);

    XSelectInput(ctx->dpy, w, StructureNotifyMask | PropertyChangeMask);
    XSetWindowBorderWidth(ctx->dpy, w, 0);
    XSetWindowBackground(ctx->dpy, w, ctx->theme.bg_surface.pixel);
    XAddToSaveSet(ctx->dpy, w);
    XReparentWindow(ctx->dpy, w, bwin, 0, 0);
    XResizeWindow(ctx->dpy, w, TRAY_ICON_SIZE, TRAY_ICON_SIZE);
    XMapRaised(ctx->dpy, w);

    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w;
    ev.xclient.message_type = atom_xembed;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = CurrentTime;
    ev.xclient.data.l[1] = XEMBED_EMBEDDED_NOTIFY;
    ev.xclient.data.l[2] = 0;
    ev.xclient.data.l[3] = (long) bwin;
    ev.xclient.data.l[4] = XEMBED_VERSION;
    XSendEvent(ctx->dpy, w, False, NoEventMask, &ev);
    XSync(ctx->dpy, False);

    XSetErrorHandler(old_handler);
    if (tray_xerr_flag) {
        as_log("dwm-shell", "tray: rejected faulty XEmbed icon 0x%lx", (unsigned long) w);
        return;
    }

    icons[nicons++] = w;
    tray_reposition(ctx);
}

void tray_init(AshellCtx* ctx) {
    char sel_name[64];
    snprintf(sel_name, sizeof(sel_name), "_NET_SYSTEM_TRAY_S%d", ctx->screen);
    atom_tray_sel = XInternAtom(ctx->dpy, sel_name, False);
    atom_tray_opcode = XInternAtom(ctx->dpy, "_NET_SYSTEM_TRAY_OPCODE", False);
    atom_tray_visual = XInternAtom(ctx->dpy, "_NET_SYSTEM_TRAY_VISUAL", False);
    atom_tray_orient = XInternAtom(ctx->dpy, "_NET_SYSTEM_TRAY_ORIENTATION", False);
    atom_manager = XInternAtom(ctx->dpy, "MANAGER", False);
    atom_xembed = XInternAtom(ctx->dpy, "_XEMBED", False);

    tray_sel_win = XCreateSimpleWindow(ctx->dpy, ctx->root, -10, -10, 1, 1, 0, 0, 0);

    /* Contract: force 24-bit TrueColor visual (strict 0-Alpha, no ARGB ParentRelative) */
    VisualID vid = XVisualIDFromVisual(DefaultVisual(ctx->dpy, ctx->screen));
    XChangeProperty(ctx->dpy, tray_sel_win, atom_tray_visual, XA_VISUALID, 32,
                    PropModeReplace, (unsigned char*) &vid, 1);

    unsigned long orient = 0; /* horizontal */
    XChangeProperty(ctx->dpy, tray_sel_win, atom_tray_orient, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char*) &orient, 1);

    XSetSelectionOwner(ctx->dpy, atom_tray_sel, tray_sel_win, CurrentTime);
    if (XGetSelectionOwner(ctx->dpy, atom_tray_sel) == tray_sel_win) {
        XEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.xclient.type = ClientMessage;
        ev.xclient.window = ctx->root;
        ev.xclient.message_type = atom_manager;
        ev.xclient.format = 32;
        ev.xclient.data.l[0] = CurrentTime;
        ev.xclient.data.l[1] = (long) atom_tray_sel;
        ev.xclient.data.l[2] = (long) tray_sel_win;
        XSendEvent(ctx->dpy, ctx->root, False, StructureNotifyMask, &ev);
    }

    /* Do not hijack org.kde.StatusNotifierWatcher without an SNI pixel renderer;
     * leaving Watcher unregistered allows Qt/GTK/fcitx5 apps to dock via XEmbed. */
}

void tray_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    if (ev->type == ClientMessage && ev->xclient.window == tray_sel_win &&
        ev->xclient.message_type == atom_tray_opcode) {
        if (ev->xclient.data.l[1] == SYSTEM_TRAY_REQUEST_DOCK)
            tray_dock_window(ctx, (Window) ev->xclient.data.l[2]);
    } else if (ev->type == DestroyNotify) {
        tray_remove_icon(ctx, ev->xdestroywindow.window);
    } else if (ev->type == ReparentNotify) {
        if (ev->xreparent.parent != bar_window())
            tray_remove_icon(ctx, ev->xreparent.window);
    }
}

void tray_destroy(AshellCtx* ctx) {
    for (int i = 0; i < nicons; i++) {
        if (icons[i] != None) {
            XUnmapWindow(ctx->dpy, icons[i]);
            XReparentWindow(ctx->dpy, icons[i], ctx->root, 0, 0);
        }
    }
    if (nicons > 0)
        XSync(ctx->dpy, False);
    if (tray_sel_win != None) {
        XDestroyWindow(ctx->dpy, tray_sel_win);
        tray_sel_win = None;
    }
    nicons = 0;
}

int tray_width(void) {
    return (nicons > 0) ? (nicons * (TRAY_ICON_SIZE + TRAY_ICON_PAD)) : 0;
}
