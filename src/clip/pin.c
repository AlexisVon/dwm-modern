/* dwm-clip pin - Layer 2 always-on-top borderless 1px-stroked floating image window. */
#include "clip/clip.h"
#include "common/util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#define PIN_BORDER_PX 1
#define PIN_BORDER_RGB 0x4F8FF7UL

static uint8_t*
load_file_bytes(const char* path, size_t* out_len) {
    FILE* fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || (size_t) sz > ACLIP_MAX_ITEM_BYTES) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    uint8_t* buf = as_xmalloc((size_t) sz);
    if (fread(buf, 1, (size_t) sz, fp) != (size_t) sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_len = (size_t) sz;
    return buf;
}

static XImage*
build_scaled_ximage(Display* dpy, int screen, const uint8_t* rgb, int sw, int sh, int dw, int dh) {
    Visual* vis = DefaultVisual(dpy, screen);
    int depth = DefaultDepth(dpy, screen);
    uint32_t* pix = as_xmalloc((size_t) dw * (size_t) dh * sizeof(uint32_t));

    for (int y = 0; y < dh; y++) {
        int sy = (int) ((int64_t) y * sh / dh);
        if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < dw; x++) {
            int sx = (int) ((int64_t) x * sw / dw);
            if (sx >= sw) sx = sw - 1;
            const uint8_t* p = rgb + ((size_t) sy * (size_t) sw + (size_t) sx) * 3;
            pix[(size_t) y * (size_t) dw + (size_t) x] =
                ((uint32_t) p[0] << 16) | ((uint32_t) p[1] << 8) | (uint32_t) p[2];
        }
    }

    XImage* img = XCreateImage(dpy, vis, (unsigned int) depth, ZPixmap, 0,
                               (char*) pix, (unsigned int) dw, (unsigned int) dh, 32, dw * 4);
    if (!img) {
        free(pix);
        return NULL;
    }
    return img;
}

static void
draw_pin(Display* dpy, Window win, GC gc, XImage* img, int dw, int dh) {
    XSetForeground(dpy, gc, PIN_BORDER_RGB);
    XFillRectangle(dpy, win, gc, 0, 0, (unsigned int) (dw + 2 * PIN_BORDER_PX),
                   (unsigned int) (dh + 2 * PIN_BORDER_PX));
    if (img)
        XPutImage(dpy, win, gc, img, 0, 0, PIN_BORDER_PX, PIN_BORDER_PX,
                  (unsigned int) dw, (unsigned int) dh);
    XFlush(dpy);
}

int clip_pin_run(int argc, char** argv) {
    uint8_t* png = NULL;
    size_t png_len = 0;

    if (argc >= 2 && !isdigit((unsigned char) argv[1][0])) {
        png = load_file_bytes(argv[1], &png_len);
        if (!png) {
            fprintf(stderr, "dwm-clip pin: cannot read PNG file '%s'\n", argv[1]);
            return EXIT_FAILURE;
        }
    } else {
        uint64_t id = (argc >= 2) ? strtoull(argv[1], NULL, 10) : 0;
        char mime[64] = "";
        if (clip_ipc_get(id, mime, sizeof(mime), &png, &png_len) != 0) {
            fprintf(stderr, "dwm-clip pin: no clipboard image available\n");
            return EXIT_FAILURE;
        }
        if (strcmp(mime, "image/png") != 0) {
            fprintf(stderr, "dwm-clip pin: clipboard entry is '%s', not image/png\n", mime);
            free(png);
            return EXIT_FAILURE;
        }
    }

    uint8_t* rgb = NULL;
    int iw = 0, ih = 0;
    if (clip_png_decode_rgb(png, png_len, &rgb, &iw, &ih) != 0) {
        fprintf(stderr, "dwm-clip pin: invalid PNG data\n");
        free(png);
        return EXIT_FAILURE;
    }
    free(png);

    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) {
        free(rgb);
        fprintf(stderr, "dwm-clip pin: cannot open X display\n");
        return EXIT_FAILURE;
    }

    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    double scale = 1.0;
    int dw = iw, dh = ih;
    int wx = (DisplayWidth(dpy, screen) - (dw + 2 * PIN_BORDER_PX)) / 2;
    int wy = (DisplayHeight(dpy, screen) - (dh + 2 * PIN_BORDER_PX)) / 2;
    if (wx < 0) wx = 0;
    if (wy < 0) wy = 0;

    XSetWindowAttributes swa;
    swa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask |
                     PointerMotionMask | KeyPressMask | StructureNotifyMask;
    swa.background_pixel = PIN_BORDER_RGB;
    Window win = XCreateWindow(dpy, root, wx, wy,
                               (unsigned int) (dw + 2 * PIN_BORDER_PX), (unsigned int) (dh + 2 * PIN_BORDER_PX),
                               0, CopyFromParent, InputOutput, CopyFromParent,
                               CWBackPixel | CWEventMask, &swa);

    XClassHint ch = {"dwm-clip-pin", "dwm-clip-pin"};
    XSetClassHint(dpy, win, &ch);
    XStoreName(dpy, win, "dwm-clip-pin");

    Atom net_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom net_above = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    XChangeProperty(dpy, win, net_state, XA_ATOM, 32, PropModeReplace,
                    (unsigned char*) &net_above, 1);

    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);

    GC gc = XCreateGC(dpy, win, 0, NULL);
    XImage* img = build_scaled_ximage(dpy, screen, rgb, iw, ih, dw, dh);
    XMapRaised(dpy, win);

    int dragging = 0;
    int drag_ox = 0, drag_oy = 0;
    int win_x = wx, win_y = wy;
    int running = 1;

    while (running) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        switch (ev.type) {
        case Expose:
            if (ev.xexpose.count == 0)
                draw_pin(dpy, win, gc, img, dw, dh);
            break;
        case KeyPress: {
            KeySym ks = XLookupKeysym(&ev.xkey, 0);
            if (ks == XK_Escape || ks == XK_q)
                running = 0;
            break;
        }
        case ButtonPress:
            if (ev.xbutton.button == Button3) {
                running = 0;
            } else if (ev.xbutton.button == Button1) {
                dragging = 1;
                drag_ox = ev.xbutton.x_root - win_x;
                drag_oy = ev.xbutton.y_root - win_y;
            } else if (ev.xbutton.button == Button4 || ev.xbutton.button == Button5) {
                scale *= (ev.xbutton.button == Button4) ? 1.1 : 0.9;
                if (scale < 0.25) scale = 0.25;
                if (scale > 4.0) scale = 4.0;
                dw = (int) (iw * scale);
                dh = (int) (ih * scale);
                if (dw < 16) dw = 16;
                if (dh < 16) dh = 16;
                /* Cap output image to ~128 MiB RGBA (33,554,432 pixels) */
                if ((double) dw * (double) dh > 33554432.0) {
                    while ((double) dw * (double) dh > 33554432.0) {
                        dw = (int) (dw * 0.9);
                        dh = (int) (dh * 0.9);
                    }
                    scale = (double) dw / (double) iw;
                }
                if (img)
                    XDestroyImage(img);
                img = build_scaled_ximage(dpy, screen, rgb, iw, ih, dw, dh);
                XResizeWindow(dpy, win, (unsigned int) (dw + 2 * PIN_BORDER_PX),
                              (unsigned int) (dh + 2 * PIN_BORDER_PX));
                draw_pin(dpy, win, gc, img, dw, dh);
            }
            break;
        case ButtonRelease:
            if (ev.xbutton.button == Button1)
                dragging = 0;
            break;
        case MotionNotify:
            if (dragging) {
                win_x = ev.xmotion.x_root - drag_ox;
                win_y = ev.xmotion.y_root - drag_oy;
                XMoveWindow(dpy, win, win_x, win_y);
            }
            break;
        case ConfigureNotify:
            win_x = ev.xconfigure.x;
            win_y = ev.xconfigure.y;
            break;
        case ClientMessage:
            if ((Atom) ev.xclient.data.l[0] == wm_delete)
                running = 0;
            break;
        }
    }

    if (img)
        XDestroyImage(img);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    free(rgb);
    return EXIT_SUCCESS;
}
