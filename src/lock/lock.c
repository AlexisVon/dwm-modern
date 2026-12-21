/* dwm-lock - Native PAM screen locker with pre-flight auth check, dwm-core lock_enter/exit,
 * xsecurelock overlay suppression, XRandR hotplug, and 0-Alpha Cairo UI. */
#include "common/cfg.h"
#include "common/ipc.h"
#include "common/util.h"
#include "ui/surface.h"
#include "ui/theme.h"

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <X11/keysym.h>

typedef enum {
    RingIdle = 0,
    RingTyping,
    RingChecking,
    RingWrong,
    RingOk
} RingState;

static void
wipe_secret(char* buf, size_t len) {
    volatile char* p = (volatile char*) buf;
    while (len--)
        *p++ = 0;
}

static void
send_core_cmd(const char* cmd) {
    int fd = as_ipc_connect(AS_SOCK_CORE, 0);
    if (fd < 0)
        return;
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "%s\n", cmd);
    if (n > 0 && (size_t) n < sizeof(buf))
        as_write_all(fd, buf, (size_t) n);
    close(fd);
}

/* ---------- PAM conversation & pre-flight check ---------- */

static int
pam_conv_cb(int num_msg, const struct pam_message** msg,
            struct pam_response** resp, void* appdata_ptr) {
    const char* pw = (const char*) appdata_ptr;
    if (num_msg <= 0 || !pw)
        return PAM_CONV_ERR;

    struct pam_response* r = calloc((size_t) num_msg, sizeof(struct pam_response));
    if (!r)
        return PAM_BUF_ERR;

    for (int i = 0; i < num_msg; i++) {
        if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF ||
            msg[i]->msg_style == PAM_PROMPT_ECHO_ON) {
            r[i].resp = strdup(pw);
            r[i].resp_retcode = 0;
        }
    }
    *resp = r;
    return PAM_SUCCESS;
}

static int
preflight_auth_check(const char** out_service, char* out_user, size_t user_cap) {
    /* 1. Reject if NoNewPrivs is active (blocks unix_chkpwd setuid helper) */
    if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1) {
        fprintf(stderr, "dwm-lock: preflight failed: NoNewPrivs is set; refusing to lock\n");
        return -1;
    }

    /* 2. Verify unix_chkpwd helper exists & is executable */
    const char* helpers[] = {"/usr/bin/unix_chkpwd", "/sbin/unix_chkpwd", "/usr/sbin/unix_chkpwd"};
    int helper_ok = 0;
    for (size_t i = 0; i < sizeof(helpers) / sizeof(helpers[0]); i++) {
        struct stat st;
        if (stat(helpers[i], &st) == 0 && (st.st_mode & 0111)) {
            helper_ok = 1;
            break;
        }
    }
    if (!helper_ok) {
        fprintf(stderr, "dwm-lock: preflight failed: unix_chkpwd helper not found/executable\n");
        return -1;
    }

    /* 3. Resolve current user */
    struct passwd* pw = getpwuid(getuid());
    if (!pw || !pw->pw_name || !pw->pw_name[0]) {
        fprintf(stderr, "dwm-lock: preflight failed: cannot resolve current user\n");
        return -1;
    }
    snprintf(out_user, user_cap, "%s", pw->pw_name);

    /* 4. Probe PAM service availability */
    const char* services[] = {"system-auth", "login", "su"};
    struct pam_conv conv = {pam_conv_cb, ""};
    for (size_t i = 0; i < sizeof(services) / sizeof(services[0]); i++) {
        pam_handle_t* pamh = NULL;
        if (pam_start(services[i], out_user, &conv, &pamh) == PAM_SUCCESS && pamh) {
            pam_end(pamh, PAM_SUCCESS);
            *out_service = services[i];
            return 0;
        }
        if (pamh)
            pam_end(pamh, PAM_SYSTEM_ERR);
    }

    fprintf(stderr, "dwm-lock: preflight failed: no usable PAM service found\n");
    return -1;
}

static int
verify_pam_password(const char* service, const char* user, const char* password) {
    struct pam_conv conv = {pam_conv_cb, (void*) password};
    pam_handle_t* pamh = NULL;
    int rc = pam_start(service, user, &conv, &pamh);
    if (rc != PAM_SUCCESS || !pamh)
        return 0;
    rc = pam_authenticate(pamh, PAM_SILENT);
    if (rc == PAM_SUCCESS)
        pam_setcred(pamh, PAM_REFRESH_CRED);
    pam_end(pamh, rc);
    return rc == PAM_SUCCESS;
}

/* ---------- Lock background loader (solid / image / dir_random / follow) ---------- */

static void
expand_lock_path(const char* in, char* out, size_t cap) {
    if (!in || !in[0]) {
        out[0] = '\0';
        return;
    }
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
pick_lock_png(const char* dir_path, char* out, size_t cap) {
    DIR* d = opendir(dir_path);
    if (!d)
        return -1;
    char** files = NULL;
    size_t count = 0, fcap = 0;
    struct dirent* ent;
    while ((ent = readdir(d))) {
        size_t l = strlen(ent->d_name);
        if (l < 5 || strcmp(ent->d_name + l - 4, ".png") != 0)
            continue;
        if (count == fcap) {
            fcap = fcap ? fcap * 2 : 16;
            files = as_xrealloc(files, fcap * sizeof(char*));
        }
        files[count++] = as_xstrdup(ent->d_name);
    }
    closedir(d);

    int rc = -1;
    if (count > 0) {
        size_t idx = (size_t) (rand() % (int) count);
        snprintf(out, cap, "%s/%s", dir_path, files[idx]);
        rc = 0;
    }
    for (size_t i = 0; i < count; i++)
        free(files[i]);
    free(files);
    return rc;
}

static cairo_surface_t*
load_lock_bg(const as_cfg* cfg) {
    const char* mode = as_cfg_get(cfg, "lock.wallpaper.mode", "");
    if (!mode[0])
        mode = as_cfg_get(cfg, "lock.wallpaper", "follow");
    const char* raw_path = as_cfg_get(cfg, "lock.wallpaper.path", "");

    if (strcmp(mode, "follow") == 0) {
        mode = as_cfg_get(cfg, "wallpaper.mode", "solid");
        raw_path = as_cfg_get(cfg, "wallpaper.path", "");
    }

    char path[512];
    expand_lock_path(raw_path, path, sizeof(path));
    char target[512] = "";

    if (strcmp(mode, "image") == 0 && path[0]) {
        snprintf(target, sizeof(target), "%s", path);
    } else if (strcmp(mode, "dir_random") == 0 && path[0]) {
        pick_lock_png(path, target, sizeof(target));
    }
    if (!target[0])
        return NULL;

    cairo_surface_t* img = cairo_image_surface_create_from_png(target);
    if (cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(img);
        return NULL;
    }
    return img;
}

/* ---------- 0-Alpha sharp lock UI ---------- */

static void
draw_lock_builtin_bg(cairo_t* cr, int w, int h, const as_theme* t) {
    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    double span = (double) (w > h ? w : h);
    as_rgb glow1 = as_rgb_mix(t->bg_canvas, t->accent, 0.14);
    cairo_pattern_t* p1 = cairo_pattern_create_radial(w * 0.20, h * 0.25, 0.0,
                                                      w * 0.20, h * 0.25, span * 0.55);
    cairo_pattern_add_color_stop_rgba(p1, 0.0, glow1.r, glow1.g, glow1.b, 1.0);
    cairo_pattern_add_color_stop_rgba(p1, 1.0, t->bg_canvas.r, t->bg_canvas.g, t->bg_canvas.b, 0.0);
    cairo_set_source(cr, p1);
    cairo_paint(cr);
    cairo_pattern_destroy(p1);

    as_rgb glow2 = as_rgb_mix(t->bg_canvas, t->brand, 0.11);
    cairo_pattern_t* p2 = cairo_pattern_create_radial(w * 0.80, h * 0.78, 0.0,
                                                      w * 0.80, h * 0.78, span * 0.50);
    cairo_pattern_add_color_stop_rgba(p2, 0.0, glow2.r, glow2.g, glow2.b, 1.0);
    cairo_pattern_add_color_stop_rgba(p2, 1.0, t->bg_canvas.r, t->bg_canvas.g, t->bg_canvas.b, 0.0);
    cairo_set_source(cr, p2);
    cairo_paint(cr);
    cairo_pattern_destroy(p2);

    as_rgb dot_col = as_rgb_mix(t->bg_canvas, t->border_subtle, 0.55);
    as_cairo_set_rgb(cr, dot_col);
    for (int y = 48; y < h; y += 48) {
        for (int x = 48; x < w; x += 48) {
            cairo_rectangle(cr, x, y, 1.0, 1.0);
        }
    }
    cairo_fill(cr);
}

static void
render_lock(as_surface* s, const as_theme* t, cairo_surface_t* bg_img, as_rgb bg_col,
            int use_builtin_bg, double clock_px, RingState state, size_t pw_len, const char* user) {
    cairo_t* cr = s->cr;
    PangoLayout* lo = s->layout;
    int w = s->w, h = s->h;

    if (use_builtin_bg && !bg_img) {
        draw_lock_builtin_bg(cr, w, h, t);
    } else {
        as_cairo_set_rgb(cr, bg_col);
        cairo_paint(cr);
    }

    if (bg_img) {
        int iw = cairo_image_surface_get_width(bg_img);
        int ih = cairo_image_surface_get_height(bg_img);
        if (iw > 0 && ih > 0) {
            double sx = (double) w / (double) iw;
            double sy = (double) h / (double) ih;
            double sc = sx > sy ? sx : sy;
            double dx = (w - iw * sc) * 0.5;
            double dy = (h - ih * sc) * 0.5;
            cairo_save(cr);
            cairo_translate(cr, dx, dy);
            cairo_scale(cr, sc, sc);
            cairo_set_source_surface(cr, bg_img, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    }

    /* Asymmetric 2-column sharp 0-Alpha architectural grid */
    int card_w = 560, card_h = 210;
    int card_x = (w - card_w) / 2;
    int card_y = (h - card_h) / 2;

    as_rgb accent_bar = t->accent;
    as_rgb brd = t->border_strong;
    const char* badge = "LOCKED";
    as_rgb badge_col = t->fg_muted;
    if (state == RingTyping) {
        accent_bar = t->accent;
        brd = t->accent;
        badge = "INPUT ACTIVE";
        badge_col = t->accent;
    } else if (state == RingChecking) {
        accent_bar = t->warning;
        brd = t->warning;
        badge = "VERIFYING...";
        badge_col = t->warning;
    } else if (state == RingWrong) {
        accent_bar = t->urgent;
        brd = t->urgent;
        badge = "AUTH FAILED";
        badge_col = t->urgent;
    } else if (state == RingOk) {
        accent_bar = t->success;
        brd = t->success;
        badge = "UNLOCKED";
        badge_col = t->success;
    }

    as_fill_panel(cr, card_x, card_y, card_w, card_h, t->bg_bar, t->border_strong, 1.0,
                  t->surface_style);

    /* Top 2px solid semantic accent bar across full frame */
    as_cairo_set_rgb(cr, accent_bar);
    cairo_rectangle(cr, card_x, card_y, card_w, 2);
    cairo_fill(cr);

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char clk[16], sec[16], date[64];
    strftime(clk, sizeof(clk), "%H:%M", &tm);
    strftime(sec, sizeof(sec), ":%S", &tm);
    strftime(date, sizeof(date), "%Y-%m-%d  %A", &tm);

    /* Left column: clock, date, and status badge */
    int left_w = 310;
    int lx = card_x + 28;

    as_draw_led_accent(cr, card_x + 18, card_y + 34, 4, card_h - 68, accent_bar, t->accent_soft, 1);

    int cw = 0, ch = 0, sw_px = 0, sh_px = 0;
    as_measure_text(lo, t->font_mono, clock_px, 1, clk, &cw, &ch);
    as_draw_text(cr, lo, t->font_mono, clock_px, 1, t->fg_primary,
                 lx, card_y + 38, 0, clk, NULL, NULL);

    as_measure_text(lo, t->font_mono, t->font_md, 0, sec, &sw_px, &sh_px);
    as_draw_text(cr, lo, t->font_mono, t->font_md, 0, t->fg_muted,
                 lx + cw + 4, card_y + 38 + ch - sh_px - 8, 0, sec, NULL, NULL);

    as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_secondary,
                 lx, card_y + 44 + ch, left_w - 40, date, NULL, NULL);

    as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, badge_col,
                 lx, card_y + card_h - 46, left_w - 40, badge, NULL, NULL);

    /* 1px vertical hairline divider */
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, card_x + left_w + 0.5, card_y + 18);
    cairo_line_to(cr, card_x + left_w + 0.5, card_y + card_h - 18);
    cairo_stroke(cr);

    /* Right column: session user and password input slot */
    int rx = card_x + left_w + 20;
    int rw = card_w - left_w - 40;

    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_muted,
                 rx, card_y + 44, rw, "SESSION", NULL, NULL);
    as_draw_text(cr, lo, t->font_ui, t->font_md, 1, t->fg_primary,
                 rx, card_y + 62, rw, user, NULL, NULL);

    int box_h = 34;
    int box_y = card_y + 100;
    as_fill_inner_shape(cr, rx, box_y, rw, box_h, t->inner_radius, t->inner_shape,
                        t->bg_canvas, brd, 1.0);
    if (state != RingIdle) {
        as_cairo_set_rgb(cr, brd);
        cairo_rectangle(cr, rx, box_y + box_h - 2, rw, 2);
        cairo_fill(cr);
    }

    char status[64];
    as_rgb status_col = t->fg_muted;
    if (state == RingWrong) {
        snprintf(status, sizeof(status), "Authentication failed");
        status_col = t->urgent;
    } else if (state == RingChecking) {
        snprintf(status, sizeof(status), "Verifying...");
        status_col = t->warning;
    } else if (pw_len > 0) {
        size_t dots = pw_len > 24 ? 24 : pw_len;
        memset(status, '*', dots);
        status[dots] = '\0';
        status_col = t->fg_primary;
    } else {
        snprintf(status, sizeof(status), "Enter password");
    }

    int sth = 0;
    as_measure_text(lo, t->font_mono, t->font_sm, 0, status, NULL, &sth);
    as_draw_text(cr, lo, t->font_mono, t->font_sm, 0, status_col,
                 rx + 10, box_y + (box_h - sth) * 0.5, rw - 20, status, NULL, NULL);

    as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_muted,
                 rx, card_y + card_h - 46, rw, "Enter: unlock  Esc: clear", NULL, NULL);

    as_surface_present(s);
}

int main(int argc, char* argv[]) {
    int dry_check = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            puts("dwm-lock-0.1.0");
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--dry-check") == 0) {
            dry_check = 1;
        }
    }

    const char* pam_service = NULL;
    char username[128] = "";
    if (preflight_auth_check(&pam_service, username, sizeof(username)) != 0)
        return EXIT_FAILURE;

    if (dry_check) {
        printf("dwm-lock: preflight ok (user=%s service=%s)\n", username, pam_service);
        return EXIT_SUCCESS;
    }

    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "dwm-lock: cannot open X display\n");
        return EXIT_FAILURE;
    }

    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    int sw = DisplayWidth(dpy, screen);
    int sh = DisplayHeight(dpy, screen);

    as_cfg cfg;
    as_theme theme;
    as_cfg_init(&cfg);
    as_theme_load_user(&theme, &cfg);
    double clock_px = as_cfg_get_double(&cfg, "font.size.lock_clock", 64.0);
    srand((unsigned int) (time(NULL) ^ getpid()));
    cairo_surface_t* bg_img = load_lock_bg(&cfg);
    as_rgb bg_col = as_rgb_from_hex(as_cfg_get(&cfg, "lock.wallpaper.color", ""), theme.bg_canvas);
    const char* lmode = as_cfg_get(&cfg, "lock.wallpaper.mode", "follow");
    int use_builtin_bg = (strcmp(lmode, "builtin_svg") == 0) ||
                         (strcmp(lmode, "follow") == 0 &&
                          strcmp(as_cfg_get(&cfg, "wallpaper.mode", "solid"), "builtin_svg") == 0);

    /* Contract: notify dwm-core BEFORE mapping/grabbing */
    send_core_cmd("lock_enter");

    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = theme.bg_canvas.pixel;
    swa.event_mask = ExposureMask | KeyPressMask | VisibilityChangeMask | StructureNotifyMask;
    Window win = XCreateWindow(dpy, root, 0, 0, (unsigned int) sw, (unsigned int) sh, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);

    /* xsecurelock-style suppression: watch root SubstructureNotifyMask + RandR */
    XSelectInput(dpy, root, SubstructureNotifyMask);
    int rr_ev_base = 0, rr_err_base = 0;
    int has_rr = XRRQueryExtension(dpy, &rr_ev_base, &rr_err_base);
    if (has_rr)
        XRRSelectInput(dpy, root, RRScreenChangeNotifyMask);

    as_surface surf;
    as_surface_init(&surf, dpy, screen, win, sw, sh);
    XMapRaised(dpy, win);
    XSync(dpy, False);

    /* Grab keyboard & pointer with up to 1s retry (100 * 10ms) */
    int kbd_ok = 0, ptr_ok = 0;
    for (int attempt = 0; attempt < 100; attempt++) {
        if (!kbd_ok && XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess)
            kbd_ok = 1;
        if (!ptr_ok && XGrabPointer(dpy, win, True, 0, GrabModeAsync, GrabModeAsync,
                                    None, None, CurrentTime) == GrabSuccess)
            ptr_ok = 1;
        if (kbd_ok && ptr_ok)
            break;
        struct pollfd d = {.fd = -1, .events = 0};
        poll(&d, 0, 10);
    }

    if (!kbd_ok || !ptr_ok) {
        fprintf(stderr, "dwm-lock: failed to grab keyboard/pointer within 1s; aborting\n");
        if (kbd_ok) XUngrabKeyboard(dpy, CurrentTime);
        if (ptr_ok) XUngrabPointer(dpy, CurrentTime);
        if (bg_img)
            cairo_surface_destroy(bg_img);
        as_surface_destroy(&surf);
        XDestroyWindow(dpy, win);
        as_cfg_free(&cfg);
        XCloseDisplay(dpy);
        send_core_cmd("lock_exit");
        return EXIT_FAILURE;
    }

    char pw_buf[256];
    size_t pw_len = 0;
    memset(pw_buf, 0, sizeof(pw_buf));
    RingState rstate = RingIdle;
    int dirty = 1;
    int unlocked = 0;
    int xfd = ConnectionNumber(dpy);

    while (!unlocked) {
        if (dirty) {
            render_lock(&surf, &theme, bg_img, bg_col, use_builtin_bg, clock_px, rstate, pw_len, username);
            XFlush(dpy);
            dirty = 0;
        }

        if (XPending(dpy) == 0) {
            struct pollfd pfd = {.fd = xfd, .events = POLLIN};
            int pr = poll(&pfd, 1, 1000);
            if (pr == 0) {
                dirty = 1; /* refresh clock */
                continue;
            }
            if (pr < 0) {
                if (errno != EINTR)
                    usleep(50000);
                continue;
            }
        }

        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);

            if (has_rr && ev.type == rr_ev_base + RRScreenChangeNotify) {
                XRRUpdateConfiguration(&ev);
                sw = DisplayWidth(dpy, screen);
                sh = DisplayHeight(dpy, screen);
                XMoveResizeWindow(dpy, win, 0, 0, (unsigned int) sw, (unsigned int) sh);
                as_surface_resize(&surf, sw, sh);
                XRaiseWindow(dpy, win);
                dirty = 1;
                continue;
            }

            switch (ev.type) {
            case Expose:
                if (ev.xexpose.count == 0)
                    dirty = 1;
                break;
            case VisibilityNotify:
                if (ev.xvisibility.window == win &&
                    ev.xvisibility.state != VisibilityUnobscured) {
                    XRaiseWindow(dpy, win);
                    dirty = 1;
                }
                break;
            case MapNotify:
            case ConfigureNotify:
            case CirculateNotify:
                if (ev.xany.window != win)
                    XRaiseWindow(dpy, win);
                break;
            case KeyPress: {
                char buf[32] = "";
                KeySym ks = NoSymbol;
                int n = XLookupString(&ev.xkey, buf, sizeof(buf) - 1, &ks, NULL);
                buf[n] = '\0';

                if (ks == XK_Return || ks == XK_KP_Enter) {
                    pw_buf[pw_len] = '\0';
                    rstate = RingChecking;
                    render_lock(&surf, &theme, bg_img, bg_col, use_builtin_bg, clock_px, rstate, pw_len, username);
                    XFlush(dpy);

                    if (verify_pam_password(pam_service, username, pw_buf)) {
                        rstate = RingOk;
                        unlocked = 1;
                    } else {
                        rstate = RingWrong;
                    }
                    wipe_secret(pw_buf, sizeof(pw_buf));
                    pw_len = 0;
                    dirty = 1;
                } else if (ks == XK_Escape || (ks == XK_u && (ev.xkey.state & ControlMask))) {
                    wipe_secret(pw_buf, sizeof(pw_buf));
                    pw_len = 0;
                    rstate = RingIdle;
                    dirty = 1;
                } else if (ks == XK_BackSpace) {
                    if (pw_len > 0)
                        pw_buf[--pw_len] = '\0';
                    rstate = pw_len > 0 ? RingTyping : RingIdle;
                    dirty = 1;
                } else if (n > 0 && (unsigned char) buf[0] >= 0x20 &&
                           pw_len + (size_t) n < sizeof(pw_buf) - 1) {
                    memcpy(pw_buf + pw_len, buf, (size_t) n);
                    pw_len += (size_t) n;
                    pw_buf[pw_len] = '\0';
                    rstate = RingTyping;
                    dirty = 1;
                }
                break;
            }
            }
        }
    }

    wipe_secret(pw_buf, sizeof(pw_buf));
    XUngrabPointer(dpy, CurrentTime);
    XUngrabKeyboard(dpy, CurrentTime);
    if (bg_img)
        cairo_surface_destroy(bg_img);
    as_surface_destroy(&surf);
    XDestroyWindow(dpy, win);
    as_cfg_free(&cfg);
    XCloseDisplay(dpy);
    send_core_cmd("lock_exit");
    return EXIT_SUCCESS;
}
