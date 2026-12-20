/* dwm-clip shot - Ultra-fast minimal X11 screen capture (zero annotation/magnifier bloat).
 * Workflow:
 *   Drag rect OR Enter (select fullscreen) -> TMP / SAV / PIN / ESC (or Enter to copy PNG).
 *   TMP: save /tmp/prtscn/YYYYMMDDHHMMSSmmm.png & copy path text to clipboard.
 *   SAV: release screen immediately, prompt filename in compact 0-Alpha box (no clipboard cache).
 *   PIN: pin screenshot as floating always-on-top window.
 */
#include "clip/clip.h"
#include "common/cfg.h"
#include "common/util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xrandr.h>
#include <X11/keysym.h>

#define SHOT_BAR_H 26
#define SHOT_BTN_N 4

typedef struct {
    int x, y, w, h;
    int id;
    const char* label;
} ShotBtn;

typedef struct {
    int valid;
    int x, y, w, h;
} ShotRect;

typedef struct {
    ShotRect prev_sel;
    ShotRect prev_bar;
    int full_dirty;
} ShotDamage;

enum {
    BtnTmp = 1,
    BtnSav,
    BtnPin,
    BtnEsc
};

static void
extract_ximage_to_rgb(XImage* img, uint8_t* dst_rgb, int full_w, int ox, int oy, int rw, int rh) {
    unsigned long rm = img->red_mask;
    unsigned long gm = img->green_mask;
    unsigned long bm = img->blue_mask;
    int rs = 0, gs = 0, bs = 0;
    while (rm && !((rm >> rs) & 1UL)) rs++;
    while (gm && !((gm >> gs) & 1UL)) gs++;
    while (bm && !((bm >> bs) & 1UL)) bs++;

    if (img->bits_per_pixel == 32 && img->byte_order == LSBFirst) {
        for (int y = 0; y < rh; y++) {
            const uint32_t* src = (const uint32_t*) (img->data + (size_t) y * (size_t) img->bytes_per_line);
            uint8_t* dst = dst_rgb + ((size_t) (oy + y) * (size_t) full_w + (size_t) ox) * 3;
            for (int x = 0; x < rw; x++) {
                uint32_t px = src[x];
                dst[0] = (uint8_t) ((px & rm) >> rs);
                dst[1] = (uint8_t) ((px & gm) >> gs);
                dst[2] = (uint8_t) ((px & bm) >> bs);
                dst += 3;
            }
        }
        return;
    }

    for (int y = 0; y < rh; y++) {
        for (int x = 0; x < rw; x++) {
            unsigned long px = XGetPixel(img, x, y);
            uint8_t* p = dst_rgb + ((size_t) (oy + y) * (size_t) full_w + (size_t) (ox + x)) * 3;
            p[0] = (uint8_t) ((px & rm) >> rs);
            p[1] = (uint8_t) ((px & gm) >> gs);
            p[2] = (uint8_t) ((px & bm) >> bs);
        }
    }
}

static int
capture_rect_shm(Display* dpy, Window root, int screen,
                 int x, int y, int w, int h,
                 uint8_t* dst_rgb, int full_w) {
    int major, minor;
    Bool pixmaps;
    if (XShmQueryVersion(dpy, &major, &minor, &pixmaps)) {
        XShmSegmentInfo shminfo;
        memset(&shminfo, 0, sizeof(shminfo));
        XImage* img = XShmCreateImage(dpy, DefaultVisual(dpy, screen),
                                      (unsigned int) DefaultDepth(dpy, screen), ZPixmap, NULL,
                                      &shminfo, (unsigned int) w, (unsigned int) h);
        if (img) {
            shminfo.shmid = shmget(IPC_PRIVATE,
                                   (size_t) img->bytes_per_line * (size_t) img->height, IPC_CREAT | 0600);
            if (shminfo.shmid >= 0) {
                shminfo.shmaddr = img->data = shmat(shminfo.shmid, NULL, 0);
                shminfo.readOnly = False;
                if (shminfo.shmaddr != (char*) -1 && XShmAttach(dpy, &shminfo)) {
                    XSync(dpy, False);
                    shmctl(shminfo.shmid, IPC_RMID, NULL);
                    Bool ok = XShmGetImage(dpy, root, img, x, y, AllPlanes);
                    if (ok)
                        extract_ximage_to_rgb(img, dst_rgb, full_w, x, y, w, h);
                    XShmDetach(dpy, &shminfo);
                    shmdt(shminfo.shmaddr);
                    img->data = NULL;
                    XDestroyImage(img);
                    if (ok)
                        return 0;
                } else {
                    if (shminfo.shmaddr != (char*) -1)
                        shmdt(shminfo.shmaddr);
                    shmctl(shminfo.shmid, IPC_RMID, NULL);
                    img->data = NULL;
                    XDestroyImage(img);
                }
            } else {
                XDestroyImage(img);
            }
        }
    }

    XImage* fb = XGetImage(dpy, root, x, y, (unsigned int) w, (unsigned int) h, AllPlanes, ZPixmap);
    if (!fb)
        return -1;
    extract_ximage_to_rgb(fb, dst_rgb, full_w, x, y, w, h);
    XDestroyImage(fb);
    return 0;
}

static uint8_t*
capture_screen_rgb(Display* dpy, Window root, int screen, int* out_w, int* out_h) {
    int sw = DisplayWidth(dpy, screen);
    int sh = DisplayHeight(dpy, screen);
    uint8_t* rgb = as_xcalloc((size_t) sw * (size_t) sh * 3, 1);

    int captured = 0;
    int rr_ev, rr_err;
    if (XRRQueryExtension(dpy, &rr_ev, &rr_err)) {
        XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
        if (res) {
            for (int i = 0; i < res->ncrtc; i++) {
                XRRCrtcInfo* ci = XRRGetCrtcInfo(dpy, res, res->crtcs[i]);
                if (ci && ci->width > 0 && ci->height > 0 && ci->noutput > 0) {
                    int cx = ci->x < 0 ? 0 : ci->x;
                    int cy = ci->y < 0 ? 0 : ci->y;
                    int cw = (int) ci->width;
                    int ch = (int) ci->height;
                    if (cx + cw > sw) cw = sw - cx;
                    if (cy + ch > sh) ch = sh - cy;
                    if (cw > 0 && ch > 0 &&
                        capture_rect_shm(dpy, root, screen, cx, cy, cw, ch, rgb, sw) == 0)
                        captured++;
                }
                if (ci)
                    XRRFreeCrtcInfo(ci);
            }
            XRRFreeScreenResources(res);
        }
    }
    if (!captured)
        capture_rect_shm(dpy, root, screen, 0, 0, sw, sh, rgb, sw);

    *out_w = sw;
    *out_h = sh;
    return rgb;
}

static void
upload_rgb_to_pixmap(Display* dpy, int screen, Pixmap pm, GC gc,
                     const uint8_t* rgb, uint32_t* scratch, int sw, int sh,
                     uint32_t dim_fp) {
    size_t n = (size_t) sw * (size_t) sh;
    if (dim_fp == 256) {
        for (size_t i = 0; i < n; i++) {
            const uint8_t* p = rgb + i * 3;
            scratch[i] = ((uint32_t) p[0] << 16) | ((uint32_t) p[1] << 8) | (uint32_t) p[2];
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            const uint8_t* p = rgb + i * 3;
            uint32_t r = (p[0] * dim_fp) >> 8;
            uint32_t g = (p[1] * dim_fp) >> 8;
            uint32_t b = (p[2] * dim_fp) >> 8;
            scratch[i] = (r << 16) | (g << 8) | b;
        }
    }
    XImage* img = XCreateImage(dpy, DefaultVisual(dpy, screen),
                               (unsigned int) DefaultDepth(dpy, screen), ZPixmap, 0,
                               (char*) scratch, (unsigned int) sw, (unsigned int) sh, 32, sw * 4);
    if (img) {
        XPutImage(dpy, pm, gc, img, 0, 0, 0, 0, (unsigned int) sw, (unsigned int) sh);
        img->data = NULL;
        XDestroyImage(img);
    }
}

static void
mkdir_parents(const char* filepath) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", filepath);
    for (char* p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
}

static void
expand_tilde(const char* in, char* out, size_t cap) {
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char* home = getenv("HOME");
        if (home && home[0]) {
            snprintf(out, cap, "%s%s", home, in + 1);
            return;
        }
    }
    snprintf(out, cap, "%s", in);
}

static int
save_crop_png(const uint8_t* rgb, int full_w, int full_h, int x, int y, int w, int h,
              const char* path, int to_daemon, int launch_pin) {
    if (w <= 0 || h <= 0)
        return -1;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + w > full_w) w = full_w - x;
    if (y + h > full_h) h = full_h - y;

    uint8_t* crop = as_xmalloc((size_t) w * (size_t) h * 3);
    for (int row = 0; row < h; row++) {
        memcpy(crop + (size_t) row * (size_t) w * 3,
               rgb + ((size_t) (y + row) * (size_t) full_w + (size_t) x) * 3,
               (size_t) w * 3);
    }

    uint8_t* png = NULL;
    size_t png_len = 0;
    int rc = clip_png_encode_rgb(crop, w, h, &png, &png_len);
    free(crop);
    if (rc != 0)
        return -1;

    if (path) {
        mkdir_parents(path);
        FILE* fp = fopen(path, "wb");
        if (!fp || fwrite(png, 1, png_len, fp) != png_len) {
            if (fp) fclose(fp);
            free(png);
            return -1;
        }
        fclose(fp);
    }

    uint64_t id = 0;
    if (to_daemon) {
        if (clip_ipc_put("image/png", png, png_len, &id) != 0) {
            free(png);
            return -1;
        }
    }
    free(png);

    if (launch_pin && id > 0) {
        pid_t pid = fork();
        if (pid == 0) {
            char idstr[32];
            snprintf(idstr, sizeof(idstr), "%llu", (unsigned long long) id);
            execlp("dwm-clip", "dwm-clip", "pin", idstr, (char*) NULL);
            _exit(127);
        }
    }
    return 0;
}

static int
grab_keyboard_retry(Display* dpy, Window win) {
    for (int i = 0; i < 60; i++) {
        if (XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess) {
            XSetInputFocus(dpy, win, RevertToPointerRoot, CurrentTime);
            return 0;
        }
        usleep(10000);
    }
    return -1;
}

static int
grab_pointer_retry(Display* dpy, Window win, Cursor cur) {
    for (int i = 0; i < 60; i++) {
        if (XGrabPointer(dpy, win, True, ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                         GrabModeAsync, GrabModeAsync, win, cur, CurrentTime) == GrabSuccess)
            return 0;
        usleep(10000);
    }
    return -1;
}

static int
ignore_xerr(Display* d, XErrorEvent* ee) {
    (void) d;
    (void) ee;
    return 0;
}

static void
restore_focus_safe(Display* dpy, Window prev_focus) {
    if (prev_focus == None || prev_focus == PointerRoot)
        return;
    int (*old)(Display*, XErrorEvent*) = XSetErrorHandler(ignore_xerr);
    XSetInputFocus(dpy, prev_focus, RevertToPointerRoot, CurrentTime);
    XSync(dpy, False);
    XSetErrorHandler(old);
}

static void
make_tmp_path(char* buf, size_t cap) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm;
    localtime_r(&tv.tv_sec, &tm);
    snprintf(buf, cap, "/tmp/prtscn/%04d%02d%02d%02d%02d%02d%03d.png",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, (int) (tv.tv_usec / 1000));
}

/* Compact 0-Alpha filename prompt shown AFTER fullscreen capture overlay has exited. */
static int
prompt_save_path(Display* dpy, Window root, int sw, int sh, char* path_buf, size_t cap,
                 const char* placeholder) {
    int pw = 480, ph = 90;
    int px = (sw - pw) / 2;
    int py = (sh - ph) / 3;

    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = 0x282828UL;
    swa.event_mask = ExposureMask | KeyPressMask;
    Window pwin = XCreateWindow(dpy, root, px, py, (unsigned int) pw, (unsigned int) ph, 0,
                                CopyFromParent, InputOutput, CopyFromParent,
                                CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    GC gc = XCreateGC(dpy, pwin, 0, NULL);
    XGCValues gcv;
    XFontStruct* fi = NULL;
    if (XGetGCValues(dpy, gc, GCFont, &gcv))
        fi = XQueryFont(dpy, (XID) gcv.font);
    int asc = fi ? fi->ascent : 11;
    int desc = fi ? fi->descent : 3;
    XMapRaised(dpy, pwin);
    XSync(dpy, False);

    if (grab_keyboard_retry(dpy, pwin) != 0) {
        if (fi) XFreeFontInfo(NULL, fi, 1);
        XFreeGC(dpy, gc);
        XDestroyWindow(dpy, pwin);
        return -1;
    }

    size_t len = strlen(path_buf);
    static AsPathCands pc;
    as_path_clear(&pc);
    int ok = 0;
    int done = 0;
    while (!done) {
        XSetForeground(dpy, gc, 0x282828UL);
        XFillRectangle(dpy, pwin, gc, 0, 0, (unsigned int) pw, (unsigned int) ph);
        XSetForeground(dpy, gc, 0x458588UL);
        XDrawRectangle(dpy, pwin, gc, 0, 0, (unsigned int) pw - 1, (unsigned int) ph - 1);

        const char* title = "Save PNG (Enter / Tab / Left-Right / Esc):";
        XSetForeground(dpy, gc, 0xD5C4A1UL);
        XDrawString(dpy, pwin, gc, 10, 18, title, (int) strlen(title));

        XSetForeground(dpy, gc, 0x1D2021UL);
        XFillRectangle(dpy, pwin, gc, 10, 26, (unsigned int) pw - 20, 28);
        XSetForeground(dpy, gc, 0x665C54UL);
        XDrawRectangle(dpy, pwin, gc, 10, 26, (unsigned int) pw - 21, 27);

        if (len > 0) {
            char disp[520];
            snprintf(disp, sizeof(disp), "%s_", path_buf);
            const char* show = disp;
            size_t slen = strlen(disp);
            if (slen > 72)
                show = disp + (slen - 72);
            XSetForeground(dpy, gc, 0xEBDBB2UL);
            XDrawString(dpy, pwin, gc, 16, 44, show, (int) strlen(show));
        } else if (placeholder && placeholder[0]) {
            const char* show = placeholder;
            size_t slen = strlen(show);
            if (slen > 72)
                show = show + (slen - 72);
            XSetForeground(dpy, gc, 0x504945UL);
            XDrawString(dpy, pwin, gc, 16, 44, show, (int) strlen(show));
        }

        if (pc.has_list && pc.n > 0) {
            int widths[AS_PATH_MAX_CAND];
            char item[288];
            for (int i = 0; i < pc.n; i++) {
                snprintf(item, sizeof(item), "%s%s", pc.entries[i].name,
                         pc.entries[i].is_dir ? "/" : "");
                widths[i] = fi ? XTextWidth(fi, item, (int) strlen(item))
                               : (int) strlen(item) * 6;
            }
            int start = as_path_window_start(&pc, widths, pw - 24, 10);
            int hx = 14;
            for (int i = start; i < pc.n; i++) {
                snprintf(item, sizeof(item), "%s%s", pc.entries[i].name,
                         pc.entries[i].is_dir ? "/" : "");
                int w = widths[i];
                if (hx + w > pw - 10)
                    break;
                int is_sel = (i == pc.sel);
                if (is_sel) {
                    XSetForeground(dpy, gc, 0x458588UL);
                    XFillRectangle(dpy, pwin, gc, hx - 4, 76 - asc - 2,
                                   (unsigned int) w + 8, (unsigned int) (asc + desc + 4));
                }
                XSetForeground(dpy, gc, is_sel ? 0x282828UL : 0x83A598UL);
                XDrawString(dpy, pwin, gc, hx, 76, item, (int) strlen(item));
                hx += w + 10;
            }
        }
        XFlush(dpy);

        XEvent ev;
        XNextEvent(dpy, &ev);
        if (ev.type != KeyPress)
            continue;
        char kbuf[32] = "";
        KeySym ks = NoSymbol;
        int n = XLookupString(&ev.xkey, kbuf, sizeof(kbuf) - 1, &ks, NULL);
        kbuf[n] = '\0';

        if (ks == XK_Escape) {
            done = 1;
        } else if (ks == XK_Return || ks == XK_KP_Enter) {
            ok = 1;
            done = 1;
        } else if (ks == XK_Tab) {
            char out[512];
            as_path_tab(path_buf, out, sizeof(out), &pc);
            snprintf(path_buf, cap, "%s", out);
            len = strlen(path_buf);
        } else if ((ks == XK_Left || ks == XK_Right) && pc.has_list && pc.n > 0) {
            as_path_select(&pc, ks == XK_Right ? 1 : -1);
        } else if (ks == XK_BackSpace) {
            if (len > 0)
                path_buf[--len] = '\0';
            as_path_clear(&pc);
        } else if (ks == XK_u && (ev.xkey.state & ControlMask)) {
            len = 0;
            path_buf[0] = '\0';
            as_path_clear(&pc);
        } else if (n > 0 && (unsigned char) kbuf[0] >= 0x20 &&
                   (unsigned char) kbuf[0] < 0x7f && len + (size_t) n < cap - 1) {
            memcpy(path_buf + len, kbuf, (size_t) n);
            len += (size_t) n;
            path_buf[len] = '\0';
            as_path_clear(&pc);
        }
    }

    XUngrabKeyboard(dpy, CurrentTime);
    if (fi) XFreeFontInfo(NULL, fi, 1);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, pwin);
    XFlush(dpy);
    return ok ? 0 : -1;
}

static ShotRect
rect_make(int x, int y, int w, int h, int sw, int sh) {
    ShotRect r = {0, 0, 0, 0, 0};
    if (w <= 0 || h <= 0)
        return r;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > sw ? sw : x + w;
    int y1 = y + h > sh ? sh : y + h;
    if (x1 > x0 && y1 > y0) {
        r.valid = 1;
        r.x = x0;
        r.y = y0;
        r.w = x1 - x0;
        r.h = y1 - y0;
    }
    return r;
}

static ShotRect
rect_union(ShotRect a, ShotRect b) {
    if (!a.valid) return b;
    if (!b.valid) return a;
    int x0 = a.x < b.x ? a.x : b.x;
    int y0 = a.y < b.y ? a.y : b.y;
    int x1 = (a.x + a.w > b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int y1 = (a.y + a.h > b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    return (ShotRect){1, x0, y0, x1 - x0, y1 - y0};
}

static int
layout_toolbar(int sw, int sh, int x0, int y0, int x1, int y1, ShotBtn* btns) {
    static const struct {
        int id;
        const char* label;
        int w;
    } defs[SHOT_BTN_N] = {
        {BtnTmp, "TMP", 40},
        {BtnSav, "SAV", 40},
        {BtnPin, "PIN", 40},
        {BtnEsc, "ESC", 40},
    };
    int total_w = 6;
    for (int i = 0; i < SHOT_BTN_N; i++)
        total_w += defs[i].w + 4;

    int rx0 = x0 < x1 ? x0 : x1;
    int rx1 = x0 < x1 ? x1 : x0;
    int ry0 = y0 < y1 ? y0 : y1;
    int ry1 = y0 < y1 ? y1 : y0;

    int bx = rx1 - total_w;
    if (bx < 4) bx = rx0;
    if (bx + total_w > sw - 4) bx = sw - total_w - 4;
    if (bx < 4) bx = 4;

    int by = ry1 + 6;
    if (by + SHOT_BAR_H > sh - 4)
        by = (ry0 - SHOT_BAR_H - 6 >= 4) ? (ry0 - SHOT_BAR_H - 6) : (sh - SHOT_BAR_H - 12);

    int cx = bx + 4;
    for (int i = 0; i < SHOT_BTN_N; i++) {
        btns[i].x = cx;
        btns[i].y = by + 3;
        btns[i].w = defs[i].w;
        btns[i].h = SHOT_BAR_H - 6;
        btns[i].id = defs[i].id;
        btns[i].label = defs[i].label;
        cx += defs[i].w + 4;
    }
    return total_w;
}

static void
draw_overlay(Display* dpy, Window win, GC gc,
             Pixmap dim_pm, Pixmap bright_pm, Pixmap back_pm,
             int sw, int sh, int sel_valid, int dragging,
             int sx0, int sy0, int sx1, int sy1, ShotDamage* dmg) {
    ShotRect cur_sel = {0, 0, 0, 0, 0};
    ShotRect cur_bar = {0, 0, 0, 0, 0};

    if (sel_valid) {
        int x0 = sx0 < sx1 ? sx0 : sx1;
        int y0 = sy0 < sy1 ? sy0 : sy1;
        int w = abs(sx1 - sx0);
        int h = abs(sy1 - sy0);
        if (w > 0 && h > 0)
            cur_sel = rect_make(x0, y0, w + 2, h + 2, sw, sh);
        if (!dragging && w > 4 && h > 4) {
            ShotBtn btns[SHOT_BTN_N];
            int total_w = layout_toolbar(sw, sh, sx0, sy0, sx1, sy1, btns);
            cur_bar = rect_make(btns[0].x - 4, btns[0].y - 3, total_w, SHOT_BAR_H, sw, sh);
        }
    }

    ShotRect dirty_sel = rect_union(dmg->prev_sel, cur_sel);

    if (dmg->full_dirty) {
        XCopyArea(dpy, dim_pm, back_pm, gc, 0, 0, (unsigned int) sw, (unsigned int) sh, 0, 0);
    } else {
        if (dmg->prev_bar.valid)
            XCopyArea(dpy, dim_pm, back_pm, gc, dmg->prev_bar.x, dmg->prev_bar.y,
                      (unsigned int) dmg->prev_bar.w, (unsigned int) dmg->prev_bar.h,
                      dmg->prev_bar.x, dmg->prev_bar.y);
        if (dirty_sel.valid)
            XCopyArea(dpy, dim_pm, back_pm, gc, dirty_sel.x, dirty_sel.y,
                      (unsigned int) dirty_sel.w, (unsigned int) dirty_sel.h,
                      dirty_sel.x, dirty_sel.y);
    }

    if (sel_valid) {
        int x0 = sx0 < sx1 ? sx0 : sx1;
        int y0 = sy0 < sy1 ? sy0 : sy1;
        int w = abs(sx1 - sx0);
        int h = abs(sy1 - sy0);
        if (w > 0 && h > 0) {
            XCopyArea(dpy, bright_pm, back_pm, gc, x0, y0, (unsigned int) w, (unsigned int) h, x0, y0);
            XSetForeground(dpy, gc, 0x458588UL);
            XDrawRectangle(dpy, back_pm, gc, x0, y0, (unsigned int) w, (unsigned int) h);
            if (w > 2 && h > 2)
                XDrawRectangle(dpy, back_pm, gc, x0 + 1, y0 + 1, (unsigned int) (w - 2), (unsigned int) (h - 2));
        }

        if (!dragging && w > 4 && h > 4) {
            ShotBtn btns[SHOT_BTN_N];
            int total_w = layout_toolbar(sw, sh, sx0, sy0, sx1, sy1, btns);
            int bx = btns[0].x - 4;
            int by = btns[0].y - 3;
            XSetForeground(dpy, gc, 0x282828UL);
            XFillRectangle(dpy, back_pm, gc, bx, by, (unsigned int) total_w, SHOT_BAR_H);
            XSetForeground(dpy, gc, 0x665C54UL);
            XDrawRectangle(dpy, back_pm, gc, bx, by, (unsigned int) total_w - 1, SHOT_BAR_H - 1);

            for (int i = 0; i < SHOT_BTN_N; i++) {
                unsigned long bg = (btns[i].id == BtnTmp) ? 0x32484AUL : 0x3C3836UL;
                unsigned long brd = (btns[i].id == BtnEsc) ? 0xCC241DUL : 0x504945UL;
                XSetForeground(dpy, gc, bg);
                XFillRectangle(dpy, back_pm, gc, btns[i].x, btns[i].y,
                               (unsigned int) btns[i].w, (unsigned int) btns[i].h);
                XSetForeground(dpy, gc, brd);
                XDrawRectangle(dpy, back_pm, gc, btns[i].x, btns[i].y,
                               (unsigned int) btns[i].w - 1, (unsigned int) btns[i].h - 1);
                XSetForeground(dpy, gc, 0xEBDBB2UL);
                XDrawString(dpy, back_pm, gc, btns[i].x + 10, btns[i].y + 14,
                            btns[i].label, (int) strlen(btns[i].label));
            }
        }
    }

    if (dmg->full_dirty) {
        XCopyArea(dpy, back_pm, win, gc, 0, 0, (unsigned int) sw, (unsigned int) sh, 0, 0);
        dmg->full_dirty = 0;
    } else {
        if (dmg->prev_bar.valid)
            XCopyArea(dpy, back_pm, win, gc, dmg->prev_bar.x, dmg->prev_bar.y,
                      (unsigned int) dmg->prev_bar.w, (unsigned int) dmg->prev_bar.h,
                      dmg->prev_bar.x, dmg->prev_bar.y);
        if (cur_bar.valid)
            XCopyArea(dpy, back_pm, win, gc, cur_bar.x, cur_bar.y,
                      (unsigned int) cur_bar.w, (unsigned int) cur_bar.h, cur_bar.x, cur_bar.y);
        if (dirty_sel.valid)
            XCopyArea(dpy, back_pm, win, gc, dirty_sel.x, dirty_sel.y,
                      (unsigned int) dirty_sel.w, (unsigned int) dirty_sel.h,
                      dirty_sel.x, dirty_sel.y);
    }
    dmg->prev_sel = cur_sel;
    dmg->prev_bar = cur_bar;
    XSync(dpy, False);
}

static double
load_shot_dim_factor(void) {
    as_cfg c;
    as_cfg_init(&c);
    char tpath[320], udir[256], uconf[320];
    if (as_find_template_file("dwm-modern.conf", tpath, sizeof(tpath)) == 0)
        as_cfg_load_file(&c, tpath);
    as_user_config_dir(udir, sizeof(udir));
    snprintf(uconf, sizeof(uconf), "%s/dwm-modern.conf", udir);
    as_cfg_load_file(&c, uconf);
    double v = as_cfg_get_double(&c, "shot.mask.dim_factor", 0.42);
    as_cfg_free(&c);
    if (v < 0.1) v = 0.1;
    if (v > 0.9) v = 0.9;
    return v;
}

int clip_shot_run(int argc, char** argv) {
    int full_mode = 0;
    const char* out_path = NULL;
    double dim_factor = load_shot_dim_factor();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--full") == 0) {
            full_mode = 1;
        } else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--dim") == 0 && i + 1 < argc) {
            dim_factor = atof(argv[++i]);
            if (dim_factor < 0.1) dim_factor = 0.1;
            if (dim_factor > 0.9) dim_factor = 0.9;
        }
    }

    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "dwm-clip shot: cannot open X display\n");
        return EXIT_FAILURE;
    }
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);

    int sw = 0, sh = 0;
    uint8_t* orig_rgb = capture_screen_rgb(dpy, root, screen, &sw, &sh);

    if (full_mode) {
        int rc = save_crop_png(orig_rgb, sw, sh, 0, 0, sw, sh,
                               out_path, out_path ? 0 : 1, 0);
        free(orig_rgb);
        XCloseDisplay(dpy);
        return rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    uint32_t* scratch = as_xmalloc((size_t) sw * (size_t) sh * sizeof(uint32_t));

    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.event_mask = ExposureMask | KeyPressMask | ButtonPressMask |
                     ButtonReleaseMask | PointerMotionMask;
    Window win = XCreateWindow(dpy, root, 0, 0, (unsigned int) sw, (unsigned int) sh, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect | CWEventMask, &swa);
    GC gc = XCreateGC(dpy, win, 0, NULL);

    unsigned int depth = (unsigned int) DefaultDepth(dpy, screen);
    Pixmap dim_pm = XCreatePixmap(dpy, win, (unsigned int) sw, (unsigned int) sh, depth);
    Pixmap bright_pm = XCreatePixmap(dpy, win, (unsigned int) sw, (unsigned int) sh, depth);
    Pixmap back_pm = XCreatePixmap(dpy, win, (unsigned int) sw, (unsigned int) sh, depth);

    uint32_t dim_fp = (uint32_t) (dim_factor * 256.0 + 0.5);
    upload_rgb_to_pixmap(dpy, screen, dim_pm, gc, orig_rgb, scratch, sw, sh, dim_fp);
    upload_rgb_to_pixmap(dpy, screen, bright_pm, gc, orig_rgb, scratch, sw, sh, 256);
    free(scratch);

    Window prev_focus = None;
    int prev_rev = RevertToPointerRoot;
    XGetInputFocus(dpy, &prev_focus, &prev_rev);

    Cursor cross = XCreateFontCursor(dpy, XC_crosshair);
    XDefineCursor(dpy, win, cross);
    XMapRaised(dpy, win);
    XSync(dpy, False);

    if (grab_keyboard_retry(dpy, win) != 0) {
        fprintf(stderr, "dwm-clip shot: keyboard grab failed; aborting safely\n");
        XFreePixmap(dpy, dim_pm);
        XFreePixmap(dpy, bright_pm);
        XFreePixmap(dpy, back_pm);
        XFreeGC(dpy, gc);
        XFreeCursor(dpy, cross);
        XDestroyWindow(dpy, win);
        restore_focus_safe(dpy, prev_focus);
        XCloseDisplay(dpy);
        free(orig_rgb);
        return EXIT_FAILURE;
    }
    grab_pointer_retry(dpy, win, cross);

    int sel_valid = 0, dragging = 0;
    int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    int action = 0; /* 0=cancel, 1=copy, 2=tmp, 3=sav, 4=pin */
    int done = 0;
    ShotDamage dmg;
    memset(&dmg, 0, sizeof(dmg));
    dmg.full_dirty = 1;

    while (!done) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        switch (ev.type) {
        case Expose:
            if (ev.xexpose.count == 0) {
                dmg.full_dirty = 1;
                draw_overlay(dpy, win, gc, dim_pm, bright_pm, back_pm,
                             sw, sh, sel_valid, dragging, sx0, sy0, sx1, sy1, &dmg);
            }
            break;
        case ButtonPress:
            if (ev.xbutton.button == Button3) {
                done = 1;
            } else if (ev.xbutton.button == Button1) {
                int mx = ev.xbutton.x;
                int my = ev.xbutton.y;

                if (sel_valid && !dragging && abs(sx1 - sx0) > 4 && abs(sy1 - sy0) > 4) {
                    ShotBtn btns[SHOT_BTN_N];
                    layout_toolbar(sw, sh, sx0, sy0, sx1, sy1, btns);
                    int hit = 0;
                    for (int i = 0; i < SHOT_BTN_N; i++) {
                        if (mx >= btns[i].x && mx <= btns[i].x + btns[i].w &&
                            my >= btns[i].y && my <= btns[i].y + btns[i].h) {
                            hit = btns[i].id;
                            break;
                        }
                    }
                    if (hit == BtnEsc) {
                        action = 0;
                        done = 1;
                        break;
                    } else if (hit == BtnTmp) {
                        action = 2;
                        done = 1;
                        break;
                    } else if (hit == BtnSav) {
                        action = 3;
                        done = 1;
                        break;
                    } else if (hit == BtnPin) {
                        action = 4;
                        done = 1;
                        break;
                    }
                }

                dragging = 1;
                sx0 = sx1 = mx;
                sy0 = sy1 = my;
                sel_valid = 1;
                draw_overlay(dpy, win, gc, dim_pm, bright_pm, back_pm,
                             sw, sh, sel_valid, dragging, sx0, sy0, sx1, sy1, &dmg);
            }
            break;
        case MotionNotify:
            while (XCheckTypedEvent(dpy, MotionNotify, &ev));
            if (dragging) {
                sx1 = ev.xmotion.x;
                sy1 = ev.xmotion.y;
                draw_overlay(dpy, win, gc, dim_pm, bright_pm, back_pm,
                             sw, sh, sel_valid, dragging, sx0, sy0, sx1, sy1, &dmg);
            }
            break;
        case ButtonRelease:
            if (ev.xbutton.button == Button1 && dragging) {
                dragging = 0;
                draw_overlay(dpy, win, gc, dim_pm, bright_pm, back_pm,
                             sw, sh, sel_valid, dragging, sx0, sy0, sx1, sy1, &dmg);
            }
            break;
        case KeyPress: {
            KeySym ks = XLookupKeysym(&ev.xkey, 0);
            if (ks == XK_Escape) {
                action = 0;
                done = 1;
            } else if (ks == XK_Return || ks == XK_KP_Enter) {
                if (!sel_valid) {
                    /* First Enter: select fullscreen and enter action bar */
                    sx0 = 0;
                    sy0 = 0;
                    sx1 = sw - 1;
                    sy1 = sh - 1;
                    sel_valid = 1;
                    dragging = 0;
                    draw_overlay(dpy, win, gc, dim_pm, bright_pm, back_pm,
                                 sw, sh, sel_valid, dragging, sx0, sy0, sx1, sy1, &dmg);
                } else {
                    /* Second Enter (or Enter after rect): quick copy PNG to clipboard */
                    action = 1;
                    done = 1;
                }
            } else if (sel_valid && ks == XK_t) {
                action = 2;
                done = 1;
            } else if (sel_valid && ks == XK_s) {
                action = 3;
                done = 1;
            } else if (sel_valid && ks == XK_p) {
                action = 4;
                done = 1;
            }
            break;
        }
        }
    }

    /* Immediately release grabs and destroy fullscreen overlay BEFORE saving/prompting */
    XUngrabPointer(dpy, CurrentTime);
    XUngrabKeyboard(dpy, CurrentTime);
    XFreePixmap(dpy, dim_pm);
    XFreePixmap(dpy, bright_pm);
    XFreePixmap(dpy, back_pm);
    XFreeGC(dpy, gc);
    XFreeCursor(dpy, cross);
    XDestroyWindow(dpy, win);
    XSync(dpy, False);

    int rc = EXIT_SUCCESS;
    if (action > 0 && sel_valid) {
        int rx0 = sx0 < sx1 ? sx0 : sx1;
        int ry0 = sy0 < sy1 ? sy0 : sy1;
        int rw = abs(sx1 - sx0) + 1;
        int rh = abs(sy1 - sy0) + 1;
        if (rx0 + rw > sw) rw = sw - rx0;
        if (ry0 + rh > sh) rh = sh - ry0;

        if (rw > 1 && rh > 1) {
            if (action == 1) {
                /* Quick copy PNG to clipboard */
                if (save_crop_png(orig_rgb, sw, sh, rx0, ry0, rw, rh, NULL, 1, 0) != 0)
                    rc = EXIT_FAILURE;
            } else if (action == 2) {
                /* TMP: /tmp/prtscn/YYYYMMDDHHMMSSmmm.png -> copy path string to clipboard */
                char tpath[128];
                make_tmp_path(tpath, sizeof(tpath));
                if (save_crop_png(orig_rgb, sw, sh, rx0, ry0, rw, rh, tpath, 0, 0) == 0) {
                    clip_ipc_put("text/plain", (const uint8_t*) tpath, strlen(tpath), NULL);
                } else {
                    rc = EXIT_FAILURE;
                }
            } else if (action == 3) {
                /* SAV: prompt filename (overlay already exited); empty falls back to TMP path */
                char raw[512] = "";
                char tpath[128];
                make_tmp_path(tpath, sizeof(tpath));
                if (out_path)
                    snprintf(raw, sizeof(raw), "%s", out_path);
                if (prompt_save_path(dpy, root, sw, sh, raw, sizeof(raw), tpath) == 0) {
                    const char* target = raw[0] ? raw : tpath;
                    char expanded[512];
                    expand_tilde(target, expanded, sizeof(expanded));
                    if (save_crop_png(orig_rgb, sw, sh, rx0, ry0, rw, rh, expanded, 0, 0) != 0)
                        rc = EXIT_FAILURE;
                }
            } else if (action == 4) {
                /* PIN: store in clip daemon and launch pin window */
                if (save_crop_png(orig_rgb, sw, sh, rx0, ry0, rw, rh, NULL, 1, 1) != 0)
                    rc = EXIT_FAILURE;
            }
        }
    }

    restore_focus_safe(dpy, prev_focus);
    XCloseDisplay(dpy);
    free(orig_rgb);
    return rc;
}
