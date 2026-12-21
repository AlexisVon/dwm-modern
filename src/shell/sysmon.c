/* dwm-shell/sysmon.c - On-demand sharp 0-Alpha system monitor popup drawer.
 * Collects CPU/Net history from zero ONLY while open; caps height with smooth scrolling
 * for CPU graph, Network up/down graph, RAM progress bar, and all mounted disk progress bars. */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/util.h"
#include "ui/surface.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>

#include <X11/keysym.h>

#define SYSMON_W 320
#define SYSMON_MAX_H 520
#define MAX_HIST 60
#define MAX_DISKS 24

typedef struct {
    char dev[64];
    char mount[96];
    double used_gb;
    double total_gb;
    int pct;
} DiskEntry;

static int sm_scroll = 0;
static int sm_content_h = 0;
static int sm_view_h = SYSMON_MAX_H - PAGE_HDR_H;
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

static void
draw_bar_progress(cairo_t* cr, int x, int y, int w, int h, int pct,
                  as_rgb fill_col, const as_theme* t) {
    as_fill_inner_shape(cr, x, y, w, h, t->inner_radius * 0.5, t->inner_shape,
                        t->bg_canvas, t->border_subtle, 1.0);
    as_draw_segmented_bar(cr, x + 2, y + 2, w - 4, h - 4, (double) pct, 5.0, 2.0,
                          fill_col, t->bg_surface);
}

static void sm_on_open(AshellCtx* ctx);
static void sm_on_close(AshellCtx* ctx);
static void sm_on_tick(AshellCtx* ctx, uint64_t now);
static void sm_on_click(AshellCtx* ctx, int x, int y, unsigned int btn);
static void sm_on_key(AshellCtx* ctx, XKeyEvent* kev);
static void sm_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                         int ox, int oy, int w, int h);

static ShellPageDef sm_page_def = {
    .id = "sysmon",
    .title = "System Status",
    .w = SYSMON_W,
    .h = SYSMON_MAX_H - PAGE_HDR_H,
    .on_open = sm_on_open,
    .on_close = sm_on_close,
    .on_render_header = NULL,
    .on_header_click = NULL,
    .on_render = sm_on_render,
    .on_click = sm_on_click,
    .on_key = sm_on_key,
    .on_tick = sm_on_tick,
};

static void
sm_on_open(AshellCtx* ctx) {
    (void) ctx;
    reset_collection();
    sample_all();
    sm_last_ms = as_now_ms();
    sm_content_h = compute_content_height();
    int body_h = sm_content_h;
    int max_body = SYSMON_MAX_H - PAGE_HDR_H;
    if (body_h > max_body)
        body_h = max_body;
    sm_page_def.h = body_h;
    sm_view_h = body_h;
}

static void
sm_on_close(AshellCtx* ctx) {
    (void) ctx;
    reset_collection();
}

static void
sm_on_tick(AshellCtx* ctx, uint64_t now) {
    if (now - sm_last_ms >= 1000) {
        sm_last_ms = now;
        sample_all();
        sm_content_h = compute_content_height();
        page_mark_dirty(ctx);
    }
}

static void
sm_on_key(AshellCtx* ctx, XKeyEvent* kev) {
    KeySym ks = XLookupKeysym(kev, 0);
    int max_scroll = sm_content_h > sm_view_h ? (sm_content_h - sm_view_h) : 0;
    if (ks == XK_Up || ks == XK_k) {
        sm_scroll -= 24;
        if (sm_scroll < 0) sm_scroll = 0;
        page_mark_dirty(ctx);
    } else if (ks == XK_Down || ks == XK_j) {
        sm_scroll += 24;
        if (sm_scroll > max_scroll) sm_scroll = max_scroll;
        page_mark_dirty(ctx);
    }
}

static void
sm_on_click(AshellCtx* ctx, int x, int y, unsigned int btn) {
    (void) x;
    (void) y;
    int max_scroll = sm_content_h > sm_view_h ? (sm_content_h - sm_view_h) : 0;
    if (btn == Button4) {
        sm_scroll -= 24;
        if (sm_scroll < 0) sm_scroll = 0;
        page_mark_dirty(ctx);
    } else if (btn == Button5) {
        sm_scroll += 24;
        if (sm_scroll > max_scroll) sm_scroll = max_scroll;
        page_mark_dirty(ctx);
    }
}

static double
nice_net_scale(double peak_kbs) {
    static const double tiers[] = {
        16.0, 64.0, 256.0, 1024.0, 4096.0, 16384.0, 65536.0, 262144.0, 1048576.0};
    for (size_t i = 0; i < sizeof(tiers) / sizeof(tiers[0]); i++) {
        if (peak_kbs <= tiers[i])
            return tiers[i];
    }
    double top = 1048576.0;
    while (top < peak_kbs)
        top *= 2.0;
    return top;
}

static void
format_scale_label(double kbs, char* out, size_t cap) {
    if (kbs >= 1048576.0)
        snprintf(out, cap, "%.0fG/s", kbs / 1048576.0);
    else if (kbs >= 1024.0)
        snprintf(out, cap, "%.0fM/s", kbs / 1024.0);
    else
        snprintf(out, cap, "%.0fK/s", kbs);
}

static void
draw_graph_grid(cairo_t* cr, int x, int y, int w, int h, const as_theme* t) {
    as_rgb gcol = as_rgb_mix(t->bg_canvas, t->border_subtle, 0.45);
    as_cairo_set_rgb(cr, gcol);
    cairo_set_line_width(cr, 1.0);
    for (int i = 1; i < 10; i++) {
        double gx = floor(x + 1 + (double) (w - 2) * i / 10.0) + 0.5;
        cairo_move_to(cr, gx, y + 1);
        cairo_line_to(cr, gx, y + h - 1);
    }
    for (int j = 1; j < 4; j++) {
        double gy = floor(y + 1 + (double) (h - 2) * j / 4.0) + 0.5;
        cairo_move_to(cr, x + 1, gy);
        cairo_line_to(cr, x + w - 1, gy);
    }
    cairo_stroke(cr);
}

static void
sm_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
             int ox, int oy, int w, int h) {
    const as_theme* t = &ctx->theme;
    int view_h = h;
    sm_view_h = view_h;
    int max_scroll = sm_content_h > view_h ? (sm_content_h - view_h) : 0;
    if (sm_scroll > max_scroll) sm_scroll = max_scroll;
    if (sm_scroll < 0) sm_scroll = 0;

    int pad = ox + 10;
    int cw = w - 24;
    int y = oy + 8 - sm_scroll;

    /* 1. CPU Graph */
    char lbl[96];
    snprintf(lbl, sizeof(lbl), "CPU  %d%%", cur_cpu_pct);
    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->fg_primary, pad, y, cw, lbl, NULL, NULL);
    y += 16;

    int gh = 56;
    as_fill_round_rect(cr, pad, y, cw, gh, 0, t->bg_canvas, t->border_subtle, 1.0);
    draw_graph_grid(cr, pad, y, cw, gh, t);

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
    {
        int tw = 0;
        as_measure_text(lo, t->font_mono, 9.5, 0, "100%", &tw, NULL);
        as_draw_text(cr, lo, t->font_mono, 9.5, 0, t->fg_muted,
                     pad + cw - tw - 4, y + 2, 0, "100%", NULL, NULL);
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
    draw_graph_grid(cr, pad, y, cw, gh, t);
    double peak = 0.0;
    for (int i = 0; i < nhist; i++) {
        if (net_rx_hist[i] > peak) peak = net_rx_hist[i];
        if (net_tx_hist[i] > peak) peak = net_tx_hist[i];
    }
    double nmax = nice_net_scale(peak);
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
    {
        char scl[24];
        int tw = 0;
        format_scale_label(nmax, scl, sizeof(scl));
        as_measure_text(lo, t->font_mono, 9.5, 0, scl, &tw, NULL);
        as_draw_text(cr, lo, t->font_mono, 9.5, 0, t->fg_muted,
                     pad + cw - tw - 4, y + 2, 0, scl, NULL, NULL);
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

    /* Thin right-edge scrollbar when content exceeds vertical limit */
    if (sm_content_h > view_h) {
        int sb_h = (view_h * view_h) / sm_content_h;
        if (sb_h < 20) sb_h = 20;
        int max_s = sm_content_h - view_h;
        int sb_y = oy + ((view_h - sb_h) * sm_scroll) / (max_s > 0 ? max_s : 1);
        as_cairo_set_rgb(cr, t->accent);
        cairo_rectangle(cr, ox + w - 4, sb_y, 2, sb_h);
        cairo_fill(cr);
    }
}

void sysmon_init(AshellCtx* ctx) {
    (void) ctx;
    page_register(&sm_page_def);
}
