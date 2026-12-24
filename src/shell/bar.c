/* dwm-shell/bar.c - Compact sharp-rectangle 0-Alpha dock bar with pluggable right modules,
 * multi-instance async exec:<name> plugins, crisp Cairo vector icons, and scrollable F/M tabs
 * supporting focus, minimize/hide, and close. */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/ipc.h"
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
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>

#define MAX_BAR_WINS 64
#define MAX_HITBOXES 160
#define MAX_MODULES 24
#define MAX_PLUGINS 16
#define MAX_SCRIPT_SLOTS 8
#define MAX_DRAW_PRIMS 64
#define SCRIPT_BUF_MAX 4096
#define TAB_BTN_W 16
#define TAB_MARQUEE_DELAY_MS 300

typedef struct {
    int index;
    char mode;
    int occupied;
    int urgent;
} BarTag;

typedef struct {
    unsigned long win_id;
    unsigned int tag_mask;
    char cls[64];
    char title[128];
    int is_focused;
    int is_hidden;
} BarWin;

typedef enum {
    HitLogo = 1,
    HitTag,
    HitLayout,
    HitTab,
    HitTabHide,
    HitTabClose,
    HitTabPrev,
    HitTabNext,
    HitQuickClip,
    HitQuickShot,
    HitQuickNotify,
    HitQuickLock,
    HitQuickSysmon,
    HitQuickReminder,
    HitClock,
    HitIme,
    HitPlugin,
    HitScript
} HitKind;

typedef struct {
    int x, y, w, h;
    HitKind kind;
    unsigned long arg;
} Hitbox;

typedef struct {
    char name[32];
    char cmd[256];
    char click_cmd[256];
    int interval_sec;
    int fd;
    pid_t pgid;
    uint64_t start_ms;
    uint64_t last_ms;
    char buf[128];
    size_t len;
    char text[128];
} ExecPlugin;

typedef struct {
    char kind; /* 'r' = rect, 'l' = line */
    float a, b, c, d;
    float lw;
    int fill;
    char col[24];
} ScriptDrawPrim;

typedef struct {
    char text[192];
    char level[16];
    int bar_pct; /* -1 = none, 0..100 */
    int gfx_w;
    int min_w;
    int nprims;
    ScriptDrawPrim prims[MAX_DRAW_PRIMS];
} ScriptResult;

typedef struct {
    char cmd[256];
    char cwd[256];
    char click_cmd[256];
    int click_interval_ms;
    int interval_ms;
    int min_w;
    int fd;
    pid_t pgid;
    uint64_t start_ms;
    uint64_t last_ms;
    char buf[SCRIPT_BUF_MAX];
    size_t len;
    ScriptResult res;
    int has_res;
} ScriptSlot;

typedef struct {
    Window win;
    as_surface surf;
    int mon_id;
    int x, y, w, h;
    int bottom;
    int tray_w;
    int tray_pos_x;
} ShellBar;

/* Single-monitor instantiation; ready for per-monitor bars[MAX_BARS] expansion. */
static ShellBar bars[1] = {{.win = None, .h = 22}};
static ShellMonRect active_mon = {0, 0, 0, 0, 0};

#define bar_win (bars[0].win)
#define bar_surf (bars[0].surf)
#define bar_h (bars[0].h)
#define bar_bottom (bars[0].bottom)
#define bar_tray_w (bars[0].tray_w)
#define bar_tray_pos_x (bars[0].tray_pos_x)
static Atom atom_state = None;

static int wm_tagcount = 9;
static unsigned int wm_active_mask = 1;
static BarTag wm_tags[AS_MAX_TAGS];
static BarWin wm_wins[MAX_BAR_WINS];
static int wm_nwins = 0;

static int tab_scroll = 0;
static int tab_area_x0 = 0;
static int tab_area_x1 = 0;

static Hitbox hitboxes[MAX_HITBOXES];
static int nhitboxes = 0;

/* Configured right modules & dynamic exec:<name> plugins */
static char right_mods[MAX_MODULES][40];
static int nright_mods = 0;
static ExecPlugin plugins[MAX_PLUGINS];
static int nplugins = 0;
static ScriptSlot scripts[MAX_SCRIPT_SLOTS];
static int nscripts = 0;
static int script_max_w = 240;

/* System stats (60s shared history for bar sparkline & sysmon popup) */
static uint64_t last_stat_ms = 0;
static unsigned long long prev_cpu_total = 0, prev_cpu_idle = 0;
static unsigned long long prev_net_rx = 0, prev_net_tx = 0;
static int has_prev_cpu = 0, has_prev_net = 0;
static ShellSysStats sys_stats;
static int stat_disk_pct = 0;
static double stat_disk_free_gb = 0.0;
static unsigned int stat_kbd_leds = 0;
static char stat_clock[32] = "00:00";

#define BAR_HIST 20
static int bar_island_style = 0;
static int bar_sparkline = 0;
static int bar_tab_width = 160;
static unsigned long tab_hover_win = 0;
static uint64_t tab_hover_since_ms = 0;
static uint64_t tab_hover_last_draw_ms = 0;
static int tab_hover_overflow = 0;

static double
tab_marquee_offset(uint64_t now, int overflow) {
    const uint64_t start_delay_ms = TAB_MARQUEE_DELAY_MS;
    const double speed_px_s = 45.0;
    const uint64_t end_pause_ms = 800;
    const uint64_t home_pause_ms = 600;
    if (overflow <= 0 || now <= tab_hover_since_ms)
        return 0.0;
    uint64_t elapsed = now - tab_hover_since_ms;
    if (elapsed < start_delay_ms)
        return 0.0;
    uint64_t travel_ms = (uint64_t) ((double) overflow * 1000.0 / speed_px_s);
    if (travel_ms < 1)
        travel_ms = 1;
    uint64_t period = travel_ms + end_pause_ms + travel_ms + home_pause_ms;
    uint64_t t = (elapsed - start_delay_ms) % period;
    if (t < travel_ms)
        return (double) overflow * ((double) t / (double) travel_ms);
    if (t < travel_ms + end_pause_ms)
        return (double) overflow;
    if (t < 2 * travel_ms + end_pause_ms)
        return (double) overflow *
               (1.0 - (double) (t - travel_ms - end_pause_ms) / (double) travel_ms);
    return 0.0;
}

static double
bar_nice_net_scale(double peak_kbs) {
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

/* ---------- Lightweight JSON extractors for _DWM_MODERN_STATE ---------- */

static const char*
json_obj_end(const char* ob) {
    int depth = 0, in_str = 0, esc = 0;
    for (const char* q = ob; *q; q++) {
        if (in_str) {
            if (esc)
                esc = 0;
            else if (*q == '\\')
                esc = 1;
            else if (*q == '"')
                in_str = 0;
            continue;
        }
        if (*q == '"') {
            in_str = 1;
            continue;
        }
        if (*q == '{')
            depth++;
        else if (*q == '}') {
            depth--;
            if (depth == 0)
                return q + 1;
        }
    }
    return NULL;
}

static const char*
find_json_int_in(const char* p, const char* end, const char* key, long* out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char* k = strstr(p, pat);
    if (!k || (end && k >= end)) return NULL;
    k += strlen(pat);
    *out = strtol(k, NULL, 10);
    return k;
}

static const char*
find_json_str_in(const char* p, const char* end, const char* key, char* out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char* k = strstr(p, pat);
    if (!k || (end && k >= end)) return NULL;
    k += strlen(pat);
    size_t i = 0;
    while (*k && *k != '"' && (!end || k < end) && i + 1 < cap) {
        if (*k == '\\' && k[1])
            k++;
        out[i++] = *k++;
    }
    out[i] = '\0';
    return k;
}

static const char*
find_json_int(const char* p, const char* key, long* out) {
    return find_json_int_in(p, NULL, key, out);
}

static const char*
find_json_str(const char* p, const char* key, char* out, size_t cap) {
    return find_json_str_in(p, NULL, key, out, cap);
}

static void
parse_wm_state(AshellCtx* ctx) {
    Atom da;
    int di;
    unsigned long nitems = 0, dl = 0;
    unsigned char* prop = NULL;
    if (XGetWindowProperty(ctx->dpy, ctx->root, atom_state, 0, 65536, False, AnyPropertyType,
                           &da, &di, &nitems, &dl, &prop) != Success ||
        !prop)
        return;

    const char* json = (const char*) prop;
    long v = 0;
    if (find_json_int(json, "tagcount", &v) && v >= 1 && v <= AS_MAX_TAGS)
        wm_tagcount = (int) v;
    unsigned int prev_mask = wm_active_mask;
    if (find_json_int(json, "active_tag_mask", &v)) {
        wm_active_mask = (unsigned int) v;
        if (wm_active_mask != prev_mask && page_is_any_open())
            page_close(ctx);
    }

    const char* mons_p = strstr(json, "\"monitors\":[");
    if (mons_p) {
        const char* p = mons_p + strlen("\"monitors\":[");
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')
                p++;
            if (*p != '{')
                break;
            const char* ob = p;
            const char* q = json_obj_end(ob);
            if (!q) break;
            const char* fp = strstr(ob, "\"focused\":1");
            if (fp && fp < q) {
                long mid = 0, mx = 0, my = 0, mw = 0, mh = 0;
                if (!find_json_int_in(ob, q, "id", &mid))
                    find_json_int_in(ob, q, "num", &mid);
                find_json_int_in(ob, q, "x", &mx);
                find_json_int_in(ob, q, "y", &my);
                find_json_int_in(ob, q, "w", &mw);
                find_json_int_in(ob, q, "h", &mh);
                if (mw > 0 && mh > 0) {
                    active_mon.id = (int) mid;
                    active_mon.x = (int) mx;
                    active_mon.y = (int) my;
                    active_mon.w = (int) mw;
                    active_mon.h = (int) mh;
                }
                break;
            }
            p = q;
        }
    }

    const char* tags_p = strstr(json, "\"tags\":[");
    const char* wins_p = strstr(json, "\"windows\":[");
    if (tags_p) {
        const char* p = tags_p;
        for (int i = 0; i < wm_tagcount; i++) {
            wm_tags[i] = (BarTag){i, 'T', 0, 0};
            const char* obj = strchr(p, '{');
            if (!obj || (wins_p && obj > wins_p))
                break;
            const char* end = json_obj_end(obj);
            if (!end) break;
            long idx = i, occ = 0, urg = 0;
            char mstr[8] = "T";
            find_json_int_in(obj, end, "index", &idx);
            find_json_str_in(obj, end, "mode", mstr, sizeof(mstr));
            find_json_int_in(obj, end, "occupied", &occ);
            find_json_int_in(obj, end, "urgent", &urg);
            if (idx >= 0 && idx < AS_MAX_TAGS) {
                wm_tags[idx].index = (int) idx;
                wm_tags[idx].mode = mstr[0] ? mstr[0] : 'T';
                wm_tags[idx].occupied = (int) occ;
                wm_tags[idx].urgent = (int) urg;
            }
            p = end;
        }
    }

    wm_nwins = 0;
    if (wins_p) {
        const char* p = wins_p;
        while (wm_nwins < MAX_BAR_WINS) {
            const char* obj = strchr(p, '{');
            if (!obj) break;
            const char* end = json_obj_end(obj);
            if (!end) break;
            BarWin* w = &wm_wins[wm_nwins];
            memset(w, 0, sizeof(*w));
            long wid = 0, tmask = 0, foc = 0, hid = 0;
            find_json_int_in(obj, end, "win_id", &wid);
            find_json_int_in(obj, end, "tag_mask", &tmask);
            find_json_str_in(obj, end, "class", w->cls, sizeof(w->cls));
            find_json_str_in(obj, end, "title", w->title, sizeof(w->title));
            find_json_int_in(obj, end, "is_focused", &foc);
            find_json_int_in(obj, end, "is_hidden", &hid);
            w->win_id = (unsigned long) wid;
            w->tag_mask = (unsigned int) tmask;
            w->is_focused = (int) foc;
            w->is_hidden = (int) hid;
            wm_nwins++;
            p = end;
        }
    }

    XFree(prop);
    ctx->dirty_bar = 1;
}

/* ---------- Pluggable module list & async exec:<name> plugins ---------- */

static void
plugin_abort(ExecPlugin* p) {
    if (p->pgid > 0) {
        kill(-p->pgid, SIGKILL);
        waitpid(p->pgid, NULL, WNOHANG);
        p->pgid = -1;
    }
    if (p->fd >= 0) {
        close(p->fd);
        p->fd = -1;
    }
    p->len = 0;
}

static void
plugins_clear(void) {
    for (int i = 0; i < nplugins; i++)
        plugin_abort(&plugins[i]);
    nplugins = 0;
}

static int
find_or_add_plugin(const AshellCtx* ctx, const char* pname) {
    for (int i = 0; i < nplugins; i++) {
        if (strcmp(plugins[i].name, pname) == 0)
            return i;
    }
    if (nplugins >= MAX_PLUGINS)
        return -1;
    ExecPlugin* p = &plugins[nplugins];
    memset(p, 0, sizeof(*p));
    p->fd = -1;
    p->pgid = -1;
    snprintf(p->name, sizeof(p->name), "%s", pname);

    char kcmd[96], kint[96], kclk[96];
    if (strcmp(pname, "default") == 0) {
        snprintf(kcmd, sizeof(kcmd), "bar.exec.cmd");
        snprintf(kint, sizeof(kint), "bar.exec.interval_sec");
        snprintf(kclk, sizeof(kclk), "bar.exec.click");
    } else {
        snprintf(kcmd, sizeof(kcmd), "bar.plugin.%s.cmd", pname);
        snprintf(kint, sizeof(kint), "bar.plugin.%s.interval_sec", pname);
        snprintf(kclk, sizeof(kclk), "bar.plugin.%s.click", pname);
    }
    snprintf(p->cmd, sizeof(p->cmd), "%s", as_cfg_get(&ctx->cfg, kcmd, ""));
    snprintf(p->click_cmd, sizeof(p->click_cmd), "%s", as_cfg_get(&ctx->cfg, kclk, ""));
    p->interval_sec = as_cfg_get_int(&ctx->cfg, kint, 5);
    if (p->interval_sec < 1) p->interval_sec = 1;
    return nplugins++;
}

static char*
trim_ws(char* s) {
    while (*s && isspace((unsigned char) *s)) s++;
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char) s[l - 1])) s[--l] = '\0';
    return s;
}

static void
script_abort(ScriptSlot* s) {
    if (s->pgid > 0) {
        kill(-s->pgid, SIGKILL);
        waitpid(s->pgid, NULL, WNOHANG);
        s->pgid = -1;
    }
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    s->len = 0;
}

static void
scripts_clear(void) {
    for (int i = 0; i < nscripts; i++)
        script_abort(&scripts[i]);
    nscripts = 0;
}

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

static void
load_scripts_cfg(const AshellCtx* ctx) {
    scripts_clear();
    int cnt = as_cfg_get_int(&ctx->cfg, "bar.scripts.count", 0);
    if (cnt < 0) cnt = 0;
    if (cnt > MAX_SCRIPT_SLOTS) cnt = MAX_SCRIPT_SLOTS;
    script_max_w = as_cfg_get_int(&ctx->cfg, "bar.scripts.max_w", 240);
    if (script_max_w < 32) script_max_w = 32;
    if (script_max_w > 640) script_max_w = 640;

    for (int i = 0; i < cnt; i++) {
        ScriptSlot* s = &scripts[i];
        memset(s, 0, sizeof(*s));
        s->fd = -1;
        s->pgid = -1;
        s->res.bar_pct = -1;

        char k[64];
        snprintf(k, sizeof(k), "bar.script.%d.cmd", i);
        snprintf(s->cmd, sizeof(s->cmd), "%s", as_cfg_get(&ctx->cfg, k, ""));
        snprintf(k, sizeof(k), "bar.script.%d.cwd", i);
        snprintf(s->cwd, sizeof(s->cwd), "%s", as_cfg_get(&ctx->cfg, k, ""));
        snprintf(k, sizeof(k), "bar.script.%d.click", i);
        snprintf(s->click_cmd, sizeof(s->click_cmd), "%s", as_cfg_get(&ctx->cfg, k, ""));
        snprintf(k, sizeof(k), "bar.script.%d.click_interval_ms", i);
        int civ = as_cfg_get_int(&ctx->cfg, k, 0);
        if (civ > 0) {
            if (civ < 500) civ = 500;
            if (civ > 60000) civ = 60000;
        } else {
            civ = 0;
        }
        s->click_interval_ms = civ;
        snprintf(k, sizeof(k), "bar.script.%d.interval_ms", i);
        int iv = as_cfg_get_int(&ctx->cfg, k, 2000);
        if (iv < 500) iv = 500;
        if (iv > 60000) iv = 60000;
        s->interval_ms = iv;
        snprintf(k, sizeof(k), "bar.script.%d.min_w", i);
        int mw = as_cfg_get_int(&ctx->cfg, k, 0);
        if (mw < 0) mw = 0;
        if (mw > script_max_w) mw = script_max_w;
        s->min_w = mw;
    }
    nscripts = cnt;
}

static void
load_modules_cfg(const AshellCtx* ctx) {
    plugins_clear();
    load_scripts_cfg(ctx);
    nright_mods = 0;
    bar_island_style = as_cfg_get_bool(&ctx->cfg, "bar.island_style", 0);
    bar_sparkline = as_cfg_get_bool(&ctx->cfg, "bar.sparkline", 0);
    bar_tab_width = as_cfg_get_int(&ctx->cfg, "bar.tab_width", 160);
    if (bar_tab_width < 80) bar_tab_width = 80;
    if (bar_tab_width > 360) bar_tab_width = 360;

    const char* spec = as_cfg_get(&ctx->cfg, "bar.modules.right",
                                  "kbd,scripts,tray,ime,sysmon,notify,clock");
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", spec);
    char* save = NULL;
    for (char* tok = strtok_r(buf, ",", &save); tok && nright_mods < MAX_MODULES;
         tok = strtok_r(NULL, ",", &save)) {
        char* s = trim_ws(tok);
        if (!s[0]) continue;
        snprintf(right_mods[nright_mods], sizeof(right_mods[0]), "%s", s);
        if (strcmp(s, "exec") == 0)
            find_or_add_plugin(ctx, "default");
        else if (strncmp(s, "exec:", 5) == 0 && s[5])
            find_or_add_plugin(ctx, s + 5);
        nright_mods++;
    }
}

static void
plugin_launch(ExecPlugin* p, uint64_t now) {
    if (!p->cmd[0] || p->fd >= 0)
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
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        execl("/bin/sh", "sh", "-c", p->cmd, (char*) NULL);
        _exit(127);
    }
    close(pfd[1]);
    setpgid(pid, pid);
    p->fd = pfd[0];
    p->pgid = pid;
    p->start_ms = now;
    p->len = 0;
    p->buf[0] = '\0';
}

static void
script_launch(ScriptSlot* s, uint64_t now) {
    if (!s->cmd[0] || s->fd >= 0)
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
        char wb[16], hb[16], dir[512];
        snprintf(wb, sizeof(wb), "%d", script_max_w);
        snprintf(hb, sizeof(hb), "%d", bar_h);
        setenv("DWM_SLOT_W", wb, 1);
        setenv("DWM_SLOT_H", hb, 1);
        expand_cwd(s->cwd, dir, sizeof(dir));
        if (chdir(dir) != 0) {
            /* ignore invalid cwd and keep inherited dir */
        }
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        execl("/bin/sh", "sh", "-c", s->cmd, (char*) NULL);
        _exit(127);
    }
    close(pfd[1]);
    setpgid(pid, pid);
    s->fd = pfd[0];
    s->pgid = pid;
    s->start_ms = now;
    s->len = 0;
    s->buf[0] = '\0';
}

/* ---------- Protocol A zero-heap JSON parser (text / level / bar / w / draw[r|l]) ---------- */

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
            else ch = esc;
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
jp_draw_obj(const char* p, ScriptDrawPrim* prim, int* out_valid) {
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

static int
parse_script_output(const char* raw, int max_w, ScriptResult* out) {
    ScriptResult tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.bar_pct = -1;

    const char* p = jp_ws(raw);
    if (*p != '{') {
        size_t n = 0;
        while (p[n] && p[n] != '\n' && p[n] != '\r' && n + 1 < sizeof(tmp.text)) {
            tmp.text[n] = p[n];
            n++;
        }
        while (n > 0 && (tmp.text[n - 1] == ' ' || tmp.text[n - 1] == '\t'))
            n--;
        tmp.text[n] = '\0';
        *out = tmp;
        return 1;
    }

    p = jp_ws(p + 1);
    if (*p == '}') {
        *out = tmp;
        return 1;
    }
    for (;;) {
        char key[24];
        p = jp_str(p, key, sizeof(key));
        if (!p) return 0;
        p = jp_ws(p);
        if (*p != ':') return 0;
        p = jp_ws(p + 1);

        if (strcmp(key, "text") == 0) {
            p = jp_str(p, tmp.text, sizeof(tmp.text));
        } else if (strcmp(key, "level") == 0) {
            p = jp_str(p, tmp.level, sizeof(tmp.level));
        } else if (strcmp(key, "bar") == 0) {
            double v = 0;
            p = jp_num(p, &v);
            if (p) {
                if (v < 0.0) v = 0.0;
                if (v > 100.0) v = 100.0;
                tmp.bar_pct = (int) (v + 0.5);
            }
        } else if (strcmp(key, "w") == 0) {
            double v = 0;
            p = jp_num(p, &v);
            if (p) {
                if (v < 0.0) v = 0.0;
                if (v > (double) max_w) v = (double) max_w;
                tmp.gfx_w = (int) (v + 0.5);
            }
        } else if (strcmp(key, "min_w") == 0) {
            double v = 0;
            p = jp_num(p, &v);
            if (p) {
                if (v < 0.0) v = 0.0;
                if (v > (double) max_w) v = (double) max_w;
                tmp.min_w = (int) (v + 0.5);
            }
        } else if (strcmp(key, "draw") == 0) {
            if (*p != '[') return 0;
            p = jp_ws(p + 1);
            if (*p == ']') {
                p++;
            } else {
                for (;;) {
                    ScriptDrawPrim prim;
                    int valid = 0;
                    p = jp_draw_obj(p, &prim, &valid);
                    if (!p) return 0;
                    if (valid && tmp.nprims < MAX_DRAW_PRIMS)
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
                    return 0;
                }
            }
        } else {
            p = jp_skip(p, 1);
        }
        if (!p) return 0;
        p = jp_ws(p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') break;
        return 0;
    }

    *out = tmp;
    return 1;
}

static as_rgb
resolve_slot_color(const as_theme* t, const char* c, as_rgb fallback) {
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

int bar_plugin_fds(int* out_fds, int cap) {
    int n = 0;
    for (int i = 0; i < nplugins && n < cap; i++) {
        if (plugins[i].fd >= 0)
            out_fds[n++] = plugins[i].fd;
    }
    for (int i = 0; i < nscripts && n < cap; i++) {
        if (scripts[i].fd >= 0)
            out_fds[n++] = scripts[i].fd;
    }
    return n;
}

int bar_next_timeout_ms(uint64_t now) {
    int best = -1;
    for (int i = 0; i < nscripts; i++) {
        ScriptSlot* s = &scripts[i];
        if (!s->cmd[0])
            continue;
        int rem = 0;
        if (s->fd >= 0) {
            uint64_t elapsed = (now >= s->start_ms) ? (now - s->start_ms) : 0;
            rem = (elapsed >= 3000) ? 0 : (int) (3000 - elapsed);
        } else if (s->last_ms == 0) {
            rem = 0;
        } else {
            uint64_t elapsed = (now >= s->last_ms) ? (now - s->last_ms) : 0;
            uint64_t iv = (uint64_t) s->interval_ms;
            rem = (elapsed >= iv) ? 0 : (int) (iv - elapsed);
        }
        if (best < 0 || rem < best)
            best = rem;
    }
    if (tab_hover_win != 0 && tab_hover_overflow > 0) {
        uint64_t elapsed = (now >= tab_hover_since_ms) ? (now - tab_hover_since_ms) : 0;
        int rem =
            (elapsed < TAB_MARQUEE_DELAY_MS) ? (int) (TAB_MARQUEE_DELAY_MS - elapsed) : 33;
        if (best < 0 || rem < best)
            best = rem;
    }
    return best;
}

static void
script_on_readable(AshellCtx* ctx, ScriptSlot* s) {
    for (;;) {
        if (s->len + 1 >= sizeof(s->buf)) {
            char sink[128];
            ssize_t r = read(s->fd, sink, sizeof(sink));
            if (r <= 0) {
                if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
                    return;
                break;
            }
            continue;
        }
        ssize_t r = read(s->fd, s->buf + s->len, sizeof(s->buf) - 1 - s->len);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                return;
            break;
        }
        if (r == 0)
            break;
        s->len += (size_t) r;
        s->buf[s->len] = '\0';
    }

    if (s->len > 0 && parse_script_output(s->buf, script_max_w, &s->res))
        s->has_res = 1;

    if (s->pgid > 0) {
        waitpid(s->pgid, NULL, WNOHANG);
        s->pgid = -1;
    }
    close(s->fd);
    s->fd = -1;
    ctx->dirty_bar = 1;
}

void bar_plugin_on_readable(AshellCtx* ctx, int fd) {
    for (int i = 0; i < nscripts; i++) {
        if (scripts[i].fd == fd) {
            script_on_readable(ctx, &scripts[i]);
            return;
        }
    }
    ExecPlugin* p = NULL;
    for (int i = 0; i < nplugins; i++) {
        if (plugins[i].fd == fd) {
            p = &plugins[i];
            break;
        }
    }
    if (!p)
        return;

    for (;;) {
        if (p->len + 1 >= sizeof(p->buf)) {
            char sink[64];
            ssize_t r = read(p->fd, sink, sizeof(sink));
            if (r <= 0) {
                if (r < 0 && (errno == EAGAIN || errno == EINTR))
                    return;
                break;
            }
            continue;
        }
        ssize_t r = read(p->fd, p->buf + p->len, sizeof(p->buf) - 1 - p->len);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                return;
            break;
        }
        if (r == 0)
            break;
        p->len += (size_t) r;
        p->buf[p->len] = '\0';
    }

    while (p->len > 0 && (p->buf[p->len - 1] == '\n' || p->buf[p->len - 1] == '\r'))
        p->buf[--p->len] = '\0';
    size_t ncopy = p->len < sizeof(p->text) - 1 ? p->len : sizeof(p->text) - 1;
    memcpy(p->text, p->buf, ncopy);
    p->text[ncopy] = '\0';

    if (p->pgid > 0) {
        waitpid(p->pgid, NULL, WNOHANG);
        p->pgid = -1;
    }
    close(p->fd);
    p->fd = -1;
    ctx->dirty_bar = 1;
}

/* ---------- System stats ---------- */

static void
sample_sys_stats(AshellCtx* ctx) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(stat_clock, sizeof(stat_clock), "%m-%d %H:%M", &tm);

    unsigned int leds = 0;
    if (XkbGetIndicatorState(ctx->dpy, XkbUseCoreKbd, &leds) == Success)
        stat_kbd_leds = leds;

    FILE* fp = fopen("/proc/stat", "r");
    if (fp) {
        unsigned long long u = 0, n = 0, s = 0, id = 0, io = 0, irq = 0, sirq = 0;
        if (fscanf(fp, "cpu %llu %llu %llu %llu %llu %llu %llu",
                   &u, &n, &s, &id, &io, &irq, &sirq) >= 4) {
            unsigned long long idle = id + io;
            unsigned long long total = u + n + s + idle + irq + sirq;
            if (has_prev_cpu && total > prev_cpu_total) {
                unsigned long long dt = total - prev_cpu_total;
                unsigned long long di = idle - prev_cpu_idle;
                sys_stats.cpu_pct = (int) (100ULL * (dt - di) / dt);
            }
            prev_cpu_total = total;
            prev_cpu_idle = idle;
            has_prev_cpu = 1;
        }
        fclose(fp);
    }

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
            sys_stats.ram_total_gb = (double) mtot / (1024.0 * 1024.0);
            sys_stats.ram_used_gb = (double) (mtot - mavail) / (1024.0 * 1024.0);
            sys_stats.ram_pct = (int) (100ULL * (mtot - mavail) / mtot);
        }
    }

    const char* dpath = as_cfg_get(&ctx->cfg, "bar.disk.paths", "/");
    struct statvfs stv;
    if (statvfs(dpath[0] ? dpath : "/", &stv) == 0 && stv.f_blocks > 0) {
        unsigned long long used = stv.f_blocks - stv.f_bavail;
        stat_disk_pct = (int) (100ULL * used / stv.f_blocks);
        stat_disk_free_gb = (double) stv.f_bavail * (double) stv.f_frsize / (1024.0 * 1024.0 * 1024.0);
    }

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
            sys_stats.net_rx_kbs = (double) (rx >= prev_net_rx ? rx - prev_net_rx : 0) / 1024.0;
            sys_stats.net_tx_kbs = (double) (tx >= prev_net_tx ? tx - prev_net_tx : 0) / 1024.0;
        }
        prev_net_rx = rx;
        prev_net_tx = tx;
        has_prev_net = 1;
    }

    if (sys_stats.nhist < SHELL_SYS_HIST) {
        sys_stats.cpu_hist[sys_stats.nhist] = sys_stats.cpu_pct;
        sys_stats.net_rx_hist[sys_stats.nhist] = sys_stats.net_rx_kbs;
        sys_stats.net_tx_hist[sys_stats.nhist] = sys_stats.net_tx_kbs;
        sys_stats.nhist++;
    } else {
        memmove(sys_stats.cpu_hist, sys_stats.cpu_hist + 1,
                sizeof(int) * (SHELL_SYS_HIST - 1));
        memmove(sys_stats.net_rx_hist, sys_stats.net_rx_hist + 1,
                sizeof(double) * (SHELL_SYS_HIST - 1));
        memmove(sys_stats.net_tx_hist, sys_stats.net_tx_hist + 1,
                sizeof(double) * (SHELL_SYS_HIST - 1));
        sys_stats.cpu_hist[SHELL_SYS_HIST - 1] = sys_stats.cpu_pct;
        sys_stats.net_rx_hist[SHELL_SYS_HIST - 1] = sys_stats.net_rx_kbs;
        sys_stats.net_tx_hist[SHELL_SYS_HIST - 1] = sys_stats.net_tx_kbs;
    }
}

/* ---------- Dock window & EWMH strut ---------- */

ShellMonRect
shell_get_active_monitor_rect(const AshellCtx* ctx) {
    if (active_mon.w > 0 && active_mon.h > 0)
        return active_mon;
    ShellMonRect r = {0, 0, 0, ctx ? ctx->sw : 0, ctx ? ctx->sh : 0};
    return r;
}

const ShellSysStats*
bar_sys_stats(void) {
    return &sys_stats;
}

static void
apply_bar_strut(AshellCtx* ctx) {
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    Atom a_type = XInternAtom(ctx->dpy, "_NET_WM_WINDOW_TYPE", False);
    Atom a_dock = XInternAtom(ctx->dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
    XChangeProperty(ctx->dpy, bar_win, a_type, XA_ATOM, 32, PropModeReplace,
                    (unsigned char*) &a_dock, 1);

    unsigned long strut[12] = {0};
    if (bar_bottom) {
        strut[3] = (unsigned long) bar_h;
        strut[10] = (unsigned long) MAX(0, mr.x);
        strut[11] = (unsigned long) MAX(0, mr.x + mr.w - 1);
    } else {
        strut[2] = (unsigned long) bar_h;
        strut[8] = (unsigned long) MAX(0, mr.x);
        strut[9] = (unsigned long) MAX(0, mr.x + mr.w - 1);
    }
    Atom a_sp = XInternAtom(ctx->dpy, "_NET_WM_STRUT_PARTIAL", False);
    Atom a_s = XInternAtom(ctx->dpy, "_NET_WM_STRUT", False);
    XChangeProperty(ctx->dpy, bar_win, a_sp, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char*) strut, 12);
    XChangeProperty(ctx->dpy, bar_win, a_s, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char*) strut, 4);
}

void bar_init(AshellCtx* ctx) {
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    bar_h = as_cfg_get_int(&ctx->cfg, "bar.height", 22);
    if (bar_h < 18) bar_h = 18;
    if (bar_h > 36) bar_h = 36;
    bar_bottom = (strcmp(as_cfg_get(&ctx->cfg, "bar.position", "top"), "bottom") == 0);
    load_modules_cfg(ctx);

    bars[0].mon_id = mr.id;
    bars[0].x = mr.x;
    bars[0].y = bar_bottom ? (mr.y + mr.h - bar_h) : mr.y;
    bars[0].w = mr.w;
    XSetWindowAttributes swa;
    swa.background_pixel = ctx->theme.bg_bar.pixel;
    swa.event_mask =
        ExposureMask | ButtonPressMask | PointerMotionMask | LeaveWindowMask | StructureNotifyMask;
    bar_win = XCreateWindow(ctx->dpy, ctx->root, bars[0].x, bars[0].y,
                            (unsigned int) bars[0].w, (unsigned int) bar_h, 0,
                            CopyFromParent, InputOutput, CopyFromParent,
                            CWBackPixel | CWEventMask, &swa);

    XClassHint ch = {"dwm-shell-bar", "dwm-shell"};
    XSetClassHint(ctx->dpy, bar_win, &ch);
    XStoreName(ctx->dpy, bar_win, "dwm-shell-bar");
    apply_bar_strut(ctx);

    as_surface_init(&bar_surf, ctx->dpy, ctx->screen, bar_win, bars[0].w, bar_h);
    XMapWindow(ctx->dpy, bar_win);

    atom_state = XInternAtom(ctx->dpy, AS_ATOM_STATE, False);
    XSelectInput(ctx->dpy, ctx->root, PropertyChangeMask | StructureNotifyMask);

    parse_wm_state(ctx);
    sample_sys_stats(ctx);
    last_stat_ms = as_now_ms();
    ctx->dirty_bar = 1;
}

void bar_reload(AshellCtx* ctx) {
    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    bar_h = as_cfg_get_int(&ctx->cfg, "bar.height", 22);
    if (bar_h < 18) bar_h = 18;
    if (bar_h > 36) bar_h = 36;
    bar_bottom = (strcmp(as_cfg_get(&ctx->cfg, "bar.position", "top"), "bottom") == 0);
    load_modules_cfg(ctx);

    bars[0].mon_id = mr.id;
    bars[0].x = mr.x;
    bars[0].y = bar_bottom ? (mr.y + mr.h - bar_h) : mr.y;
    bars[0].w = mr.w;
    XMoveResizeWindow(ctx->dpy, bar_win, bars[0].x, bars[0].y,
                      (unsigned int) bars[0].w, (unsigned int) bar_h);
    apply_bar_strut(ctx);
    as_surface_resize(&bar_surf, bars[0].w, bar_h);
    ctx->dirty_bar = 1;
}

void bar_tick(AshellCtx* ctx, uint64_t now) {
    for (int i = 0; i < nplugins; i++) {
        ExecPlugin* p = &plugins[i];
        if (p->fd >= 0 && now - p->start_ms >= 3000) {
            as_log("dwm-shell", "bar.plugin.%s timed out (>3s); SIGKILL pgid %ld",
                   p->name, (long) p->pgid);
            plugin_abort(p);
            p->last_ms = now;
        }
        if (p->cmd[0] && p->fd < 0 &&
            (p->last_ms == 0 || now - p->last_ms >= (uint64_t) p->interval_sec * 1000ULL)) {
            p->last_ms = now;
            plugin_launch(p, now);
        }
    }
    for (int i = 0; i < nscripts; i++) {
        ScriptSlot* s = &scripts[i];
        if (s->fd >= 0 && now - s->start_ms >= 3000) {
            as_log("dwm-shell", "bar.script.%d timed out (>3s); SIGKILL pgid %ld",
                   i, (long) s->pgid);
            script_abort(s);
            s->last_ms = now;
        }
        if (s->cmd[0] && s->fd < 0 &&
            (s->last_ms == 0 || now - s->last_ms >= (uint64_t) s->interval_ms)) {
            s->last_ms = now;
            script_launch(s, now);
        }
    }

    if (now - last_stat_ms >= 1000) {
        last_stat_ms = now;
        sample_sys_stats(ctx);
        ctx->dirty_bar = 1;
    }
    if (tab_hover_win != 0 && tab_hover_overflow > 0) {
        uint64_t elapsed = (now >= tab_hover_since_ms) ? (now - tab_hover_since_ms) : 0;
        if (elapsed >= TAB_MARQUEE_DELAY_MS &&
            (tab_hover_last_draw_ms == 0 || now - tab_hover_last_draw_ms >= 30)) {
            tab_hover_last_draw_ms = now;
            ctx->dirty_bar = 1;
        }
    }
}

static void
add_hitbox(int x, int y, int w, int h, HitKind kind, unsigned long arg) {
    if (nhitboxes < MAX_HITBOXES)
        hitboxes[nhitboxes++] = (Hitbox){x, y, w, h, kind, arg};
}

static void
draw_sep(cairo_t* cr, int x, int h, as_rgb col) {
    as_cairo_set_rgb(cr, col);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, x + 0.5, 4.0);
    cairo_line_to(cr, x + 0.5, h - 4.0);
    cairo_stroke(cr);
}

static void
format_net_compact(double kbs, char* out, size_t cap) {
    if (kbs < 999.5) {
        snprintf(out, cap, "%.0fK", kbs);
        return;
    }
    double mbs = kbs / 1024.0;
    if (mbs < 9.95) {
        snprintf(out, cap, "%.1fM", mbs);
    } else if (mbs < 999.5) {
        snprintf(out, cap, "%.0fM", mbs);
    } else {
        double gbs = mbs / 1024.0;
        if (gbs < 9.95)
            snprintf(out, cap, "%.1fG", gbs);
        else
            snprintf(out, cap, "%.0fG", gbs);
    }
}

typedef struct {
    int cy0;
    int ch;
    int y;
    int h;
    int pad_x;
    int gap;
    double radius;
} BarIslandMetrics;

static BarIslandMetrics
bar_island_metrics(const as_theme* t, int h, int bottom) {
    BarIslandMetrics m;
    m.cy0 = bottom ? 1 : 0;
    m.ch = h - 1;
    if (h <= 20) {
        m.y = m.cy0 + 1;
        m.h = m.ch - 2;
    } else {
        m.y = m.cy0 + 2;
        m.h = m.ch - 4;
    }
    if (m.h < 6)
        m.h = 6;

    double r = as_inner_eff_radius(32.0, (double) m.h, t->inner_radius, t->inner_shape);
    if (t->inner_shape == AS_INNER_CHAMFER && r > (double) m.h * 0.22)
        r = (double) m.h * 0.22;
    m.radius = r;

    int shape_pad = (t->inner_shape == AS_INNER_RECT) ? 0 : (int) ceil(r * 0.6);
    m.pad_x = 5 + shape_pad;
    m.gap = bar_island_style ? 4 : 0;
    return m;
}

static double
bar_text_y(const BarIslandMetrics* m, int th) {
    return (double) m->cy0 + ((double) m->ch - (double) th) * 0.5;
}

static void
bar_draw_island(cairo_t* cr, const as_theme* t, const BarIslandMetrics* m,
                int x, int w, as_rgb fill, as_rgb stroke) {
    as_fill_inner_shape(cr, x, m->y, w, m->h, m->radius, t->inner_shape, fill, stroke, 1.0);
}

static int
render_script_slots(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                    const BarIslandMetrics* im, int rx, int lx, int h, double fsz) {
    const as_theme* t = &ctx->theme;
    int px = bar_island_style ? im->pad_x : 5;
    for (int i = nscripts - 1; i >= 0; i--) {
        ScriptSlot* s = &scripts[i];
        if (!s->has_res)
            continue;
        int gw = s->res.gfx_w;
        if (gw < 0) gw = 0;
        if (gw > script_max_w) gw = script_max_w;
        int tw = 0, th = 0;
        if (s->res.text[0])
            as_measure_text(lo, t->font_mono, fsz, 0, s->res.text, &tw, &th);
        if (gw <= 0 && tw <= 0)
            continue;
        int gap = (gw > 0 && tw > 0) ? 5 : 0;
        int content_w = px + gw + gap + tw + px;
        int min_w = MAX(s->min_w, s->res.min_w);
        int bw = MAX(content_w, min_w);
        if (rx - bw <= lx + 40)
            break;
        rx -= bw;

        if (bar_island_style)
            bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->border_subtle);

        as_rgb fg = resolve_slot_color(t, s->res.level, t->fg_primary);
        int gx = rx + px;
        if (gw > 0 && s->res.nprims > 0) {
            cairo_save(cr);
            cairo_rectangle(cr, gx, im->cy0, gw, im->ch);
            cairo_clip(cr);
            cairo_translate(cr, gx, im->cy0);
            for (int k = 0; k < s->res.nprims; k++) {
                const ScriptDrawPrim* pr = &s->res.prims[k];
                as_rgb pc = resolve_slot_color(t, pr->col, fg);
                as_cairo_set_rgb(cr, pc);
                if (pr->kind == 'r') {
                    cairo_rectangle(cr, pr->a, pr->b, pr->c, pr->d);
                    if (pr->fill) {
                        cairo_fill(cr);
                    } else {
                        cairo_set_line_width(cr, pr->lw > 0.1f ? pr->lw : 1.0);
                        cairo_stroke(cr);
                    }
                } else if (pr->kind == 'l') {
                    cairo_set_line_width(cr, pr->lw > 0.1f ? pr->lw : 1.0);
                    cairo_move_to(cr, pr->a, pr->b);
                    cairo_line_to(cr, pr->c, pr->d);
                    cairo_stroke(cr);
                }
            }
            cairo_restore(cr);
        }
        if (s->res.text[0]) {
            as_draw_text(cr, lo, t->font_mono, fsz, 0, fg,
                         gx + gw + gap, bar_text_y(im, th), 0, s->res.text, NULL, NULL);
        }
        if (s->res.bar_pct >= 0) {
            as_rgb bc = s->res.level[0] ? fg : t->accent;
            if (bar_island_style) {
                int bin = (int) ceil(im->radius);
                int avail = bw - 2 * bin;
                int bar_w = (avail > 0) ? (avail * s->res.bar_pct) / 100 : 0;
                if (bar_w > 0) {
                    as_cairo_set_rgb(cr, bc);
                    cairo_rectangle(cr, rx + bin, im->y + im->h - 3, bar_w, 2);
                    cairo_fill(cr);
                }
            } else {
                int bar_w = (bw * s->res.bar_pct) / 100;
                if (bar_w > 0) {
                    as_cairo_set_rgb(cr, bc);
                    cairo_rectangle(cr, rx, im->cy0 + im->ch - 2, bar_w, 2);
                    cairo_fill(cr);
                }
            }
        }
        if (s->click_cmd[0])
            add_hitbox(rx, 0, bw, h, HitScript, (unsigned long) i);
        if (bar_island_style)
            rx -= im->gap;
        else
            draw_sep(cr, rx, h, t->border_subtle);
    }
    return rx;
}

static int
render_right_module(AshellCtx* ctx, cairo_t* cr, PangoLayout* lo,
                    const BarIslandMetrics* im, const char* mod,
                    int rx, int h, double fsz, int* new_tray_x) {
    const as_theme* t = &ctx->theme;
    int icon_sz = (h >= 22) ? 14 : 12;
    int btn_w = icon_sz + 8;

    if (strcmp(mod, "clock") == 0) {
        int tw = 0, th = 0;
        as_measure_text(lo, t->font_mono, fsz, 1, stat_clock, &tw, &th);
        int bw = tw + 12;
        rx -= bw;
        as_cairo_set_rgb(cr, t->bg_surface);
        cairo_rectangle(cr, rx, im->cy0, bw, im->ch);
        cairo_fill(cr);
        as_draw_text(cr, lo, t->font_mono, fsz, 1, t->fg_primary,
                     rx + 6, bar_text_y(im, th), 0, stat_clock, NULL, NULL);
        add_hitbox(rx, 0, bw, h, HitClock, 0);
        if (bar_island_style)
            rx -= im->gap;
        return rx;
    }
    if (strcmp(mod, "lock") == 0 || strcmp(mod, "shot") == 0 ||
        strcmp(mod, "clip") == 0 || strcmp(mod, "notify") == 0 ||
        strcmp(mod, "sysmon") == 0) {
        rx -= btn_w;
        as_icon_kind ik = AS_ICON_LOCK;
        HitKind hk = HitQuickLock;
        as_rgb col = t->fg_secondary;
        if (strcmp(mod, "shot") == 0) {
            ik = AS_ICON_SHOT;
            hk = HitQuickShot;
        } else if (strcmp(mod, "clip") == 0) {
            ik = AS_ICON_CLIP;
            hk = HitQuickClip;
        } else if (strcmp(mod, "sysmon") == 0) {
            ik = AS_ICON_MONITOR;
            hk = HitQuickSysmon;
        } else if (strcmp(mod, "notify") == 0) {
            ik = AS_ICON_NOTIFY;
            hk = HitQuickNotify;
            if (notify_dnd())
                col = t->fg_muted;
            else if (notify_unread_count() > 0)
                col = t->brand;
        }
        as_draw_icon(cr, ik, rx + (btn_w - icon_sz) * 0.5,
                     im->cy0 + (im->ch - icon_sz) * 0.5, icon_sz, col);
        if (hk == HitQuickNotify && notify_unread_count() > 0) {
            as_cairo_set_rgb(cr, t->urgent);
            cairo_rectangle(cr, rx + btn_w - 6, im->cy0 + 3, 4, 4);
            cairo_fill(cr);
        }
        add_hitbox(rx, 0, btn_w, h, hk, 0);
        return rx;
    }
    if (strcmp(mod, "tray") == 0) {
        if (bar_tray_w > 0) {
            int px = bar_island_style ? im->pad_x : 4;
            int bw = bar_tray_w + px * 2;
            rx -= bw;
            bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->border_subtle);
            *new_tray_x = rx + px;
            rx -= (bar_island_style ? im->gap : 2);
        }
        return rx;
    }
    if (strcmp(mod, "ime") == 0) {
        int tw = 0, th = 0;
        as_measure_text(lo, t->font_mono, fsz, 1, ctx->ime_label, &tw, &th);
        int px = bar_island_style ? im->pad_x : 5;
        int bw = tw + px * 2;
        rx -= bw;
        if (bar_island_style)
            bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->border_subtle);
        as_draw_text(cr, lo, t->font_mono, fsz, 1, t->brand,
                     rx + px, bar_text_y(im, th), 0, ctx->ime_label, NULL, NULL);
        add_hitbox(rx, 0, bw, h, HitIme, 0);
        if (bar_island_style)
            rx -= im->gap;
        else
            draw_sep(cr, rx, h, t->border_subtle);
        return rx;
    }
    if (strcmp(mod, "net") == 0) {
        char txs[16], rxs[16];
        format_net_compact(sys_stats.net_tx_kbs, txs, sizeof(txs));
        format_net_compact(sys_stats.net_rx_kbs, rxs, sizeof(rxs));

        int slot_w = 0, tw1 = 0, th1 = 0, tw2 = 0, th2 = 0;
        as_measure_text(lo, t->font_mono, fsz, 0, "888K", &slot_w, NULL);
        as_measure_text(lo, t->font_mono, fsz, 0, txs, &tw1, &th1);
        as_measure_text(lo, t->font_mono, fsz, 0, rxs, &tw2, &th2);
        int sw1 = (tw1 > slot_w) ? tw1 : slot_w;
        int sw2 = (tw2 > slot_w) ? tw2 : slot_w;
        int asz = 11;
        int px = bar_island_style ? im->pad_x : 6;
        int sp_n = MIN(sys_stats.nhist, BAR_HIST);
        int show_sp = (bar_sparkline && sp_n >= 2);
        int sp_w = show_sp ? 30 : 0;
        int bw = sp_w + px + asz + 2 + sw1 + 6 + asz + 2 + sw2 + px;
        rx -= bw;

        if (bar_island_style)
            bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->border_subtle);
        if (show_sp) {
            double tmp[BAR_HIST];
            double peak = 0.0;
            int off = sys_stats.nhist - sp_n;
            for (int i = 0; i < sp_n; i++) {
                tmp[i] = sys_stats.net_rx_hist[off + i] + sys_stats.net_tx_hist[off + i];
                if (tmp[i] > peak)
                    peak = tmp[i];
            }
            as_draw_sparkline(cr, rx + px, im->y + 2, 26, im->h - 4, tmp, sp_n,
                              bar_nice_net_scale(peak), t->brand, t->accent_soft);
        }
        int cx = rx + px + sp_w;
        as_draw_icon(cr, AS_ICON_UP, cx, im->cy0 + (im->ch - asz) * 0.5, asz, t->warning);
        cx += asz + 2;
        as_draw_text(cr, lo, t->font_mono, fsz, 0, t->fg_secondary,
                     cx + (sw1 - tw1), bar_text_y(im, th1), 0, txs, NULL, NULL);
        cx += sw1 + 6;
        as_draw_icon(cr, AS_ICON_DOWN, cx, im->cy0 + (im->ch - asz) * 0.5, asz, t->brand);
        cx += asz + 2;
        as_draw_text(cr, lo, t->font_mono, fsz, 0, t->fg_secondary,
                     cx + (sw2 - tw2), bar_text_y(im, th2), 0, rxs, NULL, NULL);
        add_hitbox(rx, 0, bw, h, HitQuickSysmon, 0);
        if (bar_island_style)
            rx -= im->gap;
        else
            draw_sep(cr, rx, h, t->border_subtle);
        return rx;
    }
    if (strcmp(mod, "cpu") == 0 || strcmp(mod, "ram") == 0 ||
        strcmp(mod, "disk") == 0 || strcmp(mod, "sys") == 0) {
        int is_sys = (strcmp(mod, "sys") == 0);
        int is_cpu = (strcmp(mod, "cpu") == 0);
        int is_ram = (strcmp(mod, "ram") == 0);
        const char* lbl1 = is_ram ? "RAM" : (is_cpu || is_sys ? "CPU" : "DSK");
        char val1[24], val2[24];
        const char* tmpl1 = is_cpu || is_ram || is_sys ? "100%" : "999G";
        as_rgb col1 = t->fg_primary;
        as_rgb col2 = t->fg_primary;

        if (is_cpu || is_sys) {
            snprintf(val1, sizeof(val1), "%d%%", sys_stats.cpu_pct);
            if (sys_stats.cpu_pct >= 85) col1 = t->urgent;
            else if (sys_stats.cpu_pct >= 70) col1 = t->warning;
        } else if (is_ram) {
            snprintf(val1, sizeof(val1), "%d%%", sys_stats.ram_pct);
            if (sys_stats.ram_pct >= 85) col1 = t->urgent;
            else if (sys_stats.ram_pct >= 70) col1 = t->warning;
        } else {
            if (stat_disk_free_gb >= 1024.0)
                snprintf(val1, sizeof(val1), "%.1fT", stat_disk_free_gb / 1024.0);
            else
                snprintf(val1, sizeof(val1), "%.0fG", stat_disk_free_gb);
            if (stat_disk_pct >= 90) col1 = t->urgent;
            else if (stat_disk_pct >= 75) col1 = t->warning;
        }

        int lw1 = 0, lh1 = 0, vw1 = 0, vh1 = 0, tw1 = 0;
        as_measure_text(lo, t->font_mono, fsz, 0, lbl1, &lw1, &lh1);
        as_measure_text(lo, t->font_mono, fsz, 0, val1, &vw1, &vh1);
        as_measure_text(lo, t->font_mono, fsz, 0, tmpl1, &tw1, NULL);
        int sw1 = MAX(vw1, tw1);

        int lw2 = 0, lh2 = 0, vw2 = 0, vh2 = 0, tw2 = 0, sw2 = 0;
        if (is_sys) {
            snprintf(val2, sizeof(val2), "%d%%", sys_stats.ram_pct);
            if (sys_stats.ram_pct >= 85) col2 = t->urgent;
            else if (sys_stats.ram_pct >= 70) col2 = t->warning;
            as_measure_text(lo, t->font_mono, fsz, 0, "RAM", &lw2, &lh2);
            as_measure_text(lo, t->font_mono, fsz, 0, val2, &vw2, &vh2);
            as_measure_text(lo, t->font_mono, fsz, 0, "100%", &tw2, NULL);
            sw2 = MAX(vw2, tw2);
        }

        int px = bar_island_style ? im->pad_x : 5;
        int sp_n = MIN(sys_stats.nhist, BAR_HIST);
        int show_sp = (bar_sparkline && sp_n >= 2 && (is_cpu || is_sys));
        int sp_w = show_sp ? 30 : 0;
        int body_w = lw1 + 3 + sw1 + (is_sys ? (6 + lw2 + 3 + sw2) : 0);
        int bw = sp_w + px + body_w + px;
        rx -= bw;

        if (bar_island_style)
            bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->border_subtle);
        if (show_sp) {
            double tmp[BAR_HIST];
            int off = sys_stats.nhist - sp_n;
            for (int i = 0; i < sp_n; i++)
                tmp[i] = (double) sys_stats.cpu_hist[off + i];
            as_draw_sparkline(cr, rx + px, im->y + 2, 26, im->h - 4, tmp, sp_n, 100.0,
                              t->accent, t->accent_soft);
        }

        int cx = rx + px + sp_w;
        as_draw_text(cr, lo, t->font_mono, fsz, 0, t->fg_muted,
                     cx, bar_text_y(im, lh1), 0, lbl1, NULL, NULL);
        cx += lw1 + 3;
        as_draw_text(cr, lo, t->font_mono, fsz, 0, col1,
                     cx + (sw1 - vw1), bar_text_y(im, vh1), 0, val1, NULL, NULL);
        if (is_sys) {
            cx += sw1 + 6;
            as_draw_text(cr, lo, t->font_mono, fsz, 0, t->fg_muted,
                         cx, bar_text_y(im, lh2), 0, "RAM", NULL, NULL);
            cx += lw2 + 3;
            as_draw_text(cr, lo, t->font_mono, fsz, 0, col2,
                         cx + (sw2 - vw2), bar_text_y(im, vh2), 0, val2, NULL, NULL);
        }
        add_hitbox(rx, 0, bw, h, HitQuickSysmon, 0);
        if (bar_island_style)
            rx -= im->gap;
        else
            draw_sep(cr, rx, h, t->border_subtle);
        return rx;
    }
    if (strcmp(mod, "reminder") == 0) {
        int cnt = reminder_active_count();
        char rbuf[24];
        if (cnt > 0)
            snprintf(rbuf, sizeof(rbuf), "REM(%d)", cnt);
        else
            snprintf(rbuf, sizeof(rbuf), "REM");
        int tw = 0, th = 0;
        as_measure_text(lo, t->font_mono, fsz, cnt > 0, rbuf, &tw, &th);
        int px = bar_island_style ? im->pad_x : 5;
        int bw = tw + px * 2;
        rx -= bw;
        if (bar_island_style)
            bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->border_subtle);
        as_draw_text(cr, lo, t->font_mono, fsz, cnt > 0,
                     cnt > 0 ? t->brand : t->fg_secondary,
                     rx + px, bar_text_y(im, th), 0, rbuf, NULL, NULL);
        add_hitbox(rx, 0, bw, h, HitQuickReminder, 0);
        if (bar_island_style)
            rx -= im->gap;
        else
            draw_sep(cr, rx, h, t->border_subtle);
        return rx;
    }
    if (strcmp(mod, "kbd") == 0) {
        if (!(stat_kbd_leds & 3U))
            return rx;
        const char* kl = ((stat_kbd_leds & 3U) == 3U) ? "CAPS NUM"
                                                      : ((stat_kbd_leds & 1U) ? "CAPS" : "NUM");
        int tw = 0, th = 0;
        as_measure_text(lo, t->font_mono, fsz, 1, kl, &tw, &th);
        int px = bar_island_style ? im->pad_x : 5;
        int bw = tw + px * 2;
        rx -= bw;
        if (bar_island_style) {
            bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->warning);
        } else {
            as_cairo_set_rgb(cr, t->bg_surface);
            cairo_rectangle(cr, rx, im->cy0, bw, im->ch);
            cairo_fill(cr);
        }
        as_draw_text(cr, lo, t->font_mono, fsz, 1, t->warning,
                     rx + px, bar_text_y(im, th), 0, kl, NULL, NULL);
        if (bar_island_style)
            rx -= im->gap;
        else
            draw_sep(cr, rx, h, t->border_subtle);
        return rx;
    }
    if (strcmp(mod, "exec") == 0 || strncmp(mod, "exec:", 5) == 0) {
        const char* pname = (mod[4] == ':') ? (mod + 5) : "default";
        for (int i = 0; i < nplugins; i++) {
            if (strcmp(plugins[i].name, pname) == 0 && plugins[i].text[0] != '\0') {
                int tw = 0, th = 0;
                as_measure_text(lo, t->font_mono, fsz, 0, plugins[i].text, &tw, &th);
                int px = bar_island_style ? im->pad_x : 5;
                int bw = tw + px * 2;
                rx -= bw;
                if (bar_island_style)
                    bar_draw_island(cr, t, im, rx, bw, t->bg_surface, t->border_subtle);
                as_draw_text(cr, lo, t->font_mono, fsz, 0, t->fg_primary,
                             rx + px, bar_text_y(im, th), 0, plugins[i].text, NULL, NULL);
                if (plugins[i].click_cmd[0])
                    add_hitbox(rx, 0, bw, h, HitPlugin, (unsigned long) i);
                if (bar_island_style)
                    rx -= im->gap;
                else
                    draw_sep(cr, rx, h, t->border_subtle);
                return rx;
            }
        }
    }
    return rx;
}

void bar_render(AshellCtx* ctx) {
    ctx->dirty_bar = 0;
    if (bar_win == None)
        return;

    cairo_t* cr = bar_surf.cr;
    PangoLayout* lo = bar_surf.layout;
    const as_theme* t = &ctx->theme;
    int w = bar_surf.w;
    int h = bar_surf.h;
    double max_fsz = (h <= 18) ? 10.0 : (h <= 20) ? 10.5
                                    : (h <= 22)   ? 11.5
                                                  : t->font_sm;
    double fsz = (t->font_sm > max_fsz) ? max_fsz : t->font_sm;
    BarIslandMetrics im = bar_island_metrics(t, h, bar_bottom);
    nhitboxes = 0;

    as_fill_panel(cr, 0, 0, w, h, t->bg_bar, t->border_subtle, 0.0, t->surface_style);
    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    double div_y = bar_bottom ? 0.5 : (h - 0.5);
    cairo_move_to(cr, 0, div_y);
    cairo_line_to(cr, w, div_y);
    cairo_stroke(cr);

    int lx = 0;

    /* 1. Left: 3c1 Brand Logo (opens Win7-style menu) */
    int logo_w = h + 6;
    as_cairo_set_rgb(cr, t->bg_surface);
    cairo_rectangle(cr, lx, im.cy0, logo_w, im.ch);
    cairo_fill(cr);
    double lsz = h - 6;
    as_draw_brand_icon(cr, lx + (logo_w - lsz) * 0.5, im.cy0 + (im.ch - lsz) * 0.5,
                       lsz, t->fg_primary, t->brand);
    add_hitbox(lx, 0, logo_w, h, HitLogo, 0);
    lx += logo_w;
    draw_sep(cr, lx, h, t->border_subtle);
    lx += 1;

    /* 2. Left: Compact Sharp Tag Blocks */
    char cur_mode = 'T';
    for (int i = 0; i < wm_tagcount; i++) {
        int active = (wm_active_mask & (1U << i)) != 0;
        if (active)
            cur_mode = wm_tags[i].mode ? wm_tags[i].mode : 'T';
        char num[8];
        snprintf(num, sizeof(num), "%d", i + 1);
        int tw = 0, th = 0;
        as_measure_text(lo, t->font_mono, fsz, active, num, &tw, &th);
        int pw = tw + 12;

        if (active) {
            bar_draw_island(cr, t, &im, lx + 1, pw - 2, t->accent_soft, t->accent);
            int led_in = 1 + (int) ceil(im.radius);
            int led_w = pw - 2 * led_in;
            if (led_w >= 4)
                as_draw_led_accent(cr, lx + led_in, im.cy0, led_w, im.ch,
                                   t->accent, t->accent_soft, 0);
        } else if (wm_tags[i].urgent) {
            as_cairo_set_rgb(cr, t->urgent);
            cairo_rectangle(cr, lx, im.cy0, pw, im.ch);
            cairo_fill(cr);
        } else if (wm_tags[i].occupied) {
            as_cairo_set_rgb(cr, t->brand);
            cairo_rectangle(cr, lx + 2, im.cy0, pw - 4, 2);
            cairo_fill(cr);
        }

        as_rgb fg = wm_tags[i].urgent ? t->bg_canvas
                                      : (active ? t->fg_primary
                                                : (wm_tags[i].occupied ? t->fg_primary : t->fg_muted));
        as_draw_text(cr, lo, t->font_mono, fsz, active, fg,
                     lx + (pw - tw) * 0.5, bar_text_y(&im, th), 0, num, NULL, NULL);
        add_hitbox(lx, 0, pw, h, HitTag, (unsigned long) i);
        lx += pw;
    }
    draw_sep(cr, lx, h, t->border_subtle);
    lx += 1;

    /* 3. Left: Layout Badge (T / M / F) */
    char mstr[8];
    snprintf(mstr, sizeof(mstr), "[%c]", cur_mode);
    int mtw = 0, mth = 0;
    as_measure_text(lo, t->font_mono, fsz, 1, mstr, &mtw, &mth);
    if (bar_island_style) {
        int mpw = mtw + im.pad_x * 2;
        int bx = lx + im.gap;
        bar_draw_island(cr, t, &im, bx, mpw, t->bg_surface, t->border_subtle);
        as_draw_text(cr, lo, t->font_mono, fsz, 1, t->brand,
                     bx + im.pad_x, bar_text_y(&im, mth), 0, mstr, NULL, NULL);
        add_hitbox(bx, 0, mpw, h, HitLayout, 0);
        lx += mpw + im.gap * 2;
    } else {
        int mpw = mtw + 10;
        as_cairo_set_rgb(cr, t->bg_surface);
        cairo_rectangle(cr, lx, im.cy0, mpw, im.ch);
        cairo_fill(cr);
        as_draw_text(cr, lo, t->font_mono, fsz, 1, t->brand,
                     lx + 5, bar_text_y(&im, mth), 0, mstr, NULL, NULL);
        add_hitbox(lx, 0, mpw, h, HitLayout, 0);
        lx += mpw;
        draw_sep(cr, lx, h, t->border_subtle);
        lx += 1;
    }

    /* 4. Right: Pluggable Modules (rendered right-to-left in reverse order) */
    int rx = w;
    int new_tray_x = 0;
    int scripts_rendered = 0;
    for (int i = nright_mods - 1; i >= 0; i--) {
        if (strcmp(right_mods[i], "scripts") == 0) {
            rx = render_script_slots(ctx, cr, lo, &im, rx, lx, h, fsz);
            scripts_rendered = 1;
        } else {
            rx = render_right_module(ctx, cr, lo, &im, right_mods[i], rx, h, fsz, &new_tray_x);
        }
        if (rx <= lx + 40)
            break;
    }
    /* 4b. Backward compatibility: render scripts leftmost if omitted from bar.modules.right */
    if (!scripts_rendered && rx > lx + 40)
        rx = render_script_slots(ctx, cr, lo, &im, rx, lx, h, fsz);
    if (new_tray_x > 0 && new_tray_x != bar_tray_pos_x) {
        bar_tray_pos_x = new_tray_x;
        tray_reposition(ctx);
    }

    /* 5. Center: Adaptive Title (T) or Scrollable Tabs with Hide/Close (M / F) */
    tab_area_x0 = lx;
    tab_area_x1 = rx;
    tab_hover_overflow = 0;
    int center_w = rx - lx;
    if (center_w > 48) {
        const char* policy = as_cfg_get(&ctx->cfg, "bar.tab_policy", "auto_mf");
        int show_tabs = (strcmp(policy, "always") == 0) ||
                        (strcmp(policy, "auto_mf") == 0 && (cur_mode == 'M' || cur_mode == 'F'));

        int vis_idx[MAX_BAR_WINS];
        int nvis = 0;
        int foc_idx = -1;
        int foc_vis_pos = -1;
        for (int i = 0; i < wm_nwins; i++) {
            if (wm_wins[i].tag_mask & wm_active_mask) {
                if (wm_wins[i].is_focused) {
                    foc_idx = i;
                    foc_vis_pos = nvis;
                }
                vis_idx[nvis++] = i;
            }
        }

        if (show_tabs && nvis > 0) {
            int tab_max_w = bar_tab_width;
            int tab_min_w = MIN(bar_tab_width, 80);
            int tgap = bar_island_style ? im.gap : 0;
            int max_fit = (center_w + tgap) / (tab_min_w + tgap);
            if (max_fit < 1) max_fit = 1;
            int need_scroll = (nvis > max_fit);
            int arrow_w = need_scroll ? 18 : 0;
            int avail_w = center_w - (need_scroll ? (arrow_w + tgap) * 2 : 0);
            if (avail_w < tab_min_w) avail_w = tab_min_w;

            int per_page = (avail_w + tgap) / (tab_min_w + tgap);
            if (per_page < 1) per_page = 1;
            if (per_page > nvis) per_page = nvis;

            if (need_scroll) {
                if (foc_vis_pos >= 0) {
                    if (foc_vis_pos < tab_scroll)
                        tab_scroll = foc_vis_pos;
                    else if (foc_vis_pos >= tab_scroll + per_page)
                        tab_scroll = foc_vis_pos - per_page + 1;
                }
                if (tab_scroll > nvis - per_page) tab_scroll = nvis - per_page;
                if (tab_scroll < 0) tab_scroll = 0;
            } else {
                tab_scroll = 0;
            }

            int tx = lx;
            if (need_scroll) {
                if (bar_island_style) {
                    bar_draw_island(cr, t, &im, tx, arrow_w, t->bg_surface, t->border_subtle);
                } else {
                    as_cairo_set_rgb(cr, t->bg_surface);
                    cairo_rectangle(cr, tx, im.cy0, arrow_w, im.ch);
                    cairo_fill(cr);
                }
                as_draw_icon(cr, AS_ICON_LEFT, tx + 3, im.cy0 + (im.ch - 12) * 0.5, 12,
                             tab_scroll > 0 ? t->fg_primary : t->fg_muted);
                add_hitbox(tx, 0, arrow_w, h, HitTabPrev, 0);
                tx += arrow_w + tgap;
            }

            int tab_w = (avail_w - tgap * (per_page - 1)) / per_page;
            if (tab_w > tab_max_w) tab_w = tab_max_w;
            if (tab_w < 1) tab_w = 1;

            uint64_t now_ms = as_now_ms();
            for (int k = tab_scroll; k < nvis && k < tab_scroll + per_page; k++) {
                BarWin* bw = &wm_wins[vis_idx[k]];
                as_rgb bg = bw->is_focused ? t->accent_soft
                                           : (bw->is_hidden ? t->bg_bar : t->bg_surface);
                as_rgb fg = bw->is_focused ? t->fg_primary
                                           : (bw->is_hidden ? t->fg_muted : t->fg_secondary);

                int close_x, hide_x, title_x, title_w;
                if (bar_island_style) {
                    as_rgb stroke = bw->is_focused ? t->accent : t->border_subtle;
                    bar_draw_island(cr, t, &im, tx, tab_w, bg, stroke);
                    int rpad =
                        (t->inner_shape == AS_INNER_RECT) ? 2 : (int) ceil(im.radius * 0.6) + 1;
                    close_x = tx + tab_w - rpad - TAB_BTN_W;
                    hide_x = close_x - TAB_BTN_W;
                    title_x = tx + im.pad_x;
                    title_w = hide_x - title_x - 4;
                } else {
                    as_cairo_set_rgb(cr, bg);
                    cairo_rectangle(cr, tx, im.cy0, tab_w - 1, im.ch);
                    cairo_fill(cr);
                    if (bw->is_focused) {
                        as_cairo_set_rgb(cr, t->accent);
                        cairo_rectangle(cr, tx, im.cy0, tab_w - 1, 2);
                        cairo_fill(cr);
                    } else if (bw->is_hidden) {
                        as_cairo_set_rgb(cr, t->fg_muted);
                        cairo_rectangle(cr, tx + 2, im.cy0 + im.ch - 2, tab_w - 5, 1);
                        cairo_fill(cr);
                    }
                    draw_sep(cr, tx + tab_w - 1, h, t->border_subtle);
                    close_x = tx + tab_w - 1 - TAB_BTN_W;
                    hide_x = close_x - TAB_BTN_W;
                    title_x = tx + 6;
                    title_w = hide_x - tx - 8;
                }

                if (title_w > 12) {
                    char disp[140];
                    if (bw->is_hidden)
                        snprintf(disp, sizeof(disp), "[H] %s", bw->title);
                    else
                        snprintf(disp, sizeof(disp), "%s", bw->title);
                    int full_w = 0, th = 0;
                    as_measure_text(lo, t->font_ui, fsz, bw->is_focused, disp, &full_w, &th);
                    int is_hovered = (tab_hover_win != 0 && bw->win_id == tab_hover_win);
                    if (is_hovered)
                        tab_hover_overflow = (full_w > title_w) ? (full_w - title_w) : 0;
                    if (is_hovered && full_w > title_w) {
                        double off = tab_marquee_offset(now_ms, full_w - title_w);
                        if (off > 0.5) {
                            cairo_save(cr);
                            cairo_rectangle(cr, title_x, im.cy0, title_w, im.ch);
                            cairo_clip(cr);
                            as_draw_text(cr, lo, t->font_ui, fsz, bw->is_focused, fg,
                                         (double) title_x - off, bar_text_y(&im, th), 0.0, disp,
                                         NULL, NULL);
                            cairo_restore(cr);
                        } else {
                            as_draw_text(cr, lo, t->font_ui, fsz, bw->is_focused, fg,
                                         title_x, bar_text_y(&im, th), title_w, disp, NULL, NULL);
                        }
                    } else {
                        as_draw_text(cr, lo, t->font_ui, fsz, bw->is_focused, fg,
                                     title_x, bar_text_y(&im, th), title_w, disp, NULL, NULL);
                    }
                }

                as_draw_icon(cr, AS_ICON_HIDE, hide_x + 2, im.cy0 + (im.ch - 12) * 0.5, 12,
                             bw->is_hidden ? t->brand : t->fg_muted);
                as_draw_icon(cr, AS_ICON_CLOSE, close_x + 2, im.cy0 + (im.ch - 12) * 0.5, 12,
                             t->fg_muted);

                add_hitbox(hide_x, 0, TAB_BTN_W, h, HitTabHide, bw->win_id);
                add_hitbox(close_x, 0, TAB_BTN_W, h, HitTabClose, bw->win_id);
                add_hitbox(tx, 0, hide_x - tx, h, HitTab, bw->win_id);
                tx += tab_w + tgap;
            }

            if (need_scroll) {
                int nx = rx - arrow_w;
                if (bar_island_style) {
                    bar_draw_island(cr, t, &im, nx, arrow_w, t->bg_surface, t->border_subtle);
                } else {
                    as_cairo_set_rgb(cr, t->bg_surface);
                    cairo_rectangle(cr, nx, im.cy0, arrow_w, im.ch);
                    cairo_fill(cr);
                }
                as_draw_icon(cr, AS_ICON_RIGHT, nx + 3, im.cy0 + (im.ch - 12) * 0.5, 12,
                             (tab_scroll + per_page < nvis) ? t->fg_primary : t->fg_muted);
                add_hitbox(nx, 0, arrow_w, h, HitTabNext, 0);
            }
        } else if (foc_idx >= 0) {
            BarWin* bw = &wm_wins[foc_idx];
            int th = 0;
            as_measure_text(lo, t->font_ui, fsz, 0, "A", NULL, &th);
            as_draw_text(cr, lo, t->font_ui, fsz, 0, t->fg_primary,
                         lx + 8, bar_text_y(&im, th), center_w - 16, bw->title, NULL, NULL);
        }
    }

    as_surface_present(&bar_surf);
}

static void
spawn_cmd_detached_cwd(const char* cmd, const char* cwd) {
    if (!cmd || !cmd[0])
        return;
    pid_t pid = fork();
    if (pid == 0) {
        shell_reset_child_signals();
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2)
                close(dn);
        }
        if (cwd && cwd[0]) {
            char dir[512];
            expand_cwd(cwd, dir, sizeof(dir));
            if (chdir(dir) != 0) {
                /* ignore invalid cwd */
            }
        }
        execl("/bin/sh", "sh", "-c", cmd, (char*) NULL);
        _exit(127);
    }
}

static void
spawn_cmd_detached(const char* cmd) {
    spawn_cmd_detached_cwd(cmd, NULL);
}

int bar_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    if (ev->type == PropertyNotify && ev->xproperty.window == ctx->root &&
        ev->xproperty.atom == atom_state) {
        parse_wm_state(ctx);
        return 0;
    }
    if (ev->type == Expose && ev->xexpose.window == bar_win) {
        if (ev->xexpose.count == 0)
            ctx->dirty_bar = 1;
        return 1;
    }
    if (ev->type == MotionNotify && ev->xmotion.window == bar_win) {
        int x = ev->xmotion.x;
        int y = ev->xmotion.y;
        unsigned long hw = 0;
        for (int i = 0; i < nhitboxes; i++) {
            Hitbox* hb = &hitboxes[i];
            if ((hb->kind == HitTab || hb->kind == HitTabHide || hb->kind == HitTabClose) &&
                x >= hb->x && x < hb->x + hb->w && y >= hb->y && y < hb->y + hb->h) {
                hw = hb->arg;
                break;
            }
        }
        if (hw != tab_hover_win) {
            tab_hover_win = hw;
            tab_hover_since_ms = as_now_ms();
            tab_hover_last_draw_ms = 0;
            tab_hover_overflow = 0;
            ctx->dirty_bar = 1;
        }
        return 1;
    }
    if (ev->type == LeaveNotify && ev->xcrossing.window == bar_win) {
        if (tab_hover_win != 0) {
            tab_hover_win = 0;
            tab_hover_overflow = 0;
            tab_hover_last_draw_ms = 0;
            ctx->dirty_bar = 1;
        }
        return 1;
    }
    if (ev->type == ButtonPress && ev->xbutton.window == bar_win) {
        int x = ev->xbutton.x;
        int y = ev->xbutton.y;
        unsigned int btn = ev->xbutton.button;

        if (btn == Button4 || btn == Button5) {
            if (page_is_any_open())
                page_close(ctx);
            if (x >= tab_area_x0 && x <= tab_area_x1) {
                tab_scroll += (btn == Button4) ? -1 : 1;
                if (tab_scroll < 0) tab_scroll = 0;
                ctx->dirty_bar = 1;
            }
            shell_send_wm(btn == Button4 ? "focusstack -1" : "focusstack +1");
            return 1;
        }
        for (int i = 0; i < nhitboxes; i++) {
            Hitbox* hb = &hitboxes[i];
            if (x >= hb->x && x < hb->x + hb->w && y >= hb->y && y < hb->y + hb->h) {
                if (page_is_any_open() && hb->kind != HitLogo && hb->kind != HitQuickClip &&
                    hb->kind != HitQuickNotify && hb->kind != HitQuickSysmon &&
                    hb->kind != HitQuickReminder && hb->kind != HitClock && hb->kind != HitScript) {
                    page_close(ctx);
                }
                char cmd[64];
                switch (hb->kind) {
                case HitLogo:
                    menu_open(ctx, "apps");
                    break;
                case HitTag:
                    snprintf(cmd, sizeof(cmd), "view %lu", hb->arg);
                    shell_send_wm(cmd);
                    break;
                case HitLayout: {
                    char cur = 'T';
                    for (int k = 0; k < wm_tagcount; k++)
                        if (wm_active_mask & (1U << k)) {
                            cur = wm_tags[k].mode;
                            break;
                        }
                    const char* next = (cur == 'T') ? "setlayout M" : (cur == 'M') ? "setlayout F"
                                                                                   : "setlayout T";
                    shell_send_wm(next);
                    break;
                }
                case HitTab: {
                    if (btn == Button2) {
                        snprintf(cmd, sizeof(cmd), "kill %lu", hb->arg);
                        shell_send_wm(cmd);
                        break;
                    }
                    int is_foc = 0;
                    for (int k = 0; k < wm_nwins; k++) {
                        if (wm_wins[k].win_id == hb->arg) {
                            is_foc = wm_wins[k].is_focused && !wm_wins[k].is_hidden;
                            break;
                        }
                    }
                    snprintf(cmd, sizeof(cmd), "%s %lu", is_foc ? "togglehide" : "focus", hb->arg);
                    shell_send_wm(cmd);
                    break;
                }
                case HitTabHide:
                    snprintf(cmd, sizeof(cmd), "togglehide %lu", hb->arg);
                    shell_send_wm(cmd);
                    break;
                case HitTabClose:
                    snprintf(cmd, sizeof(cmd), "kill %lu", hb->arg);
                    shell_send_wm(cmd);
                    break;
                case HitTabPrev:
                    if (tab_scroll > 0) {
                        tab_scroll--;
                        ctx->dirty_bar = 1;
                    }
                    break;
                case HitTabNext:
                    tab_scroll++;
                    ctx->dirty_bar = 1;
                    break;
                case HitQuickClip:
                    menu_open(ctx, "clip");
                    break;
                case HitQuickShot:
                    shell_send_core("action shot");
                    break;
                case HitQuickNotify:
                    page_toggle(ctx, "notify");
                    break;
                case HitQuickLock:
                    shell_send_core("action lock");
                    break;
                case HitQuickSysmon:
                    page_toggle(ctx, "sysmon");
                    break;
                case HitQuickReminder:
                    page_toggle(ctx, "reminder");
                    break;
                case HitClock:
                    page_toggle(ctx, "calendar");
                    break;
                case HitIme:
                    spawn_cmd_detached("fcitx5-remote -t");
                    break;
                case HitPlugin:
                    if ((int) hb->arg < nplugins)
                        spawn_cmd_detached(plugins[hb->arg].click_cmd);
                    break;
                case HitScript:
                    if ((int) hb->arg < nscripts) {
                        ScriptSlot* s = &scripts[hb->arg];
                        char title[96] = "Script";
                        const char* p = s->cmd;
                        while (*p && isspace((unsigned char) *p)) p++;
                        const char* end = p;
                        while (*end && !isspace((unsigned char) *end)) end++;
                        if (end > p) {
                            const char* base = end;
                            while (base > p && base[-1] != '/') base--;
                            size_t len = (size_t) (end - base);
                            if (len >= sizeof(title)) len = sizeof(title) - 1;
                            if (len > 0) {
                                memcpy(title, base, len);
                                title[len] = '\0';
                            }
                        }
                        script_popup_toggle(ctx, (int) hb->arg, title,
                                            s->click_cmd, s->cwd, s->click_interval_ms);
                    }
                    break;
                }
                return 1;
            }
        }
        if (page_is_any_open())
            page_close(ctx);
        return 1;
    }
    return 0;
}

void bar_destroy(AshellCtx* ctx) {
    plugins_clear();
    scripts_clear();
    as_surface_destroy(&bar_surf);
    if (bar_win != None) {
        XDestroyWindow(ctx->dpy, bar_win);
        bar_win = None;
    }
}

Window bar_window(void) { return bar_win; }
int bar_height(void) { return bar_h; }
int bar_tray_x(void) { return bar_tray_pos_x; }

void bar_set_tray_width(AshellCtx* ctx, int w) {
    if (bar_tray_w != w) {
        bar_tray_w = w;
        ctx->dirty_bar = 1;
    }
}

int shell_wm_snapshot(AshellCtx* ctx, ShellWmState* out) {
    memset(out, 0, sizeof(*out));
    out->tagcount = 1;
    out->active_mask = 1;
    out->mon_w = ctx->sw;
    out->mon_h = ctx->sh;

    Atom da;
    int di;
    unsigned long nitems = 0, dl = 0;
    unsigned char* prop = NULL;
    Atom st_atom = XInternAtom(ctx->dpy, AS_ATOM_STATE, False);
    if (XGetWindowProperty(ctx->dpy, ctx->root, st_atom, 0, 65536, False, AnyPropertyType,
                           &da, &di, &nitems, &dl, &prop) != Success ||
        !prop)
        return -1;

    const char* json = (const char*) prop;
    long v = 0;
    if (find_json_int(json, "tagcount", &v) && v >= 1 && v <= AS_MAX_TAGS)
        out->tagcount = (int) v;
    for (int i = 0; i < out->tagcount; i++)
        out->tags[i] = (ShellTagState){i, 'T', 0, 0};

    const char* mons = strstr(json, "\"monitors\":[");
    const char* focused = NULL;
    if (mons) {
        const char* p = mons + strlen("\"monitors\":[");
        while (*p) {
            const char* ob = strchr(p, '{');
            if (!ob) break;
            const char* q = json_obj_end(ob);
            if (!q) break;
            const char* fp = strstr(ob, "\"focused\":1");
            if (fp && fp < q) {
                focused = ob;
                break;
            }
            p = q;
        }
    }
    if (focused) {
        long mid = 0, mx = 0, my = 0, mw = 0, mh = 0, mask = 1;
        if (!find_json_int(focused, "id", &mid))
            find_json_int(focused, "num", &mid);
        find_json_int(focused, "x", &mx);
        find_json_int(focused, "y", &my);
        find_json_int(focused, "w", &mw);
        find_json_int(focused, "h", &mh);
        find_json_int(focused, "active_tag_mask", &mask);
        out->mon_id = (int) mid;
        out->mon_x = (int) mx;
        out->mon_y = (int) my;
        if (mw > 0) out->mon_w = (int) mw;
        if (mh > 0) out->mon_h = (int) mh;
        out->active_mask = (unsigned int) mask;
        if (out->mon_w > 0 && out->mon_h > 0) {
            active_mon.id = out->mon_id;
            active_mon.x = out->mon_x;
            active_mon.y = out->mon_y;
            active_mon.w = out->mon_w;
            active_mon.h = out->mon_h;
        }

        const char* tp = strstr(focused, "\"tags\":[");
        if (tp) {
            const char* p = tp;
            for (int i = 0; i < out->tagcount; i++) {
                const char* ob = strchr(p, '{');
                if (!ob) break;
                const char* end = json_obj_end(ob);
                if (!end) break;
                long idx = i, occ = 0, urg = 0;
                char mstr[8] = "T";
                find_json_int(ob, "index", &idx);
                find_json_str(ob, "mode", mstr, sizeof(mstr));
                find_json_int(ob, "occupied", &occ);
                find_json_int(ob, "urgent", &urg);
                if (idx >= 0 && idx < AS_MAX_TAGS && idx < out->tagcount) {
                    out->tags[idx].index = (int) idx;
                    out->tags[idx].mode = mstr[0] ? mstr[0] : 'T';
                    out->tags[idx].occupied = (int) occ;
                    out->tags[idx].urgent = (int) urg;
                }
                p = end;
            }
        }
    }

    const char* wins_p = strstr(json, "\"windows\":[");
    if (wins_p) {
        const char* p = wins_p;
        while (out->nwins < MAX_SHELL_WINS) {
            const char* ob = strchr(p, '{');
            if (!ob) break;
            const char* end = json_obj_end(ob);
            if (!end) break;
            ShellWinState* w = &out->wins[out->nwins];
            memset(w, 0, sizeof(*w));
            long wid = 0, tmask = 0, foc = 0, hid = 0;
            find_json_int(ob, "win_id", &wid);
            find_json_int(ob, "tag_mask", &tmask);
            find_json_str(ob, "class", w->cls, sizeof(w->cls));
            find_json_str(ob, "title", w->title, sizeof(w->title));
            find_json_int(ob, "is_focused", &foc);
            find_json_int(ob, "is_hidden", &hid);
            w->win_id = (unsigned long) wid;
            w->tag_mask = (unsigned int) tmask;
            w->is_focused = (int) foc;
            w->is_hidden = (int) hid;
            out->nwins++;
            p = end;
        }
    }

    XFree(prop);
    return 0;
}
