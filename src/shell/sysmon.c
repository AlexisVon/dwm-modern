/* dwm-shell/sysmon.c - On-demand sharp 0-Alpha system monitor popup drawer.
 * Collects CPU/Net history from zero ONLY while open; caps height with smooth scrolling
 * for CPU graph, Network up/down graph, RAM progress bar, and all mounted disk progress bars. */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/util.h"
#include "ui/surface.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <X11/keysym.h>

#define SYSMON_W 320
#define SYSMON_MAX_H 400
#define SYSMON_HDR_H 28
#define MAX_HIST 60
#define MAX_DISKS 24

typedef struct {
    char dev[64];
    char mount[96];
    double used_gb;
    double total_gb;
    int pct;
} DiskEntry;

static Window sm_win = None;
static Window sm_prev_focus = None;
static as_surface sm_surf;
static int sm_open = 0;
static int sm_modal = 0;
static int sm_entered = 0;
static int sm_scroll = 0;
static int sm_content_h = 0;
static uint64_t sm_last_ms = 0;

/* Live telemetry (reset to zero every time popup opens) */
static int cpu_hist[MAX_HIST];
static double net_rx_hist[MAX_HIST];
static double net_tx_hist[MAX_HIST];
static int nhist = 0;

static unsigned long long prev_cpu_tot = 0, prev_cpu_idl = 0;
static unsigned long long prev_rx = 0, prev_tx = 0;
static int has_prev_cpu = 0, has_prev_net = 0;

static int cur_cpu_pct = 0;
static double cur_rx_kbs = 0.0, cur_tx_kbs = 0.0;
static double ram_used_gb = 0.0, ram_total_gb = 0.0;
static int ram_pct = 0;

static DiskEntry disks[MAX_DISKS];
static int ndisks = 0;

static void
format_rate(double kbs, char* out, size_t cap) {
    if (kbs >= 1024.0)
        snprintf(out, cap, "%.1fM/s", kbs / 1024.0);
    else
        snprintf(out, cap, "%.0fK/s", kbs);
}

static void
sample_disks(void) {
    ndisks = 0;
    FILE* fp = fopen("/proc/mounts", "r");
    if (!fp)
        return;

    char line[512];
    while (fgets(line, sizeof(line), fp) && ndisks < MAX_DISKS) {
        char dev[128], mnt[192], fstype[64];
        if (sscanf(line, "%127s %191s %63s", dev, mnt, fstype) != 3)
            continue;
        /* Only real block devices or network mounts (skip pseudo fs like proc/sys/tmpfs) */
        if (strncmp(dev, "/dev/", 5) != 0 && strcmp(fstype, "cifs") != 0 && strcmp(fstype, "nfs") != 0)
            continue;
        if (strncmp(mnt, "/boot", 5) == 0 || strncmp(mnt, "/run", 4) == 0 ||
            strncmp(mnt, "/snap", 5) == 0)
            continue;

        int dup = 0;
        for (int i = 0; i < ndisks; i++) {
            if (strcmp(disks[i].dev, dev) == 0 || strcmp(disks[i].mount, mnt) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup)
            continue;

        struct statvfs stv;
        if (statvfs(mnt, &stv) != 0 || stv.f_blocks == 0)
            continue;

        double total = (double) stv.f_blocks * (double) stv.f_frsize / (1024.0 * 1024.0 * 1024.0);
        double avail = (double) stv.f_bavail * (double) stv.f_frsize / (1024.0 * 1024.0 * 1024.0);
        if (total < 0.1)
            continue;

        DiskEntry* d = &disks[ndisks++];
        snprintf(d->dev, sizeof(d->dev), "%.63s", dev);
        snprintf(d->mount, sizeof(d->mount), "%.95s", mnt);
        d->total_gb = total;
        d->used_gb = total - avail;
        if (d->used_gb < 0.0) d->used_gb = 0.0;
        d->pct = (int) ((d->used_gb * 100.0) / total + 0.5);
        if (d->pct > 100) d->pct = 100;
    }
    fclose(fp);
}

static void
sample_all(void) {
    /* CPU */
    FILE* fp = fopen("/proc/stat", "r");
    if (fp) {
        unsigned long long u = 0, n = 0, s = 0, id = 0, io = 0, irq = 0, sirq = 0;
        if (fscanf(fp, "cpu %llu %llu %llu %llu %llu %llu %llu",
                   &u, &n, &s, &id, &io, &irq, &sirq) >= 4) {
            unsigned long long idle = id + io;
            unsigned long long total = u + n + s + idle + irq + sirq;
            if (has_prev_cpu && total > prev_cpu_tot) {
                unsigned long long dt = total - prev_cpu_tot;
                unsigned long long di = idle - prev_cpu_idl;
                cur_cpu_pct = (int) (100ULL * (dt - di) / dt);
            }
            prev_cpu_tot = total;
            prev_cpu_idl = idle;
            has_prev_cpu = 1;
        }
        fclose(fp);
    }

    /* Network */
    fp = fopen("/proc/net/dev", "r");
    if (fp) {
        char line[256];
        unsigned long long rx = 0, tx = 0;
        int ln = 0;
        while (fgets(line, sizeof(line), fp)) {
            if (++ln <= 2) continue;
            char* colon = strchr(line, ':');
            if (!colon) continue;
            *colon = '\0';
            char* iface = line;
            while (*iface && isspace((unsigned char) *iface)) iface++;
            if (strcmp(iface, "lo") == 0) continue;
            unsigned long long rbytes = 0, tbytes = 0, d = 0;
            if (sscanf(colon + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu",
                       &rbytes, &d, &d, &d, &d, &d, &d, &d, &tbytes) >= 9) {
                rx += rbytes;
                tx += tbytes;
            }
        }
        fclose(fp);
        if (has_prev_net) {
            cur_rx_kbs = (double) (rx >= prev_rx ? rx - prev_rx : 0) / 1024.0;
            cur_tx_kbs = (double) (tx >= prev_tx ? tx - prev_tx : 0) / 1024.0;
        }
        prev_rx = rx;
        prev_tx = tx;
        has_prev_net = 1;
    }

    /* Push history point */
    if (nhist < MAX_HIST) {
        cpu_hist[nhist] = cur_cpu_pct;
        net_rx_hist[nhist] = cur_rx_kbs;
        net_tx_hist[nhist] = cur_tx_kbs;
        nhist++;
    } else {
        memmove(cpu_hist, cpu_hist + 1, (MAX_HIST - 1) * sizeof(int));
        memmove(net_rx_hist, net_rx_hist + 1, (MAX_HIST - 1) * sizeof(double));
        memmove(net_tx_hist, net_tx_hist + 1, (MAX_HIST - 1) * sizeof(double));
        cpu_hist[MAX_HIST - 1] = cur_cpu_pct;
        net_rx_hist[MAX_HIST - 1] = cur_rx_kbs;
        net_tx_hist[MAX_HIST - 1] = cur_tx_kbs;
    }

    /* RAM */
    fp = fopen("/proc/meminfo", "r");
    if (fp) {
        unsigned long long mtot = 0, mavail = 0;
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "MemTotal:", 9) == 0)
                sscanf(line + 9, "%llu", &mtot);
            else if (strncmp(line, "MemAvailable:", 13) == 0)
                sscanf(line + 13, "%llu", &mavail);
        }
        fclose(fp);
        if (mtot > 0) {
            ram_total_gb = (double) mtot / (1024.0 * 1024.0);
            ram_used_gb = (double) (mtot - mavail) / (1024.0 * 1024.0);
            ram_pct = (int) (100ULL * (mtot - mavail) / mtot);
        }
    }

    sample_disks();
}

static void
reset_collection(void) {
    nhist = 0;
    has_prev_cpu = 0;
    has_prev_net = 0;
    cur_cpu_pct = 0;
    cur_rx_kbs = 0.0;
    cur_tx_kbs = 0.0;
    sm_scroll = 0;
    memset(cpu_hist, 0, sizeof(cpu_hist));
    memset(net_rx_hist, 0, sizeof(net_rx_hist));
    memset(net_tx_hist, 0, sizeof(net_tx_hist));
}

static int
compute_content_height(void) {
    /* CPU graph (84) + Net graph (84) + RAM bar (44) + Disks header (20) + disks * 34 + pad */
    return 84 + 84 + 44 + 20 + (ndisks > 0 ? ndisks * 34 : 24) + 12;
}

void sysmon_init(AshellCtx* ctx) {
    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = ctx->theme.bg_elevated.pixel;
    swa.event_mask = ExposureMask | ButtonPressMask | KeyPressMask |
                     EnterWindowMask | LeaveWindowMask | FocusChangeMask;
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    sm_win = XCreateWindow(ctx->dpy, ctx->root,
                           mr.x + mr.w - SYSMON_W, mr.y + bar_height(),
                           SYSMON_W, SYSMON_MAX_H, 0,
                           CopyFromParent, InputOutput, CopyFromParent,
                           CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    as_surface_init(&sm_surf, ctx->dpy, ctx->screen, sm_win, SYSMON_W, SYSMON_MAX_H);
}

void sysmon_open(AshellCtx* ctx, int modal) {
    if (ctx->locked || sm_win == None)
        return;
    if (sm_open) {
        sysmon_close(ctx);
        return;
    }

    menu_close(ctx);
    notify_close_center(ctx);
    page_close(ctx);
    reset_collection();
    sample_all();
    sm_open = 1;
    sm_modal = modal ? 1 : 0;
    sm_entered = 0;
    sm_last_ms = as_now_ms();
    sm_content_h = compute_content_height();
    int win_h = SYSMON_HDR_H + sm_content_h;
    if (win_h > SYSMON_MAX_H) win_h = SYSMON_MAX_H;

    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    int bar_bot = (strcmp(as_cfg_get(&ctx->cfg, "bar.position", "top"), "bottom") == 0);
    int x = mr.x + mr.w - SYSMON_W;
    if (x < mr.x) x = mr.x;
    int y = bar_bot ? (mr.y + mr.h - bar_height() - win_h) : (mr.y + bar_height());
    XMoveResizeWindow(ctx->dpy, sm_win, x, y, SYSMON_W, (unsigned int) win_h);
    as_surface_resize(&sm_surf, SYSMON_W, win_h);
    sm_prev_focus = shell_save_focus(ctx->dpy);
    XMapRaised(ctx->dpy, sm_win);
    XSync(ctx->dpy, False);

    if (sm_modal) {
        for (int i = 0; i < 50; i++) {
            if (XGrabKeyboard(ctx->dpy, sm_win, True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess)
                break;
            usleep(10000);
        }
        XSetInputFocus(ctx->dpy, sm_win, RevertToPointerRoot, CurrentTime);
        for (int i = 0; i < 20; i++) {
            if (XGrabPointer(ctx->dpy, sm_win, False, ButtonPressMask,
                             GrabModeAsync, GrabModeAsync, None, None, CurrentTime) == GrabSuccess)
                break;
            usleep(5000);
        }
    } else {
        XSetInputFocus(ctx->dpy, sm_win, RevertToPointerRoot, CurrentTime);
    }
    ctx->dirty_sysmon = 1;
}

void sysmon_toggle(AshellCtx* ctx) {
    if (sm_open)
        sysmon_close(ctx);
    else
        sysmon_open(ctx, 0);
}

void sysmon_close(AshellCtx* ctx) {
    if (!sm_open)
        return;
    if (sm_modal) {
        XUngrabPointer(ctx->dpy, CurrentTime);
        XUngrabKeyboard(ctx->dpy, CurrentTime);
    }
    sm_open = 0;
    sm_modal = 0;
    sm_entered = 0;
    XUnmapWindow(ctx->dpy, sm_win);
    shell_restore_focus(ctx->dpy, sm_prev_focus);
    sm_prev_focus = None;
    XFlush(ctx->dpy);
    reset_collection();
}

void sysmon_tick(AshellCtx* ctx, uint64_t now) {
    if (!sm_open)
        return;
    if (now - sm_last_ms >= 1000) {
        sm_last_ms = now;
        sample_all();
        sm_content_h = compute_content_height();
        ctx->dirty_sysmon = 1;
    }
}

void sysmon_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    if (!sm_open)
        return;
    if (ev->type == Expose && ev->xexpose.window == sm_win) {
        if (ev->xexpose.count == 0)
            ctx->dirty_sysmon = 1;
        return;
    }
    if (!sm_modal) {
        if (ev->type == EnterNotify && ev->xcrossing.window == sm_win) {
            sm_entered = 1;
            return;
        }
        if (ev->type == LeaveNotify && ev->xcrossing.window == sm_win) {
            if (sm_entered && ev->xcrossing.mode == NotifyNormal &&
                ev->xcrossing.detail != NotifyInferior)
                sysmon_close(ctx);
            return;
        }
        if (ev->type == FocusOut && ev->xfocus.window == sm_win) {
            if (ev->xfocus.mode == NotifyNormal)
                sysmon_close(ctx);
            return;
        }
    }
    if (ev->type == KeyPress) {
        KeySym ks = XLookupKeysym(&ev->xkey, 0);
        int view_h = sm_surf.h - SYSMON_HDR_H;
        int max_scroll = sm_content_h > view_h ? (sm_content_h - view_h) : 0;
        if (ks == XK_Escape) {
            sysmon_close(ctx);
            return;
        }
        if (ks == XK_Up || ks == XK_k) {
            sm_scroll -= 24;
            if (sm_scroll < 0) sm_scroll = 0;
            ctx->dirty_sysmon = 1;
            return;
        }
        if (ks == XK_Down || ks == XK_j) {
            sm_scroll += 24;
            if (sm_scroll > max_scroll) sm_scroll = max_scroll;
            ctx->dirty_sysmon = 1;
            return;
        }
        return;
    }
    if (ev->type == ButtonPress) {
        if (ev->xbutton.window != sm_win) {
            sysmon_close(ctx);
            return;
        }
        int x = ev->xbutton.x;
        int y = ev->xbutton.y;
        unsigned int btn = ev->xbutton.button;
        if (x < 0 || y < 0 || x >= sm_surf.w || y >= sm_surf.h) {
            sysmon_close(ctx);
            return;
        }
        int view_h = sm_surf.h - SYSMON_HDR_H;
        int max_scroll = sm_content_h > view_h ? (sm_content_h - view_h) : 0;

        if (btn == Button4) {
            sm_scroll -= 24;
            if (sm_scroll < 0) sm_scroll = 0;
            ctx->dirty_sysmon = 1;
            return;
        }
        if (btn == Button5) {
            sm_scroll += 24;
            if (sm_scroll > max_scroll) sm_scroll = max_scroll;
            ctx->dirty_sysmon = 1;
            return;
        }
        if (btn == Button3) {
            sysmon_close(ctx);
            return;
        }
    }
}

static void
draw_bar_progress(cairo_t* cr, int x, int y, int w, int h, int pct,
                  as_rgb fill_col, const as_theme* t) {
    as_fill_round_rect(cr, x, y, w, h, 0, t->bg_canvas, t->border_subtle, 1.0);
    int fw = ((w - 2) * pct) / 100;
    if (fw > 0) {
        as_cairo_set_rgb(cr, fill_col);
        cairo_rectangle(cr, x + 1, y + 1, fw, h - 2);
        cairo_fill(cr);
    }
}

void sysmon_render(AshellCtx* ctx) {
    ctx->dirty_sysmon = 0;
    if (!sm_open || sm_win == None)
        return;

    cairo_t* cr = sm_surf.cr;
    PangoLayout* lo = sm_surf.layout;
    const as_theme* t = &ctx->theme;
    int w = sm_surf.w;
    int h = sm_surf.h;

    as_fill_round_rect(cr, 0, 0, w, h, 0, t->bg_elevated, t->border_strong, 1.0);

    /* Header */
    as_cairo_set_rgb(cr, t->bg_bar);
    cairo_rectangle(cr, 1, 1, w - 2, SYSMON_HDR_H - 1);
    cairo_fill(cr);
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 1, SYSMON_HDR_H - 0.5);
    cairo_line_to(cr, w - 1, SYSMON_HDR_H - 0.5);
    cairo_stroke(cr);

    as_draw_icon(cr, AS_ICON_MONITOR, 8, 7, 14, t->brand);
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                 26, 6, 180, "System Status", NULL, NULL);

    /* Clip scrollable content area */
    int view_h = h - SYSMON_HDR_H - 2;
    cairo_save(cr);
    cairo_rectangle(cr, 1, SYSMON_HDR_H, w - 2, view_h);
    cairo_clip(cr);

    int pad = 10;
    int cw = w - pad * 2 - 4;
    int y = SYSMON_HDR_H + 8 - sm_scroll;

    /* 1. CPU Graph */
    char lbl[96];
    snprintf(lbl, sizeof(lbl), "CPU  %d%%", cur_cpu_pct);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->fg_primary, pad, y, cw, lbl, NULL, NULL);
    y += 16;

    int gh = 56;
    as_fill_round_rect(cr, pad, y, cw, gh, 0, t->bg_canvas, t->border_subtle, 1.0);
    as_cairo_set_rgb(cr, t->bg_surface);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, pad + 1, y + gh * 0.5);
    cairo_line_to(cr, pad + cw - 1, y + gh * 0.5);
    cairo_stroke(cr);

    if (nhist >= 2) {
        as_cairo_set_rgb(cr, t->accent);
        cairo_set_line_width(cr, 1.5);
        double step = (double) (cw - 2) / (double) (MAX_HIST - 1);
        for (int i = 0; i < nhist; i++) {
            double gx = pad + 1 + (MAX_HIST - nhist + i) * step;
            double gy = y + gh - 2 - ((double) cpu_hist[i] / 100.0) * (gh - 4);
            if (i == 0) cairo_move_to(cr, gx, gy);
            else cairo_line_to(cr, gx, gy);
        }
        cairo_stroke(cr);
    }
    y += gh + 12;

    /* 2. Network Up / Down Graph */
    char rxs[24], txs[24];
    format_rate(cur_tx_kbs, txs, sizeof(txs));
    format_rate(cur_rx_kbs, rxs, sizeof(rxs));
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->fg_primary, pad, y, 60, "NET", NULL, NULL);
    as_draw_icon(cr, AS_ICON_UP, pad + 42, y + 1, 12, t->warning);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->warning, pad + 56, y, 76, txs, NULL, NULL);
    as_draw_icon(cr, AS_ICON_DOWN, pad + 138, y + 1, 12, t->brand);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->brand, pad + 152, y, 80, rxs, NULL, NULL);
    y += 16;

    as_fill_round_rect(cr, pad, y, cw, gh, 0, t->bg_canvas, t->border_subtle, 1.0);
    double nmax = 64.0;
    for (int i = 0; i < nhist; i++) {
        if (net_rx_hist[i] > nmax) nmax = net_rx_hist[i];
        if (net_tx_hist[i] > nmax) nmax = net_tx_hist[i];
    }
    if (nhist >= 2) {
        double step = (double) (cw - 2) / (double) (MAX_HIST - 1);
        as_cairo_set_rgb(cr, t->brand);
        cairo_set_line_width(cr, 1.5);
        for (int i = 0; i < nhist; i++) {
            double gx = pad + 1 + (MAX_HIST - nhist + i) * step;
            double gy = y + gh - 2 - (net_rx_hist[i] / nmax) * (gh - 4);
            if (i == 0) cairo_move_to(cr, gx, gy);
            else cairo_line_to(cr, gx, gy);
        }
        cairo_stroke(cr);

        as_cairo_set_rgb(cr, t->warning);
        for (int i = 0; i < nhist; i++) {
            double gx = pad + 1 + (MAX_HIST - nhist + i) * step;
            double gy = y + gh - 2 - (net_tx_hist[i] / nmax) * (gh - 4);
            if (i == 0) cairo_move_to(cr, gx, gy);
            else cairo_line_to(cr, gx, gy);
        }
        cairo_stroke(cr);
    }
    y += gh + 12;

    /* 3. RAM Progress Bar */
    snprintf(lbl, sizeof(lbl), "RAM  %.1f / %.1fG  (%d%%)", ram_used_gb, ram_total_gb, ram_pct);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->fg_primary, pad, y, cw, lbl, NULL, NULL);
    y += 16;
    as_rgb rcol = ram_pct >= 85 ? t->urgent : (ram_pct >= 70 ? t->warning : t->accent);
    draw_bar_progress(cr, pad, y, cw, 12, ram_pct, rcol, t);
    y += 24;

    /* 4. Mounted Disks Progress Bars */
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->fg_secondary, pad, y, cw, "DISKS", NULL, NULL);
    y += 16;

    for (int i = 0; i < ndisks; i++) {
        DiskEntry* d = &disks[i];
        snprintf(lbl, sizeof(lbl), "%.22s  %.0f/%.0fG (%d%%)",
                 d->mount, d->used_gb, d->total_gb, d->pct);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_primary, pad, y, cw, lbl, NULL, NULL);
        y += 15;
        as_rgb dcol = d->pct >= 90 ? t->urgent : (d->pct >= 75 ? t->warning : t->success);
        draw_bar_progress(cr, pad, y, cw, 10, d->pct, dcol, t);
        y += 19;
    }

    cairo_restore(cr);

    /* Thin right-edge scrollbar when content exceeds vertical limit */
    if (sm_content_h > view_h) {
        int sb_h = (view_h * view_h) / sm_content_h;
        if (sb_h < 20) sb_h = 20;
        int max_s = sm_content_h - view_h;
        int sb_y = SYSMON_HDR_H + ((view_h - sb_h) * sm_scroll) / (max_s > 0 ? max_s : 1);
        as_cairo_set_rgb(cr, t->accent);
        cairo_rectangle(cr, w - 4, sb_y, 2, sb_h);
        cairo_fill(cr);
    }

    as_surface_present(&sm_surf);
}

void sysmon_destroy(AshellCtx* ctx) {
    sysmon_close(ctx);
    as_surface_destroy(&sm_surf);
    if (sm_win != None) {
        XDestroyWindow(ctx->dpy, sm_win);
        sm_win = None;
    }
}
