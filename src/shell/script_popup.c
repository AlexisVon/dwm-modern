/* dwm-shell/script_popup.c - Unified 0-Alpha popup host for bar.script.<n>.click.
 * Supports plain text or Protocol A JSON (title/w/h/refresh_ms/level/text/draw[r|l])
 * with independent refresh while open. */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/util.h"
#include "ui/surface.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/keysym.h>

#define POPUP_BUF_MAX 16384
#define POPUP_MAX_PRIMS 64
#define POPUP_MIN_W 260
#define POPUP_MAX_W 560
#define POPUP_MIN_H 96
#define POPUP_MAX_H 420
#define POPUP_TIMEOUT_MS 3000

typedef struct {
    char kind; /* 'r' rect, 'l' line */
    float a, b, c, d, lw;
    int fill;
    char col[16];
} PopupDrawPrim;

typedef struct {
    char title[96];
    char level[16];
    char text[POPUP_BUF_MAX];
    int req_w;
    int req_h;
    int refresh_ms; /* -1 unspecified, 0 disabled, >0 clamped 500..60000 */
    int nprims;
    PopupDrawPrim prims[POPUP_MAX_PRIMS];
    int gfx_h;
} PopupResult;

static int active_slot = -1;
static char p_cmd[256];
static char p_cwd[256];
static char default_title[96];
static char display_title[96];

static int cfg_interval_ms = 0;
static int eff_interval_ms = 0;
static int open_pending = 0;

static int p_fd = -1;
static pid_t p_pgid = -1;
static uint64_t p_start_ms = 0;
static uint64_t p_last_ms = 0;
static char p_buf[POPUP_BUF_MAX];
static size_t p_len = 0;

static PopupResult cur_res;
static int scroll_y = 0;
static int content_h = 0;

static void popup_kill_child(void);
static void popup_launch(uint64_t now);
static void popup_on_close(AshellCtx* ctx);
static void popup_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                            int ox, int oy, int w, int h);
static void popup_on_click(AshellCtx* ctx, int x, int y, unsigned int btn);
static void popup_on_key(AshellCtx* ctx, XKeyEvent* kev);

static ShellPageDef popup_page_def = {
    .id = "script_popup",
    .title = display_title,
    .w = 340,
    .h = 220,
    .on_open = NULL,
    .on_close = popup_on_close,
    .on_render = popup_on_render,
    .on_click = popup_on_click,
    .on_key = popup_on_key,
    .on_tick = NULL,
};

static void
expand_cwd(const char* raw, char* out, size_t cap) {
    const char* home = getenv("HOME");
    if (!raw || !raw[0]) {
        snprintf(out, cap, "%s", (home && home[0]) ? home : "/");
        return;
    }
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\0') && home && home[0]) {
        snprintf(out, cap, "%s%s", home, raw + 1);
        return;
    }
    snprintf(out, cap, "%s", raw);
}

static as_rgb
resolve_color(const as_theme* t, const char* c, as_rgb fallback) {
    if (!c || !c[0])
        return fallback;
    if (c[0] == '#')
        return as_rgb_from_hex(c, fallback);
    if (strcmp(c, "normal") == 0) return t->fg_primary;
    if (strcmp(c, "muted") == 0) return t->fg_muted;
    if (strcmp(c, "ok") == 0) return t->success;
    if (strcmp(c, "warn") == 0) return t->warning;
    if (strcmp(c, "err") == 0) return t->urgent;
    if (strcmp(c, "accent") == 0) return t->accent;
    if (strcmp(c, "brand") == 0) return t->brand;
    return fallback;
}

static const char*
jp_ws(const char* p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    return p;
}

static const char*
jp_str(const char* p, char* out, size_t cap) {
    p = jp_ws(p);
    if (*p != '"')
        return NULL;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        char ch = *p++;
        if (ch == '\\') {
            if (!*p) return NULL;
            char esc = *p++;
            if (esc == '"' || esc == '\\' || esc == '/') ch = esc;
            else if (esc == 'n') ch = '\n';
            else if (esc == 't') ch = '\t';
            else if (esc == 'r') ch = '\r';
            else if (esc == 'u' && isxdigit((unsigned char) p[0]) &&
                     isxdigit((unsigned char) p[1]) && isxdigit((unsigned char) p[2]) &&
                     isxdigit((unsigned char) p[3])) {
                char hex[5] = {p[0], p[1], p[2], p[3], '\0'};
                unsigned long cp = strtoul(hex, NULL, 16);
                p += 4;
                if (out && cp > 0) {
                    if (cp < 0x80 && n + 1 < cap) {
                        out[n++] = (char) cp;
                    } else if (cp < 0x800 && n + 2 < cap) {
                        out[n++] = (char) (0xC0 | (cp >> 6));
                        out[n++] = (char) (0x80 | (cp & 0x3F));
                    } else if (cp <= 0xFFFF && n + 3 < cap) {
                        out[n++] = (char) (0xE0 | (cp >> 12));
                        out[n++] = (char) (0x80 | ((cp >> 6) & 0x3F));
                        out[n++] = (char) (0x80 | (cp & 0x3F));
                    }
                }
                continue;
            } else {
                ch = esc;
            }
        }
        if (out && n + 1 < cap)
            out[n++] = ch;
    }
    if (*p != '"')
        return NULL;
    if (out && cap > 0)
        out[n] = '\0';
    return p + 1;
}

static const char*
jp_num(const char* p, double* out) {
    p = jp_ws(p);
    char* end = NULL;
    double v = strtod(p, &end);
    if (end == p || !isfinite(v))
        return NULL;
    if (out) *out = v;
    return end;
}

static const char*
jp_bool_or_int(const char* p, int* out) {
    p = jp_ws(p);
    if (strncmp(p, "true", 4) == 0) {
        if (out) *out = 1;
        return p + 4;
    }
    if (strncmp(p, "false", 5) == 0) {
        if (out) *out = 0;
        return p + 5;
    }
    double v = 0;
    const char* next = jp_num(p, &v);
    if (!next)
        return NULL;
    if (out) *out = (v != 0.0) ? 1 : 0;
    return next;
}

static const char*
jp_skip(const char* p, int depth) {
    if (depth > 8)
        return NULL;
    p = jp_ws(p);
    if (*p == '"')
        return jp_str(p, NULL, 0);
    if (*p == '{') {
        p = jp_ws(p + 1);
        if (*p == '}') return p + 1;
        for (;;) {
            p = jp_str(p, NULL, 0);
            if (!p) return NULL;
            p = jp_ws(p);
            if (*p != ':') return NULL;
            p = jp_skip(p + 1, depth + 1);
            if (!p) return NULL;
            p = jp_ws(p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') return p + 1;
            return NULL;
        }
    }
    if (*p == '[') {
        p = jp_ws(p + 1);
        if (*p == ']') return p + 1;
        for (;;) {
            p = jp_skip(p, depth + 1);
            if (!p) return NULL;
            p = jp_ws(p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == ']') return p + 1;
            return NULL;
        }
    }
    if (strncmp(p, "true", 4) == 0) return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    if (strncmp(p, "null", 4) == 0) return p + 4;
    return jp_num(p, NULL);
}

static const char*
jp_draw_obj(const char* p, PopupDrawPrim* prim, int* out_valid) {
    *out_valid = 0;
    memset(prim, 0, sizeof(*prim));
    prim->fill = 1;
    prim->lw = 1.0f;

    p = jp_ws(p);
    if (*p != '{')
        return NULL;
    p = jp_ws(p + 1);
    if (*p == '}')
        return p + 1;

    float x = 0, y = 0, w = 0, h = 0;
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    char tstr[8] = "";

    for (;;) {
        char key[16];
        p = jp_str(p, key, sizeof(key));
        if (!p) return NULL;
        p = jp_ws(p);
        if (*p != ':') return NULL;
        p = jp_ws(p + 1);

        double nv = 0;
        if (strcmp(key, "t") == 0) {
            p = jp_str(p, tstr, sizeof(tstr));
        } else if (strcmp(key, "c") == 0) {
            p = jp_str(p, prim->col, sizeof(prim->col));
        } else if (strcmp(key, "f") == 0) {
            p = jp_bool_or_int(p, &prim->fill);
        } else if (strcmp(key, "x") == 0) {
            p = jp_num(p, &nv);
            x = (float) nv;
        } else if (strcmp(key, "y") == 0) {
            p = jp_num(p, &nv);
            y = (float) nv;
        } else if (strcmp(key, "w") == 0) {
            p = jp_num(p, &nv);
            w = (float) nv;
        } else if (strcmp(key, "h") == 0) {
            p = jp_num(p, &nv);
            h = (float) nv;
        } else if (strcmp(key, "x1") == 0) {
            p = jp_num(p, &nv);
            x1 = (float) nv;
        } else if (strcmp(key, "y1") == 0) {
            p = jp_num(p, &nv);
            y1 = (float) nv;
        } else if (strcmp(key, "x2") == 0) {
            p = jp_num(p, &nv);
            x2 = (float) nv;
        } else if (strcmp(key, "y2") == 0) {
            p = jp_num(p, &nv);
            y2 = (float) nv;
        } else if (strcmp(key, "lw") == 0) {
            p = jp_num(p, &nv);
            if (nv > 0.1) prim->lw = (float) nv;
        } else {
            p = jp_skip(p, 2);
        }
        if (!p) return NULL;
        p = jp_ws(p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') {
            p++;
            break;
        }
        return NULL;
    }

    if (strcmp(tstr, "r") == 0 && w > 0.0f && h > 0.0f) {
        prim->kind = 'r';
        prim->a = x;
        prim->b = y;
        prim->c = w;
        prim->d = h;
        *out_valid = 1;
    } else if (strcmp(tstr, "l") == 0) {
        prim->kind = 'l';
        prim->a = x1;
        prim->b = y1;
        prim->c = x2;
        prim->d = y2;
        *out_valid = 1;
    }
    return p;
}

static void
copy_raw_text(const char* raw, char* out, size_t cap) {
    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == '\n' || raw[len - 1] == '\r' || raw[len - 1] == ' '))
        len--;
    if (len >= cap)
        len = cap - 1;
    memcpy(out, raw, len);
    out[len] = '\0';
}

static int
parse_popup_output(const char* raw, PopupResult* out) {
    PopupResult tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.refresh_ms = -1;

    const char* p = jp_ws(raw);
    if (*p == '\0') {
        *out = tmp;
        return 0;
    }
    if (*p != '{') {
        copy_raw_text(p, tmp.text, sizeof(tmp.text));
        *out = tmp;
        return tmp.text[0] != '\0';
    }

    p = jp_ws(p + 1);
    if (*p == '}') {
        *out = tmp;
        return 0;
    }
    for (;;) {
        char key[24];
        p = jp_str(p, key, sizeof(key));
        if (!p) goto fallback;
        p = jp_ws(p);
        if (*p != ':') goto fallback;
        p = jp_ws(p + 1);

        if (strcmp(key, "title") == 0) {
            p = jp_str(p, tmp.title, sizeof(tmp.title));
        } else if (strcmp(key, "level") == 0) {
            p = jp_str(p, tmp.level, sizeof(tmp.level));
        } else if (strcmp(key, "text") == 0) {
            p = jp_str(p, tmp.text, sizeof(tmp.text));
        } else if (strcmp(key, "w") == 0) {
            double v = 0;
            p = jp_num(p, &v);
            if (p && v > 0.0) {
                if (v > (double) POPUP_MAX_W) v = (double) POPUP_MAX_W;
                tmp.req_w = (int) (v + 0.5);
            }
        } else if (strcmp(key, "h") == 0) {
            double v = 0;
            p = jp_num(p, &v);
            if (p && v > 0.0) {
                if (v > (double) POPUP_MAX_H) v = (double) POPUP_MAX_H;
                tmp.req_h = (int) (v + 0.5);
            }
        } else if (strcmp(key, "refresh_ms") == 0) {
            double v = 0;
            p = jp_num(p, &v);
            if (p) {
                if (v <= 0.0) {
                    tmp.refresh_ms = 0;
                } else if (v < 500.0) {
                    tmp.refresh_ms = 500;
                } else if (v > 60000.0) {
                    tmp.refresh_ms = 60000;
                } else {
                    tmp.refresh_ms = (int) (v + 0.5);
                }
            }
        } else if (strcmp(key, "draw") == 0) {
            if (*p != '[') goto fallback;
            p = jp_ws(p + 1);
            if (*p == ']') {
                p++;
            } else {
                for (;;) {
                    PopupDrawPrim prim;
                    int valid = 0;
                    p = jp_draw_obj(p, &prim, &valid);
                    if (!p) goto fallback;
                    if (valid && tmp.nprims < POPUP_MAX_PRIMS)
                        tmp.prims[tmp.nprims++] = prim;
                    p = jp_ws(p);
                    if (*p == ',') {
                        p++;
                        continue;
                    }
                    if (*p == ']') {
                        p++;
                        break;
                    }
                    goto fallback;
                }
            }
        } else {
            p = jp_skip(p, 1);
        }
        if (!p) goto fallback;
        p = jp_ws(p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') break;
        goto fallback;
    }

    int max_y = 0;
    for (int i = 0; i < tmp.nprims; i++) {
        const PopupDrawPrim* pr = &tmp.prims[i];
        float raw_bot = (pr->kind == 'r') ? (pr->b + pr->d) : (pr->b > pr->d ? pr->b : pr->d);
        if (!isfinite(raw_bot) || raw_bot < 0.0f)
            raw_bot = 0.0f;
        if (raw_bot > 4096.0f)
            raw_bot = 4096.0f;
        int bot = (int) ceilf(raw_bot);
        if (bot > max_y)
            max_y = bot;
    }
    tmp.gfx_h = (tmp.nprims > 0) ? (max_y + 8) : 0;

    *out = tmp;
    return (tmp.text[0] != '\0' || tmp.nprims > 0);

fallback:
    memset(&tmp, 0, sizeof(tmp));
    tmp.refresh_ms = -1;
    copy_raw_text(jp_ws(raw), tmp.text, sizeof(tmp.text));
    *out = tmp;
    return tmp.text[0] != '\0';
}

static void
compute_popup_size(const PopupResult* r, int* out_w, int* out_h) {
    int nlines = 0;
    int max_cols = 0;
    int cur_cols = 0;

    if (r->text[0]) {
        nlines = 1;
        for (const char* p = r->text; *p; p++) {
            unsigned char ch = (unsigned char) *p;
            if (ch == '\n') {
                if (cur_cols > max_cols)
                    max_cols = cur_cols;
                cur_cols = 0;
                nlines++;
            } else if (ch == '\r') {
                continue;
            } else if (ch < 0x80) {
                cur_cols++;
            } else if ((ch & 0xC0) != 0x80) {
                /* Approximate UTF-8 multibyte character as 2 cols */
                cur_cols += 2;
            }
        }
        if (cur_cols > max_cols)
            max_cols = cur_cols;
    }

    int w = r->req_w > 0 ? r->req_w : (max_cols * 8 + 28);
    int h = r->req_h > 0 ? r->req_h : (r->gfx_h + nlines * 18 + 24);
    if (w < POPUP_MIN_W) w = POPUP_MIN_W;
    if (w > POPUP_MAX_W) w = POPUP_MAX_W;
    if (h < POPUP_MIN_H) h = POPUP_MIN_H;
    if (h > POPUP_MAX_H) h = POPUP_MAX_H;
    *out_w = w;
    *out_h = h;
}

static void
popup_kill_child(void) {
    if (p_fd >= 0) {
        close(p_fd);
        p_fd = -1;
    }
    if (p_pgid > 0) {
        kill(-p_pgid, SIGKILL);
        p_pgid = -1;
    }
    p_len = 0;
    p_buf[0] = '\0';
}

static void
popup_launch(uint64_t now) {
    if (!p_cmd[0] || p_fd >= 0)
        return;
    int pfd[2];
    if (pipe(pfd) != 0)
        return;
    as_set_cloexec(pfd[0]);
    as_set_nonblock(pfd[0]);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid == 0) {
        shell_reset_child_signals();
        setpgid(0, 0);
        setenv("DWM_POPUP", "1", 1);
        char dir[512];
        expand_cwd(p_cwd, dir, sizeof(dir));
        if (chdir(dir) != 0) {
            /* ignore invalid cwd and keep inherited dir */
        }
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        execl("/bin/sh", "sh", "-c", p_cmd, (char*) NULL);
        _exit(127);
    }
    close(pfd[1]);
    setpgid(pid, pid);
    p_fd = pfd[0];
    p_pgid = pid;
    p_start_ms = now;
    p_len = 0;
    p_buf[0] = '\0';
}

static void
popup_on_close(AshellCtx* ctx) {
    (void) ctx;
    popup_kill_child();
    active_slot = -1;
    open_pending = 0;
    eff_interval_ms = 0;
    scroll_y = 0;
    content_h = 0;
}

static void
popup_on_render(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                int ox, int oy, int w, int h) {
    const as_theme* t = &ctx->theme;

    as_cairo_set_rgb(cr, t->bg_elevated);
    cairo_rectangle(cr, ox + 1, oy, w - 2, h - 1);
    cairo_fill(cr);

    as_rgb fg = t->fg_primary;
    if (strcmp(cur_res.level, "ok") == 0) fg = t->success;
    else if (strcmp(cur_res.level, "warn") == 0) fg = t->warning;
    else if (strcmp(cur_res.level, "err") == 0) fg = t->urgent;
    else if (strcmp(cur_res.level, "muted") == 0) fg = t->fg_muted;

    int base_x = ox + 12;
    int base_y = oy + 10;
    int line_h = 16;
    int mh = 0;
    as_measure_text(lo, t->font_mono, t->font_sm, 0, "Ag", NULL, &mh);
    if (mh + 3 > line_h)
        line_h = mh + 3;

    int nlines = 0;
    if (cur_res.text[0]) {
        nlines = 1;
        for (const char* p = cur_res.text; *p; p++) {
            if (*p == '\n')
                nlines++;
        }
    }
    content_h = 10 + cur_res.gfx_h + nlines * line_h + 12;
    int max_scroll = content_h - h;
    if (max_scroll < 0)
        max_scroll = 0;
    if (scroll_y > max_scroll)
        scroll_y = max_scroll;
    if (scroll_y < 0)
        scroll_y = 0;

    int gx = base_x;
    int gy = base_y - scroll_y;
    for (int i = 0; i < cur_res.nprims; i++) {
        const PopupDrawPrim* pr = &cur_res.prims[i];
        as_rgb pc = resolve_color(t, pr->col, t->accent);
        as_cairo_set_rgb(cr, pc);
        if (pr->kind == 'r') {
            cairo_rectangle(cr, gx + pr->a, gy + pr->b, pr->c, pr->d);
            if (pr->fill) {
                cairo_fill(cr);
            } else {
                cairo_set_line_width(cr, pr->lw > 0.1f ? pr->lw : 1.0);
                cairo_stroke(cr);
            }
        } else if (pr->kind == 'l') {
            cairo_set_line_width(cr, pr->lw > 0.1f ? pr->lw : 1.0);
            cairo_move_to(cr, gx + pr->a, gy + pr->b);
            cairo_line_to(cr, gx + pr->c, gy + pr->d);
            cairo_stroke(cr);
        }
    }

    int ty = gy + cur_res.gfx_h;
    int avail_w = (content_h > h) ? (w - 28) : (w - 22);
    if (avail_w < 40)
        avail_w = 40;

    if (cur_res.text[0]) {
        const char* line = cur_res.text;
        while (line) {
            const char* nl = strchr(line, '\n');
            char tmp[512];
            size_t len = nl ? (size_t) (nl - line) : strlen(line);
            while (len > 0 && line[len - 1] == '\r')
                len--;
            if (len >= sizeof(tmp)) {
                len = sizeof(tmp) - 1;
                while (len > 0 && ((unsigned char) line[len - 1] & 0xC0) == 0x80)
                    len--;
                if (len > 0 && ((unsigned char) line[len - 1] & 0x80) != 0)
                    len--;
            }
            memcpy(tmp, line, len);
            tmp[len] = '\0';

            if (ty + line_h >= oy && ty <= oy + h && tmp[0]) {
                as_draw_text(cr, lo, t->font_mono, t->font_sm, 0, fg,
                             base_x, ty, avail_w, tmp, NULL, NULL);
            }
            ty += line_h;
            if (!nl)
                break;
            line = nl + 1;
        }
    }

    if (content_h > h && h > 16) {
        int track_h = h - 8;
        int thumb_h = (track_h * h) / content_h;
        if (thumb_h < 20)
            thumb_h = 20;
        int thumb_y = oy + 4 + (int) (((double) scroll_y / (double) max_scroll) * (track_h - thumb_h));
        as_cairo_set_rgb(cr, t->accent);
        cairo_rectangle(cr, ox + w - 4, thumb_y, 2, thumb_h);
        cairo_fill(cr);
    }
}

static void
popup_on_click(AshellCtx* ctx, int x, int y, unsigned int btn) {
    (void) x;
    (void) y;
    if (btn == Button4) {
        scroll_y -= 36;
        if (scroll_y < 0)
            scroll_y = 0;
        page_mark_dirty(ctx);
    } else if (btn == Button5) {
        scroll_y += 36;
        page_mark_dirty(ctx);
    }
}

static void
popup_on_key(AshellCtx* ctx, XKeyEvent* kev) {
    KeySym ks = XLookupKeysym(kev, 0);
    if (ks == XK_r || ks == XK_R) {
        if (p_fd < 0 && p_cmd[0])
            popup_launch(as_now_ms());
    } else if (ks == XK_j || ks == XK_Down) {
        scroll_y += 24;
        page_mark_dirty(ctx);
    } else if (ks == XK_k || ks == XK_Up) {
        scroll_y -= 24;
        if (scroll_y < 0)
            scroll_y = 0;
        page_mark_dirty(ctx);
    }
}

void script_popup_init(AshellCtx* ctx) {
    (void) ctx;
    page_register(&popup_page_def);
}

void script_popup_toggle(AshellCtx* ctx, int slot_idx, const char* title,
                         const char* cmd, const char* cwd, int click_interval_ms) {
    if (!cmd || !cmd[0])
        return;

    if (active_slot == slot_idx && page_is_open("script_popup")) {
        page_close(ctx);
        return;
    }

    if (page_is_open("script_popup"))
        page_close(ctx);
    else
        popup_kill_child();
    active_slot = slot_idx;
    snprintf(p_cmd, sizeof(p_cmd), "%s", cmd);
    snprintf(p_cwd, sizeof(p_cwd), "%s", cwd ? cwd : "");
    snprintf(default_title, sizeof(default_title), "%s",
             (title && title[0]) ? title : "Script");
    snprintf(display_title, sizeof(display_title), "%s", default_title);
    cfg_interval_ms = click_interval_ms;
    eff_interval_ms = click_interval_ms;
    open_pending = 1;
    scroll_y = 0;
    popup_launch(as_now_ms());
}

int script_popup_fd(void) {
    return p_fd;
}

void script_popup_on_readable(AshellCtx* ctx) {
    if (p_fd < 0)
        return;

    for (;;) {
        if (p_len + 1 >= sizeof(p_buf)) {
            char sink[256];
            ssize_t r = read(p_fd, sink, sizeof(sink));
            if (r <= 0) {
                if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
                    return;
                break;
            }
            continue;
        }
        ssize_t r = read(p_fd, p_buf + p_len, sizeof(p_buf) - 1 - p_len);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                return;
            break;
        }
        if (r == 0)
            break;
        p_len += (size_t) r;
    }
    p_buf[p_len] = '\0';

    close(p_fd);
    p_fd = -1;
    p_pgid = -1;
    p_last_ms = as_now_ms();

    PopupResult next;
    int has_content = parse_popup_output(p_buf, &next);
    p_len = 0;
    p_buf[0] = '\0';

    if (!has_content) {
        if (open_pending) {
            open_pending = 0;
            active_slot = -1;
            eff_interval_ms = 0;
        }
        return;
    }

    cur_res = next;
    snprintf(display_title, sizeof(display_title), "%s",
             cur_res.title[0] ? cur_res.title : default_title);
    eff_interval_ms = (cur_res.refresh_ms >= 0) ? cur_res.refresh_ms : cfg_interval_ms;

    if (open_pending || !page_is_open("script_popup")) {
        int w = 340, h = 220;
        compute_popup_size(&cur_res, &w, &h);
        popup_page_def.w = w;
        popup_page_def.h = h;
        open_pending = 0;
        page_open(ctx, "script_popup");
    } else {
        page_mark_dirty(ctx);
    }
}

void script_popup_tick(AshellCtx* ctx, uint64_t now) {
    (void) ctx;
    if (p_fd >= 0) {
        if (now >= p_start_ms && now - p_start_ms >= POPUP_TIMEOUT_MS) {
            as_log("dwm-shell", "script popup timed out (>3s); SIGKILL pgid %ld",
                   (long) p_pgid);
            popup_kill_child();
            p_last_ms = now;
            if (open_pending) {
                open_pending = 0;
                active_slot = -1;
                eff_interval_ms = 0;
            }
        }
        return;
    }
    if (active_slot >= 0 && page_is_open("script_popup") && eff_interval_ms > 0) {
        if (now >= p_last_ms && now - p_last_ms >= (uint64_t) eff_interval_ms)
            popup_launch(now);
    }
}

int script_popup_next_timeout_ms(uint64_t now) {
    if (p_fd >= 0) {
        uint64_t elapsed = (now >= p_start_ms) ? (now - p_start_ms) : 0;
        return (elapsed >= POPUP_TIMEOUT_MS) ? 0 : (int) (POPUP_TIMEOUT_MS - elapsed);
    }
    if (active_slot >= 0 && page_is_open("script_popup") && eff_interval_ms > 0) {
        uint64_t elapsed = (now >= p_last_ms) ? (now - p_last_ms) : 0;
        uint64_t iv = (uint64_t) eff_interval_ms;
        return (elapsed >= iv) ? 0 : (int) (iv - elapsed);
    }
    return -1;
}

void script_popup_destroy(AshellCtx* ctx) {
    (void) ctx;
    popup_kill_child();
    active_slot = -1;
    open_pending = 0;
    eff_interval_ms = 0;
}
