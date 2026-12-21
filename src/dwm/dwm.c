/* See LICENSE.dwm file for copyright and license details.
 *
 * dwm-modern - dwm-modern Layer 0 window manager microkernel (refactored from dwm).
 * Zero built-in bar, zero XGrabKey, PR_SET_CHILD_SUBREAPER supervisor for dwm-core,
 * 4-layer restack, dynamic tagcount + per-tag T/M/F, multi-monitor strut,
 * atomic _DWM_MODERN_STATE broadcast, and dwm.sock control plane.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xcursor/Xcursor.h>
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#ifdef XINERAMA
#    include <X11/extensions/Xinerama.h>
#endif /* XINERAMA */

#include "common/ipc.h"
#include "common/util.h"
#include "util.h"

/* macros */
#define BUTTONMASK (ButtonPressMask | ButtonReleaseMask)
#define CLEANMASK(mask) (mask & ~(numlockmask | LockMask) & \
                         (ShiftMask | ControlMask | Mod1Mask | Mod2Mask | Mod3Mask | Mod4Mask | Mod5Mask))
#define INTERSECT(x, y, w, h, m)                                     \
    (MAX(0, MIN((x) + (w), (m)->mx + (m)->mw) - MAX((x), (m)->mx)) * \
     MAX(0, MIN((y) + (h), (m)->my + (m)->mh) - MAX((y), (m)->my)))
#define ISVISIBLE(C) ((C)->isdock || (!(C)->ishidden && ((C)->tags & (C)->mon->tagset[(C)->mon->seltags])))
#define MOUSEMASK (BUTTONMASK | PointerMotionMask)
#define WIDTH(X) ((X)->w + 2 * (X)->bw)
#define HEIGHT(X) ((X)->h + 2 * (X)->bw)
#define TAGMASK ((tagcount >= 31) ? 0x7fffffffU : ((1U << tagcount) - 1U))

#define MAX_IPC_CLIENTS 16
#define MAX_BTN_BINDS 32
#define MAX_DYN_RULES 64

/* enums */
enum { CurNormal,
       CurResize,
       CurMove,
       CurLast };
enum {
    NetSupported,
    NetWMName,
    NetWMState,
    NetWMCheck,
    NetWMFullscreen,
    NetWMStateAbove,
    NetActiveWindow,
    NetWMWindowType,
    NetWMWindowTypeDialog,
    NetWMWindowTypeDock,
    NetClientList,
    NetNumberOfDesktops,
    NetCurrentDesktop,
    NetWorkarea,
    NetWMDesktop,
    NetWMStrut,
    NetWMStrutPartial,
    NetWMPid,
    NetLast
};
enum { WMProtocols,
       WMDelete,
       WMState,
       WMTakeFocus,
       WMChangeState,
       WMLast };

typedef enum {
    LayoutTile = 0,
    LayoutMonocle = 1,
    LayoutFloat = 2
} LayoutMode;

typedef enum {
    BtnMove = 0,
    BtnResize = 1,
    BtnToggleFloat = 2
} BtnAction;

typedef struct {
    unsigned int mask;
    unsigned int button;
    BtnAction action;
} BtnBind;

typedef struct {
    LayoutMode mode;
    float mfact;
    int nmaster;
} TagState;

typedef struct Monitor Monitor;
typedef struct Client Client;

struct Client {
    char name[256];
    char cls[128];
    unsigned long pid;
    float mina, maxa;
    int x, y, w, h;
    int oldx, oldy, oldw, oldh;
    int basew, baseh, incw, inch, maxw, maxh, minw, minh, hintsvalid;
    int bw, oldbw;
    unsigned int tags;
    int isfixed, isfloating, isurgent, neverfocus, oldstate;
    int isfullscreen, isabove, isdock, ishidden, ignorehints;
    long strut[12];
    int has_strut;
    Client* next;
    Client* snext;
    Monitor* mon;
    Window win;
};

struct Monitor {
    int num;
    int mx, my, mw, mh; /* physical monitor geometry */
    int wx, wy, ww, wh; /* workarea after strut deduction */
    unsigned int seltags;
    unsigned int tagset[2];
    TagState pertag[AS_MAX_TAGS];
    Client* clients;
    Client* sel;
    Client* stack;
    Monitor* next;
};

typedef struct {
    const char* class;
    const char* instance;
    const char* title;
    unsigned int tags;
    int isfloating;
    int isabove;
    int ignorehints;
    int monitor;
} Rule;

typedef struct {
    char class[64];
    char instance[64];
    char title[64];
    unsigned int tags;
    int isfloating;
    int isabove;
    int ignorehints;
    int monitor;
} DynRule;

typedef struct {
    int fd;
    as_ipc_linebuf lb;
    int in_batch;
    BtnBind pending_btns[MAX_BTN_BINDS];
    int pending_nbtns;
    int pending_dirty;
    DynRule pending_rules[MAX_DYN_RULES];
    int pending_nrules;
    int pending_rules_dirty;
    int pending_rules_reset;
} IpcClient;

/* function declarations */
static void applyrules(Client* c);
static int applysizehints(Client* c, int* x, int* y, int* w, int* h, int interact);
static void arrange(Monitor* m);
static void arrangemon(Monitor* m);
static void attach(Client* c);
static void attachstack(Client* c);
static void broadcast_state(void);
static void buttonpress(XEvent* e);
static void checkotherwm(void);
static void cleanup(void);
static void cleanup_children(void);
static void cleanupmon(Monitor* mon);
static void clientmessage(XEvent* e);
static void configure(Client* c);
static void configurenotify(XEvent* e);
static void configurerequest(XEvent* e);
static Monitor* createmon(void);
static int curtag_idx(const Monitor* m);
static void destroynotify(XEvent* e);
static void detach(Client* c);
static void detachstack(Client* c);
static Monitor* dirtomon(int dir);
static void enternotify(XEvent* e);
static void focus(Client* c);
static void focusin(XEvent* e);
static void focusmon_dir(int dir);
static void focusstack_dir(int dir);
static Atom getatomprop(Client* c, Atom prop);
static unsigned long getcardinalprop(Window w, Atom prop);
static int getrootptr(int* x, int* y);
static long getstate(Window w);
static int gettextprop(Window w, Atom atom, char* text, unsigned int size);
static void grabbuttons(Client* c, int focused);
static void grabbuttons_all(void);
static void incnmaster_delta(int delta);
static void ipc_accept(void);
static void ipc_close_client(IpcClient* ic);
static void ipc_handle_line(IpcClient* ic, char* line);
static void ipc_read_client(IpcClient* ic);
static void killclient_win(Client* c);
static void manage(Window w, XWindowAttributes* wa);
static void mappingnotify(XEvent* e);
static void maprequest(XEvent* e);
static void monocle(Monitor* m);
static void motionnotify(XEvent* e);
static void movemouse(void);
static Client* nexttiled(Client* c);
static unsigned long parse_color(const char* hex, unsigned long fallback);
static void pop(Client* c);
static void propertynotify(XEvent* e);
static void reap_children(void);
static Monitor* recttomon(int x, int y, int w, int h);
static void resize(Client* c, int x, int y, int w, int h, int interact);
static void resizeclient(Client* c, int x, int y, int w, int h);
static void resizemouse(void);
static void restack(Monitor* m);
static void run(void);
static void scan(void);
static int sendevent(Client* c, Atom proto);
static void sendmon(Client* c, Monitor* m);
static void setabove(Client* c, int above);
static void setclientstate(Client* c, long state);
static void setfocus(Client* c);
static void setfullscreen(Client* c, int fullscreen);
static void setlayout_mode(LayoutMode mode);
static void setmfact_val(float delta);
static void set_tagcount(int n);
static void setup(void);
static void seturgent(Client* c, int urg);
static void showhide(Client* c);
static void sighandler(int sig);
static void spawn_core(void);
static void supervisor_record_failure(const char* reason);
static void supervisor_watchdog_tick(uint64_t now);
static void tag_client(unsigned int mask);
static void tagmon_dir(int dir);
static void tile(Monitor* m);
static void togglefloating_cur(void);
static void toggleview_mask(unsigned int mask);
static void unfocus(Client* c, int setfocus_flag);
static void unmanage(Client* c, int destroyed);
static void unmapnotify(XEvent* e);
static void update_ewmh_desktops(void);
static void update_workareas(void);
static void updateclientdesktop(Client* c);
static void updateclientlist(void);
static int updategeom(void);
static void updatenumlockmask(void);
static void updatesizehints(Client* c);
static void updatestrut(Client* c);
static void updatetitle(Client* c);
static void updatewindowtype(Client* c);
static void updatewmhints(Client* c);
static void view_mask(unsigned int mask);
static Client* wintoclient(Window w);
static Monitor* wintomon(Window w);
static int xerror(Display* dpy, XErrorEvent* ee);
static int xerrordummy(Display* dpy, XErrorEvent* ee);
static int xerrorstart(Display* dpy, XErrorEvent* ee);
static void zoom_cur(void);

/* configuration */
#include "config.h"

/* globals */
static const char broken[] = "broken";
static int screen;
static int sw, sh;
static int (*xerrorxlib)(Display*, XErrorEvent*);
static unsigned int numlockmask = 0;
static void (*handler[LASTEvent])(XEvent*) = {
    [ButtonPress] = buttonpress,
    [ClientMessage] = clientmessage,
    [ConfigureRequest] = configurerequest,
    [ConfigureNotify] = configurenotify,
    [DestroyNotify] = destroynotify,
    [EnterNotify] = enternotify,
    [FocusIn] = focusin,
    [MappingNotify] = mappingnotify,
    [MapRequest] = maprequest,
    [MotionNotify] = motionnotify,
    [PropertyNotify] = propertynotify,
    [UnmapNotify] = unmapnotify,
};

static Atom wmatom[WMLast], netatom[NetLast];
static Atom atom_utf8, atom_state;
static Cursor cursor[CurLast];
static unsigned long col_border_norm, col_border_sel;
static Display* dpy;
static Monitor *mons, *selmon;
static Window root, wmcheckwin;

static volatile sig_atomic_t running = 1;
static int exit_code = EXIT_SUCCESS;
static int state_dirty = 1;

/* runtime options */
static int tagcount = 1;
static unsigned int opt_borderpx = 1;
static unsigned int opt_gappx = 0;
static int opt_pin_above_fs = 0;
static int opt_master_right = 0;

/* active button bindings */
static BtnBind active_btns[MAX_BTN_BINDS];
static int active_nbtns = 0;

/* dynamic window rules (override config.def.h rules[] once set via IPC) */
static DynRule active_rules[MAX_DYN_RULES];
static int active_nrules = 0;
static int use_dyn_rules = 0;

/* IPC & signal self-pipe */
static int listen_fd = -1;
static char dwm_sock_path[256];
static IpcClient ipc_clients[MAX_IPC_CLIENTS];
static int sigpipe[2] = {-1, -1};

/* supervisor & watchdog */
static int supervisor_enabled = 1;
static pid_t core_pid = -1;
static uint64_t last_ping_ms = 0;
static uint64_t last_watchdog_ms = 0;
static int watchdog_misses = 0;
static uint64_t fail_times[AS_CIRCUIT_MAX_FAILS];
static int fail_count = 0;

/* helpers */
static int
curtag_idx(const Monitor* m) {
    unsigned int mask = m->tagset[m->seltags];
    for (int i = 0; i < tagcount; i++) {
        if (mask & (1U << i))
            return i;
    }
    return 0;
}

static unsigned long
parse_color(const char* hex, unsigned long fallback) {
    XColor col;
    Colormap cmap = DefaultColormap(dpy, screen);
    if (hex && XParseColor(dpy, cmap, hex, &col) && XAllocColor(dpy, cmap, &col))
        return col.pixel;
    return fallback;
}

void applyrules(Client* c) {
    const char *cls, *instance;
    XClassHint ch = {NULL, NULL};

    c->isfloating = 0;
    c->isabove = 0;
    c->ignorehints = 0;
    c->tags = 0;
    XGetClassHint(dpy, c->win, &ch);
    cls = ch.res_class ? ch.res_class : broken;
    instance = ch.res_name ? ch.res_name : broken;
    snprintf(c->cls, sizeof(c->cls), "%s", cls);

    if (use_dyn_rules) {
        for (int i = 0; i < active_nrules; i++) {
            const DynRule* r = &active_rules[i];
            if ((!r->title[0] || strstr(c->name, r->title)) &&
                (!r->class[0] || strstr(cls, r->class)) &&
                (!r->instance[0] || strstr(instance, r->instance))) {
                c->isfloating = r->isfloating;
                c->isabove = r->isabove;
                c->ignorehints = r->ignorehints;
                c->tags |= r->tags;
                Monitor* m;
                for (m = mons; m && m->num != r->monitor; m = m->next);
                if (m)
                    c->mon = m;
            }
        }
    } else {
        for (size_t i = 0; i < LENGTH(rules); i++) {
            const Rule* r = &rules[i];
            if ((!r->title || strstr(c->name, r->title)) &&
                (!r->class || strstr(cls, r->class)) &&
                (!r->instance || strstr(instance, r->instance))) {
                c->isfloating = r->isfloating;
                c->isabove = r->isabove;
                c->ignorehints = r->ignorehints;
                c->tags |= r->tags;
                Monitor* m;
                for (m = mons; m && m->num != r->monitor; m = m->next);
                if (m)
                    c->mon = m;
            }
        }
    }
    if (ch.res_class)
        XFree(ch.res_class);
    if (ch.res_name)
        XFree(ch.res_name);
    c->tags = (c->tags & TAGMASK) ? (c->tags & TAGMASK) : c->mon->tagset[c->mon->seltags];
}

int applysizehints(Client* c, int* x, int* y, int* w, int* h, int interact) {
    int baseismin;
    Monitor* m = c->mon;

    *w = MAX(1, *w);
    *h = MAX(1, *h);
    if (interact) {
        if (*x > sw)
            *x = sw - WIDTH(c);
        if (*y > sh)
            *y = sh - HEIGHT(c);
        if (*x + *w + 2 * c->bw < 0)
            *x = 0;
        if (*y + *h + 2 * c->bw < 0)
            *y = 0;
    } else {
        if (*x >= m->wx + m->ww)
            *x = m->wx + m->ww - WIDTH(c);
        if (*y >= m->wy + m->wh)
            *y = m->wy + m->wh - HEIGHT(c);
        if (*x + *w + 2 * c->bw <= m->wx)
            *x = m->wx;
        if (*y + *h + 2 * c->bw <= m->wy)
            *y = m->wy;
    }
    if (*h < 16)
        *h = 16;
    if (*w < 16)
        *w = 16;

    LayoutMode mode = m->pertag[curtag_idx(m)].mode;
    if (!c->ignorehints && (resizehints || c->isfloating || mode == LayoutFloat)) {
        if (!c->hintsvalid)
            updatesizehints(c);
        baseismin = c->basew == c->minw && c->baseh == c->minh;
        if (!baseismin) {
            *w -= c->basew;
            *h -= c->baseh;
        }
        if (c->mina > 0 && c->maxa > 0) {
            if (c->maxa < (float) *w / *h)
                *w = (int) (*h * c->maxa + 0.5f);
            else if (c->mina < (float) *h / *w)
                *h = (int) (*w * c->mina + 0.5f);
        }
        if (baseismin) {
            *w -= c->basew;
            *h -= c->baseh;
        }
        if (c->incw)
            *w -= *w % c->incw;
        if (c->inch)
            *h -= *h % c->inch;
        *w = MAX(*w + c->basew, c->minw);
        *h = MAX(*h + c->baseh, c->minh);
        if (c->maxw)
            *w = MIN(*w, c->maxw);
        if (c->maxh)
            *h = MIN(*h, c->maxh);
    }
    return *x != c->x || *y != c->y || *w != c->w || *h != c->h;
}

void arrange(Monitor* m) {
    if (m)
        showhide(m->stack);
    else
        for (m = mons; m; m = m->next)
            showhide(m->stack);
    if (m) {
        arrangemon(m);
        restack(m);
    } else {
        for (m = mons; m; m = m->next) {
            arrangemon(m);
            restack(m);
        }
    }
    state_dirty = 1;
}

void arrangemon(Monitor* m) {
    LayoutMode mode = m->pertag[curtag_idx(m)].mode;
    if (mode == LayoutTile)
        tile(m);
    else if (mode == LayoutMonocle)
        monocle(m);
}

void attach(Client* c) {
    c->next = c->mon->clients;
    c->mon->clients = c;
}

void attachstack(Client* c) {
    c->snext = c->mon->stack;
    c->mon->stack = c;
}

static const char*
layout_mode_str(LayoutMode mode) {
    switch (mode) {
    case LayoutTile: return "T";
    case LayoutMonocle: return "M";
    case LayoutFloat: return "F";
    }
    return "T";
}

void broadcast_state(void) {
    as_strbuf sb;
    as_sb_init(&sb, 2048);

    as_sb_appendf(&sb, "{\"tagcount\":%d,\"monitors\":[", tagcount);
    int first_mon = 1;
    for (Monitor* m = mons; m; m = m->next) {
        if (!first_mon)
            as_sb_append(&sb, ",", 1);
        first_mon = 0;

        as_sb_appendf(&sb,
                      "{\"monitor_id\":%d,\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,"
                      "\"primary\":%d,\"focused\":%d,\"tagcount\":%d,\"active_tag_mask\":%u,\"tags\":[",
                      m->num, m->mx, m->my, m->mw, m->mh,
                      (m == mons) ? 1 : 0,
                      (m == selmon) ? 1 : 0,
                      tagcount,
                      m->tagset[m->seltags]);

        for (int i = 0; i < tagcount; i++) {
            unsigned int bit = 1U << i;
            int occ = 0, urg = 0;
            for (Client* c = m->clients; c; c = c->next) {
                if (c->isdock)
                    continue;
                if (c->tags & bit) {
                    occ = 1;
                    if (c->isurgent)
                        urg = 1;
                }
            }
            if (i > 0)
                as_sb_append(&sb, ",", 1);
            as_sb_appendf(&sb, "{\"index\":%d,\"mode\":\"%s\",\"occupied\":%d,\"urgent\":%d}",
                          i, layout_mode_str(m->pertag[i].mode), occ, urg);
        }
        as_sb_append_cstr(&sb, "]}");
    }

    as_sb_append_cstr(&sb, "],\"windows\":[");
    int first_win = 1;
    for (Monitor* m = mons; m; m = m->next) {
        for (Client* c = m->clients; c; c = c->next) {
            if (c->isdock)
                continue;
            if (!first_win)
                as_sb_append(&sb, ",", 1);
            first_win = 0;

            as_sb_appendf(&sb, "{\"win_id\":%lu,\"mon_id\":%d,\"tag_mask\":%u,\"class\":",
                          (unsigned long) c->win, m->num, c->tags);
            as_sb_append_json_str(&sb, c->cls);
            as_sb_append_cstr(&sb, ",\"title\":");
            as_sb_append_json_str(&sb, c->name);
            as_sb_appendf(&sb,
                          ",\"pid\":%lu,\"is_focused\":%d,\"is_floating\":%d,\"is_urgent\":%d,\"is_fullscreen\":%d,\"is_hidden\":%d}",
                          c->pid,
                          (m == selmon && m->sel == c) ? 1 : 0,
                          c->isfloating ? 1 : 0,
                          c->isurgent ? 1 : 0,
                          c->isfullscreen ? 1 : 0,
                          c->ishidden ? 1 : 0);
        }
    }
    as_sb_append_cstr(&sb, "]}");

    XChangeProperty(dpy, root, atom_state, atom_utf8, 8, PropModeReplace,
                    (unsigned char*) sb.data, (int) sb.len);
    XFlush(dpy);
    as_sb_free(&sb);
    state_dirty = 0;
}

void buttonpress(XEvent* e) {
    XButtonPressedEvent* ev = &e->xbutton;
    Monitor* m = wintomon(ev->window);
    if (m && m != selmon) {
        unfocus(selmon->sel, 1);
        selmon = m;
        focus(NULL);
    }

    Client* c = wintoclient(ev->window);
    if (!c || c->isdock)
        return;

    focus(c);
    restack(selmon);
    XAllowEvents(dpy, ReplayPointer, CurrentTime);

    unsigned int cleaned = CLEANMASK(ev->state);
    for (int i = 0; i < active_nbtns; i++) {
        if (active_btns[i].button == ev->button &&
            CLEANMASK(active_btns[i].mask) == cleaned) {
            switch (active_btns[i].action) {
            case BtnMove: movemouse(); break;
            case BtnResize: resizemouse(); break;
            case BtnToggleFloat: togglefloating_cur(); break;
            }
            return;
        }
    }
}

void checkotherwm(void) {
    xerrorxlib = XSetErrorHandler(xerrorstart);
    XSelectInput(dpy, DefaultRootWindow(dpy), SubstructureRedirectMask);
    XSync(dpy, False);
    XSetErrorHandler(xerror);
    XSync(dpy, False);
}

static void signal_all_children(int sig) {
    pid_t me = getpid();
    DIR* d = opendir("/proc");
    if (!d)
        return;
    struct dirent* ent;
    while ((ent = readdir(d))) {
        if (!isdigit((unsigned char) ent->d_name[0]))
            continue;
        pid_t pid = (pid_t) strtol(ent->d_name, NULL, 10);
        if (pid <= 1 || pid == me)
            continue;
        char path[64], line[128];
        snprintf(path, sizeof(path), "/proc/%ld/status", (long) pid);
        FILE* fp = fopen(path, "r");
        if (!fp)
            continue;
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "PPid:", 5) == 0) {
                pid_t ppid = (pid_t) strtol(line + 5, NULL, 10);
                if (ppid == me)
                    kill(pid, sig);
                break;
            }
        }
        fclose(fp);
    }
    closedir(d);
}

void cleanup_children(void) {
    if (core_pid > 0)
        kill(core_pid, SIGTERM);
    signal_all_children(SIGTERM);

    uint64_t deadline = as_now_ms() + 2200;
    for (;;) {
        int status;
        pid_t p = waitpid(-1, &status, WNOHANG);
        if (p > 0) {
            if (p == core_pid) {
                core_pid = -1;
                /* dwm-core exit reparents adopted grandchildren (e.g. dwm-clip) to us; signal them too. */
                signal_all_children(SIGTERM);
            }
            continue;
        }
        if (p < 0 && errno == ECHILD)
            break;
        if (as_now_ms() >= deadline)
            break;
        struct pollfd dummy = {.fd = -1, .events = 0};
        poll(&dummy, 0, 20);
    }

    if (core_pid > 0) {
        kill(core_pid, SIGKILL);
        core_pid = -1;
    }
    signal_all_children(SIGKILL);
    while (waitpid(-1, NULL, WNOHANG) > 0);
}

void cleanup(void) {
    cleanup_children();

    for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
        if (ipc_clients[i].fd >= 0)
            ipc_close_client(&ipc_clients[i]);
    }
    if (listen_fd >= 0) {
        close(listen_fd);
        listen_fd = -1;
    }
    if (dwm_sock_path[0] != '\0') {
        unlink(dwm_sock_path);
        dwm_sock_path[0] = '\0';
    }
    if (sigpipe[0] >= 0)
        close(sigpipe[0]);
    if (sigpipe[1] >= 0)
        close(sigpipe[1]);

    for (Monitor* m = mons; m; m = m->next) {
        while (m->stack)
            unmanage(m->stack, 0);
    }
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    while (mons)
        cleanupmon(mons);
    for (int i = 0; i < CurLast; i++)
        XFreeCursor(dpy, cursor[i]);
    XDestroyWindow(dpy, wmcheckwin);
    XDeleteProperty(dpy, root, atom_state);
    XSync(dpy, False);
    XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
    XDeleteProperty(dpy, root, netatom[NetActiveWindow]);
}

void cleanupmon(Monitor* mon) {
    Monitor* m;
    if (mon == mons) {
        mons = mons->next;
    } else {
        for (m = mons; m && m->next != mon; m = m->next);
        if (m)
            m->next = mon->next;
    }
    free(mon);
}

void clientmessage(XEvent* e) {
    XClientMessageEvent* cme = &e->xclient;
    Client* c = wintoclient(cme->window);
    if (!c)
        return;

    if (cme->message_type == netatom[NetWMState]) {
        Atom a1 = (Atom) cme->data.l[1];
        Atom a2 = (Atom) cme->data.l[2];
        long action = cme->data.l[0];
        if (a1 == netatom[NetWMFullscreen] || a2 == netatom[NetWMFullscreen]) {
            setfullscreen(c, action == 1 || (action == 2 && !c->isfullscreen));
        }
        if (a1 == netatom[NetWMStateAbove] || a2 == netatom[NetWMStateAbove]) {
            setabove(c, action == 1 || (action == 2 && !c->isabove));
        }
    } else if (cme->message_type == netatom[NetActiveWindow]) {
        if (c != selmon->sel && !c->isurgent && !c->isdock)
            seturgent(c, 1);
    } else if (cme->message_type == wmatom[WMChangeState] && cme->data.l[0] == IconicState) {
        if (!c->isdock && !c->ishidden) {
            c->ishidden = 1;
            if (c->mon->sel == c)
                focus(NULL);
            arrange(c->mon);
        }
    }
}

void configure(Client* c) {
    XConfigureEvent ce;

    ce.type = ConfigureNotify;
    ce.display = dpy;
    ce.event = c->win;
    ce.window = c->win;
    ce.x = c->x;
    ce.y = c->y;
    ce.width = c->w;
    ce.height = c->h;
    ce.border_width = c->bw;
    ce.above = None;
    ce.override_redirect = False;
    XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent*) &ce);
}

void configurenotify(XEvent* e) {
    XConfigureEvent* ev = &e->xconfigure;
    if (ev->window == root) {
        int dirty = (sw != ev->width || sh != ev->height);
        sw = ev->width;
        sh = ev->height;
        if (updategeom() || dirty) {
            update_workareas();
            for (Monitor* m = mons; m; m = m->next) {
                for (Client* c = m->clients; c; c = c->next) {
                    if (c->isfullscreen)
                        resizeclient(c, m->mx, m->my, m->mw, m->mh);
                }
            }
            focus(NULL);
            arrange(NULL);
            update_ewmh_desktops();
        }
    }
}

void configurerequest(XEvent* e) {
    Client* c;
    Monitor* m;
    XConfigureRequestEvent* ev = &e->xconfigurerequest;
    XWindowChanges wc;

    if ((c = wintoclient(ev->window))) {
        LayoutMode mode = c->mon->pertag[curtag_idx(c->mon)].mode;
        if (ev->value_mask & CWBorderWidth) {
            c->bw = c->isdock ? 0 : ev->border_width;
        } else if (c->isfloating || c->isdock || mode == LayoutFloat) {
            m = c->mon;
            if (ev->value_mask & CWX) {
                c->oldx = c->x;
                c->x = c->isdock ? ev->x : (m->mx + ev->x);
            }
            if (ev->value_mask & CWY) {
                c->oldy = c->y;
                c->y = c->isdock ? ev->y : (m->my + ev->y);
            }
            if (ev->value_mask & CWWidth) {
                c->oldw = c->w;
                c->w = ev->width;
            }
            if (ev->value_mask & CWHeight) {
                c->oldh = c->h;
                c->h = ev->height;
            }
            if (!c->isdock) {
                if ((c->x + c->w) > m->mx + m->mw && c->isfloating)
                    c->x = m->mx + (m->mw / 2 - WIDTH(c) / 2);
                if ((c->y + c->h) > m->my + m->mh && c->isfloating)
                    c->y = m->my + (m->mh / 2 - HEIGHT(c) / 2);
            }
            if ((ev->value_mask & (CWX | CWY)) && !(ev->value_mask & (CWWidth | CWHeight)))
                configure(c);
            if (ISVISIBLE(c))
                XMoveResizeWindow(dpy, c->win, c->x, c->y, c->w, c->h);
            if (c->isdock) {
                update_workareas();
                arrange(NULL);
            }
        } else {
            configure(c);
        }
    } else {
        wc.x = ev->x;
        wc.y = ev->y;
        wc.width = ev->width;
        wc.height = ev->height;
        wc.border_width = ev->border_width;
        wc.sibling = ev->above;
        wc.stack_mode = ev->detail;
        XConfigureWindow(dpy, ev->window, ev->value_mask, &wc);
    }
    XSync(dpy, False);
}

Monitor*
createmon(void) {
    Monitor* m = ecalloc(1, sizeof(Monitor));
    m->tagset[0] = m->tagset[1] = 1U;
    for (int i = 0; i < AS_MAX_TAGS; i++) {
        m->pertag[i].mode = LayoutTile;
        m->pertag[i].mfact = default_mfact;
        m->pertag[i].nmaster = default_nmaster;
    }
    return m;
}

void destroynotify(XEvent* e) {
    Client* c;
    XDestroyWindowEvent* ev = &e->xdestroywindow;
    if ((c = wintoclient(ev->window)))
        unmanage(c, 1);
}

void detach(Client* c) {
    Client** tc;
    for (tc = &c->mon->clients; *tc && *tc != c; tc = &(*tc)->next);
    *tc = c->next;
}

void detachstack(Client* c) {
    Client **tc, *t;
    for (tc = &c->mon->stack; *tc && *tc != c; tc = &(*tc)->snext);
    *tc = c->snext;

    if (c == c->mon->sel) {
        for (t = c->mon->stack; t && (!ISVISIBLE(t) || t->isdock); t = t->snext);
        c->mon->sel = t;
    }
}

Monitor*
dirtomon(int dir) {
    Monitor* m = NULL;
    if (dir > 0) {
        if (!(m = selmon->next))
            m = mons;
    } else if (selmon == mons) {
        for (m = mons; m->next; m = m->next);
    } else {
        for (m = mons; m->next != selmon; m = m->next);
    }
    return m;
}

void enternotify(XEvent* e) {
    Client* c;
    Monitor* m;
    XCrossingEvent* ev = &e->xcrossing;

    if ((ev->mode != NotifyNormal || ev->detail == NotifyInferior) && ev->window != root)
        return;
    c = wintoclient(ev->window);
    if (c && c->isdock)
        return;
    m = c ? c->mon : wintomon(ev->window);
    if (m != selmon) {
        unfocus(selmon->sel, 1);
        selmon = m;
    } else if (!c || c == selmon->sel) {
        return;
    }
    focus(c);
}

void focus(Client* c) {
    if (c && c->isdock)
        c = NULL;
    if (!c || !ISVISIBLE(c))
        for (c = selmon->stack; c && (!ISVISIBLE(c) || c->isdock); c = c->snext);
    if (selmon->sel && selmon->sel != c)
        unfocus(selmon->sel, 0);
    if (c) {
        if (c->mon != selmon)
            selmon = c->mon;
        if (c->isurgent)
            seturgent(c, 0);
        detachstack(c);
        attachstack(c);
        grabbuttons(c, 1);
        XSetWindowBorder(dpy, c->win, col_border_sel);
        setfocus(c);
    } else {
        XSetInputFocus(dpy, root, RevertToPointerRoot, CurrentTime);
        XDeleteProperty(dpy, root, netatom[NetActiveWindow]);
    }
    selmon->sel = c;
    state_dirty = 1;
}

void focusin(XEvent* e) {
    XFocusChangeEvent* ev = &e->xfocus;
    if (selmon->sel && ev->window != selmon->sel->win)
        setfocus(selmon->sel);
}

void focusmon_dir(int dir) {
    Monitor* m;
    if (!mons->next)
        return;
    if ((m = dirtomon(dir)) == selmon)
        return;
    unfocus(selmon->sel, 0);
    selmon = m;
    focus(NULL);
    update_ewmh_desktops();
}

void focusstack_dir(int dir) {
    Client *c = NULL, *i;
    if (!selmon->sel || (selmon->sel->isfullscreen && lockfullscreen))
        return;
    if (dir > 0) {
        for (c = selmon->sel->next; c && (!ISVISIBLE(c) || c->isdock); c = c->next);
        if (!c)
            for (c = selmon->clients; c && (!ISVISIBLE(c) || c->isdock); c = c->next);
    } else {
        for (i = selmon->clients; i != selmon->sel; i = i->next)
            if (ISVISIBLE(i) && !i->isdock)
                c = i;
        if (!c)
            for (; i; i = i->next)
                if (ISVISIBLE(i) && !i->isdock)
                    c = i;
    }
    if (c) {
        focus(c);
        restack(selmon);
    }
}

Atom getatomprop(Client* c, Atom prop) {
    int di;
    unsigned long dl;
    unsigned char* p = NULL;
    Atom da, atom = None;

    if (XGetWindowProperty(dpy, c->win, prop, 0L, sizeof(atom), False, XA_ATOM,
                           &da, &di, &dl, &dl, &p) == Success &&
        p) {
        atom = *(Atom*) p;
        XFree(p);
    }
    return atom;
}

unsigned long
getcardinalprop(Window w, Atom prop) {
    int di;
    unsigned long dl, nitems = 0;
    unsigned char* p = NULL;
    Atom da;
    unsigned long val = 0;

    if (XGetWindowProperty(dpy, w, prop, 0L, 1L, False, XA_CARDINAL,
                           &da, &di, &nitems, &dl, &p) == Success &&
        p) {
        if (nitems > 0)
            val = *(unsigned long*) p;
        XFree(p);
    }
    return val;
}

int getrootptr(int* x, int* y) {
    int di;
    unsigned int dui;
    Window dummy;
    return XQueryPointer(dpy, root, &dummy, &dummy, x, y, &di, &di, &dui);
}

long getstate(Window w) {
    int format;
    long result = -1;
    unsigned char* p = NULL;
    unsigned long n, extra;
    Atom real;

    if (XGetWindowProperty(dpy, w, wmatom[WMState], 0L, 2L, False, wmatom[WMState],
                           &real, &format, &n, &extra, &p) != Success)
        return -1;
    if (n != 0)
        result = *p;
    XFree(p);
    return result;
}

int gettextprop(Window w, Atom atom, char* text, unsigned int size) {
    char** list = NULL;
    int n;
    XTextProperty name;

    if (!text || size == 0)
        return 0;
    text[0] = '\0';
    if (!XGetTextProperty(dpy, w, &name, atom) || !name.nitems)
        return 0;
    if (name.encoding == XA_STRING) {
        strncpy(text, (char*) name.value, size - 1);
    } else if (XmbTextPropertyToTextList(dpy, &name, &list, &n) >= Success && n > 0 && *list) {
        strncpy(text, *list, size - 1);
        XFreeStringList(list);
    }
    text[size - 1] = '\0';
    XFree(name.value);
    return 1;
}

void grabbuttons(Client* c, int focused) {
    if (c->isdock)
        return;
    updatenumlockmask();
    unsigned int modifiers[] = {0, LockMask, numlockmask, numlockmask | LockMask};
    XUngrabButton(dpy, AnyButton, AnyModifier, c->win);
    if (!focused) {
        XGrabButton(dpy, AnyButton, AnyModifier, c->win, False,
                    BUTTONMASK, GrabModeSync, GrabModeSync, None, None);
    }
    for (int i = 0; i < active_nbtns; i++) {
        for (size_t j = 0; j < LENGTH(modifiers); j++) {
            XGrabButton(dpy, active_btns[i].button,
                        active_btns[i].mask | modifiers[j],
                        c->win, False, BUTTONMASK, GrabModeAsync, GrabModeSync, None, None);
        }
    }
}

void grabbuttons_all(void) {
    for (Monitor* m = mons; m; m = m->next) {
        for (Client* c = m->clients; c; c = c->next)
            grabbuttons(c, (m == selmon && m->sel == c));
    }
}

void incnmaster_delta(int delta) {
    int idx = curtag_idx(selmon);
    selmon->pertag[idx].nmaster = MAX(selmon->pertag[idx].nmaster + delta, 0);
    arrange(selmon);
}

void killclient_win(Client* c) {
    if (!c || c->isdock)
        return;
    if (!sendevent(c, wmatom[WMDelete])) {
        XGrabServer(dpy);
        XSetErrorHandler(xerrordummy);
        XSetCloseDownMode(dpy, DestroyAll);
        XKillClient(dpy, c->win);
        XSync(dpy, False);
        XSetErrorHandler(xerror);
        XUngrabServer(dpy);
    }
}

void manage(Window w, XWindowAttributes* wa) {
    Client *c, *t = NULL;
    Window trans = None;
    XWindowChanges wc;

    c = ecalloc(1, sizeof(Client));
    c->win = w;
    c->x = c->oldx = wa->x;
    c->y = c->oldy = wa->y;
    c->w = c->oldw = wa->width;
    c->h = c->oldh = wa->height;
    c->oldbw = wa->border_width;
    c->pid = getcardinalprop(w, netatom[NetWMPid]);

    updatetitle(c);
    if (XGetTransientForHint(dpy, w, &trans) && (t = wintoclient(trans))) {
        c->mon = t->mon;
        c->tags = t->tags;
        XClassHint ch = {NULL, NULL};
        if (XGetClassHint(dpy, w, &ch)) {
            snprintf(c->cls, sizeof(c->cls), "%s", ch.res_class ? ch.res_class : broken);
            if (ch.res_class) XFree(ch.res_class);
            if (ch.res_name) XFree(ch.res_name);
        } else {
            snprintf(c->cls, sizeof(c->cls), "%s", broken);
        }
    } else {
        c->mon = selmon;
        applyrules(c);
    }

    c->bw = (int) opt_borderpx;
    updatewindowtype(c);
    updatestrut(c);

    if (c->isdock) {
        c->isfloating = 1;
        c->neverfocus = 1;
        c->bw = 0;
        c->tags = ~0U;
        c->mon = recttomon(c->x, c->y, c->w, c->h);
    } else {
        if (c->x + WIDTH(c) > c->mon->wx + c->mon->ww)
            c->x = c->mon->wx + c->mon->ww - WIDTH(c);
        if (c->y + HEIGHT(c) > c->mon->wy + c->mon->wh)
            c->y = c->mon->wy + c->mon->wh - HEIGHT(c);
        c->x = MAX(c->x, c->mon->wx);
        c->y = MAX(c->y, c->mon->wy);
        c->bw = c->isfullscreen ? 0 : (int) opt_borderpx;
    }

    wc.border_width = c->bw;
    XConfigureWindow(dpy, w, CWBorderWidth, &wc);
    if (!c->isdock)
        XSetWindowBorder(dpy, w, col_border_norm);
    configure(c);
    updatesizehints(c);
    updatewmhints(c);
    XSelectInput(dpy, w, EnterWindowMask | FocusChangeMask | PropertyChangeMask | StructureNotifyMask);
    grabbuttons(c, 0);
    if (!c->isfloating && !c->isdock)
        c->isfloating = c->oldstate = (trans != None || c->isfixed);
    attach(c);
    attachstack(c);
    XChangeProperty(dpy, root, netatom[NetClientList], XA_WINDOW, 32, PropModeAppend,
                    (unsigned char*) &(c->win), 1);
    updateclientdesktop(c);
    if (c->isdock) {
        XMoveResizeWindow(dpy, c->win, c->x, c->y, c->w, c->h);
        setclientstate(c, NormalState);
        XMapWindow(dpy, c->win);
        update_workareas();
        arrange(NULL);
        update_ewmh_desktops();
        return;
    }

    XMoveResizeWindow(dpy, c->win, c->x + 2 * sw, c->y, c->w, c->h);
    setclientstate(c, NormalState);
    if (c->mon == selmon)
        unfocus(selmon->sel, 0);
    c->mon->sel = c;
    arrange(c->mon);
    XMapWindow(dpy, c->win);
    focus(NULL);
}

void mappingnotify(XEvent* e) {
    XMappingEvent* ev = &e->xmapping;
    XRefreshKeyboardMapping(ev);
    if (ev->request == MappingModifier)
        grabbuttons_all();
}

void maprequest(XEvent* e) {
    static XWindowAttributes wa;
    XMapRequestEvent* ev = &e->xmaprequest;
    if (!XGetWindowAttributes(dpy, ev->window, &wa) || wa.override_redirect)
        return;
    if (!wintoclient(ev->window))
        manage(ev->window, &wa);
}

void monocle(Monitor* m) {
    for (Client* c = nexttiled(m->clients); c; c = nexttiled(c->next))
        resize(c, m->wx, m->wy, m->ww - 2 * c->bw, m->wh - 2 * c->bw, 0);
}

void motionnotify(XEvent* e) {
    static Monitor* mon = NULL;
    Monitor* m;
    XMotionEvent* ev = &e->xmotion;
    if (ev->window != root)
        return;
    if ((m = recttomon(ev->x_root, ev->y_root, 1, 1)) != mon && mon) {
        unfocus(selmon->sel, 1);
        selmon = m;
        focus(NULL);
    }
    mon = m;
}

void movemouse(void) {
    int x, y, ocx, ocy, nx, ny;
    Client* c;
    Monitor* m;
    XEvent ev;
    Time lasttime = 0;

    if (!(c = selmon->sel) || c->isfullscreen || c->isdock)
        return;
    restack(selmon);
    ocx = c->x;
    ocy = c->y;
    if (XGrabPointer(dpy, root, False, MOUSEMASK, GrabModeAsync, GrabModeAsync,
                     None, cursor[CurMove], CurrentTime) != GrabSuccess)
        return;
    if (!getrootptr(&x, &y)) {
        XUngrabPointer(dpy, CurrentTime);
        return;
    }
    LayoutMode mode = selmon->pertag[curtag_idx(selmon)].mode;
    do {
        XMaskEvent(dpy, MOUSEMASK | ExposureMask | SubstructureRedirectMask, &ev);
        switch (ev.type) {
        case ConfigureRequest:
        case MapRequest:
            handler[ev.type](&ev);
            break;
        case MotionNotify:
            if ((ev.xmotion.time - lasttime) <= (Time) (1000 / refreshrate))
                continue;
            lasttime = ev.xmotion.time;

            nx = ocx + (ev.xmotion.x - x);
            ny = ocy + (ev.xmotion.y - y);
            if (abs(selmon->wx - nx) < (int) snap)
                nx = selmon->wx;
            else if (abs((selmon->wx + selmon->ww) - (nx + WIDTH(c))) < (int) snap)
                nx = selmon->wx + selmon->ww - WIDTH(c);
            if (abs(selmon->wy - ny) < (int) snap)
                ny = selmon->wy;
            else if (abs((selmon->wy + selmon->wh) - (ny + HEIGHT(c))) < (int) snap)
                ny = selmon->wy + selmon->wh - HEIGHT(c);
            if (!c->isfloating && mode != LayoutFloat &&
                (abs(nx - c->x) > (int) snap || abs(ny - c->y) > (int) snap))
                togglefloating_cur();
            if (mode == LayoutFloat || c->isfloating)
                resize(c, nx, ny, c->w, c->h, 1);
            break;
        }
    } while (ev.type != ButtonRelease);
    XUngrabPointer(dpy, CurrentTime);
    if ((m = recttomon(c->x, c->y, c->w, c->h)) != selmon) {
        sendmon(c, m);
        selmon = m;
        focus(NULL);
    }
    state_dirty = 1;
}

Client*
nexttiled(Client* c) {
    for (; c && (c->isfloating || c->isdock || !ISVISIBLE(c)); c = c->next);
    return c;
}

void pop(Client* c) {
    detach(c);
    attach(c);
    focus(c);
    arrange(c->mon);
}

void propertynotify(XEvent* e) {
    Client* c;
    Window trans;
    XPropertyEvent* ev = &e->xproperty;

    if (ev->state == PropertyDelete) {
        if ((c = wintoclient(ev->window)) &&
            (ev->atom == netatom[NetWMStrutPartial] || ev->atom == netatom[NetWMStrut])) {
            updatestrut(c);
            update_workareas();
            arrange(NULL);
            update_ewmh_desktops();
        }
        return;
    }
    if ((c = wintoclient(ev->window))) {
        switch (ev->atom) {
        case XA_WM_TRANSIENT_FOR:
            if (!c->isfloating && !c->isdock &&
                XGetTransientForHint(dpy, c->win, &trans) &&
                (c->isfloating = (wintoclient(trans) != NULL)))
                arrange(c->mon);
            break;
        case XA_WM_NORMAL_HINTS:
            c->hintsvalid = 0;
            break;
        case XA_WM_HINTS:
            updatewmhints(c);
            state_dirty = 1;
            break;
        default:
            break;
        }
        if (ev->atom == XA_WM_NAME || ev->atom == netatom[NetWMName]) {
            updatetitle(c);
            state_dirty = 1;
        }
        if (ev->atom == netatom[NetWMWindowType] || ev->atom == netatom[NetWMState])
            updatewindowtype(c);
        if (ev->atom == netatom[NetWMStrutPartial] || ev->atom == netatom[NetWMStrut]) {
            updatestrut(c);
            update_workareas();
            arrange(NULL);
            update_ewmh_desktops();
        }
    }
}

Monitor*
recttomon(int x, int y, int w, int h) {
    Monitor *m, *r = selmon;
    int a, area = 0;
    for (m = mons; m; m = m->next) {
        if ((a = INTERSECT(x, y, w, h, m)) > area) {
            area = a;
            r = m;
        }
    }
    return r;
}

void resize(Client* c, int x, int y, int w, int h, int interact) {
    if (applysizehints(c, &x, &y, &w, &h, interact))
        resizeclient(c, x, y, w, h);
}

void resizeclient(Client* c, int x, int y, int w, int h) {
    XWindowChanges wc;
    c->oldx = c->x;
    c->x = wc.x = x;
    c->oldy = c->y;
    c->y = wc.y = y;
    c->oldw = c->w;
    c->w = wc.width = w;
    c->oldh = c->h;
    c->h = wc.height = h;
    wc.border_width = c->bw;
    XConfigureWindow(dpy, c->win, CWX | CWY | CWWidth | CWHeight | CWBorderWidth, &wc);
    configure(c);
    XSync(dpy, False);
}

void resizemouse(void) {
    int ocx, ocy, nw, nh;
    Client* c;
    Monitor* m;
    XEvent ev;
    Time lasttime = 0;

    if (!(c = selmon->sel) || c->isfullscreen || c->isdock)
        return;
    restack(selmon);
    ocx = c->x;
    ocy = c->y;
    if (XGrabPointer(dpy, root, False, MOUSEMASK, GrabModeAsync, GrabModeAsync,
                     None, cursor[CurResize], CurrentTime) != GrabSuccess)
        return;
    XWarpPointer(dpy, None, c->win, 0, 0, 0, 0, c->w + c->bw - 1, c->h + c->bw - 1);
    LayoutMode mode = selmon->pertag[curtag_idx(selmon)].mode;
    do {
        XMaskEvent(dpy, MOUSEMASK | ExposureMask | SubstructureRedirectMask, &ev);
        switch (ev.type) {
        case ConfigureRequest:
        case MapRequest:
            handler[ev.type](&ev);
            break;
        case MotionNotify:
            if ((ev.xmotion.time - lasttime) <= (Time) (1000 / refreshrate))
                continue;
            lasttime = ev.xmotion.time;

            nw = MAX(ev.xmotion.x - ocx - 2 * c->bw + 1, 1);
            nh = MAX(ev.xmotion.y - ocy - 2 * c->bw + 1, 1);
            if (c->mon->wx + nw >= selmon->wx && c->mon->wx + nw <= selmon->wx + selmon->ww &&
                c->mon->wy + nh >= selmon->wy && c->mon->wy + nh <= selmon->wy + selmon->wh) {
                if (!c->isfloating && mode != LayoutFloat &&
                    (abs(nw - c->w) > (int) snap || abs(nh - c->h) > (int) snap))
                    togglefloating_cur();
            }
            if (mode == LayoutFloat || c->isfloating)
                resize(c, c->x, c->y, nw, nh, 1);
            break;
        }
    } while (ev.type != ButtonRelease);
    XWarpPointer(dpy, None, c->win, 0, 0, 0, 0, c->w + c->bw - 1, c->h + c->bw - 1);
    XUngrabPointer(dpy, CurrentTime);
    while (XCheckMaskEvent(dpy, EnterWindowMask, &ev));
    if ((m = recttomon(c->x, c->y, c->w, c->h)) != selmon) {
        sendmon(c, m);
        selmon = m;
        focus(NULL);
    }
    state_dirty = 1;
}

/* 4-layer strict top-to-bottom restack:
 * Default: Fullscreen (L3) > Above/Pin (L2) > Dock (L1) > Floating > Tiled (L0).
 * When opt_pin_above_fs is enabled, Above/Pin rises above Fullscreen. */
void restack(Monitor* m) {
    int count = 0;
    for (Client* c = m->stack; c; c = c->snext)
        if (ISVISIBLE(c))
            count++;
    if (count == 0)
        return;

    Window* wins = as_xmalloc((size_t) count * sizeof(Window));
    int idx = 0;
    LayoutMode mode = m->pertag[curtag_idx(m)].mode;

    if (opt_pin_above_fs) {
        for (Client* c = m->stack; c; c = c->snext)
            if (ISVISIBLE(c) && c->isabove && !c->isdock)
                wins[idx++] = c->win;
        for (Client* c = m->stack; c; c = c->snext)
            if (ISVISIBLE(c) && c->isfullscreen && !c->isabove && !c->isdock)
                wins[idx++] = c->win;
    } else {
        for (Client* c = m->stack; c; c = c->snext)
            if (ISVISIBLE(c) && c->isfullscreen && !c->isdock)
                wins[idx++] = c->win;
        for (Client* c = m->stack; c; c = c->snext)
            if (ISVISIBLE(c) && c->isabove && !c->isfullscreen && !c->isdock)
                wins[idx++] = c->win;
    }
    for (Client* c = m->stack; c; c = c->snext)
        if (ISVISIBLE(c) && c->isdock)
            wins[idx++] = c->win;
    for (Client* c = m->stack; c; c = c->snext)
        if (ISVISIBLE(c) && !c->isfullscreen && !c->isabove && !c->isdock &&
            (c->isfloating || mode == LayoutFloat))
            wins[idx++] = c->win;
    for (Client* c = m->stack; c; c = c->snext)
        if (ISVISIBLE(c) && !c->isfullscreen && !c->isabove && !c->isdock &&
            !c->isfloating && mode != LayoutFloat)
            wins[idx++] = c->win;

    if (idx > 0) {
        XRaiseWindow(dpy, wins[0]);
        if (idx > 1)
            XRestackWindows(dpy, wins, idx);
    }
    free(wins);

    XSync(dpy, False);
    XEvent ev;
    while (XCheckMaskEvent(dpy, EnterWindowMask, &ev));
}

void scan(void) {
    unsigned int i, num;
    Window d1, d2, *wins = NULL;
    XWindowAttributes wa;

    if (XQueryTree(dpy, root, &d1, &d2, &wins, &num)) {
        for (i = 0; i < num; i++) {
            if (!XGetWindowAttributes(dpy, wins[i], &wa) ||
                wa.override_redirect || XGetTransientForHint(dpy, wins[i], &d1))
                continue;
            if (wa.map_state == IsViewable || getstate(wins[i]) == IconicState)
                manage(wins[i], &wa);
        }
        for (i = 0; i < num; i++) {
            if (!XGetWindowAttributes(dpy, wins[i], &wa))
                continue;
            if (XGetTransientForHint(dpy, wins[i], &d1) &&
                (wa.map_state == IsViewable || getstate(wins[i]) == IconicState))
                manage(wins[i], &wa);
        }
        if (wins)
            XFree(wins);
    }
}

void sendmon(Client* c, Monitor* m) {
    if (c->mon == m || c->isdock)
        return;
    unfocus(c, 1);
    detach(c);
    detachstack(c);
    c->mon = m;
    c->tags = m->tagset[m->seltags];
    attach(c);
    attachstack(c);
    updateclientdesktop(c);
    if (c->isfullscreen)
        resizeclient(c, m->mx, m->my, m->mw, m->mh);
    focus(NULL);
    arrange(NULL);
}

void setabove(Client* c, int above) {
    if (c->isdock)
        return;
    c->isabove = above ? 1 : 0;
    if (c->isabove)
        c->isfloating = 1;

    Atom states[2];
    int n = 0;
    if (c->isfullscreen)
        states[n++] = netatom[NetWMFullscreen];
    if (c->isabove)
        states[n++] = netatom[NetWMStateAbove];
    XChangeProperty(dpy, c->win, netatom[NetWMState], XA_ATOM, 32,
                    PropModeReplace, (unsigned char*) states, n);
    arrange(c->mon);
}

void setclientstate(Client* c, long state) {
    long data[] = {state, None};
    XChangeProperty(dpy, c->win, wmatom[WMState], wmatom[WMState], 32,
                    PropModeReplace, (unsigned char*) data, 2);
}

int sendevent(Client* c, Atom proto) {
    int n;
    Atom* protocols;
    int exists = 0;
    XEvent ev;

    if (XGetWMProtocols(dpy, c->win, &protocols, &n)) {
        while (!exists && n--)
            exists = protocols[n] == proto;
        XFree(protocols);
    }
    if (exists) {
        ev.type = ClientMessage;
        ev.xclient.window = c->win;
        ev.xclient.message_type = wmatom[WMProtocols];
        ev.xclient.format = 32;
        ev.xclient.data.l[0] = (long) proto;
        ev.xclient.data.l[1] = CurrentTime;
        XSendEvent(dpy, c->win, False, NoEventMask, &ev);
    }
    return exists;
}

void setfocus(Client* c) {
    if (!c->neverfocus)
        XSetInputFocus(dpy, c->win, RevertToPointerRoot, CurrentTime);
    XChangeProperty(dpy, root, netatom[NetActiveWindow], XA_WINDOW, 32,
                    PropModeReplace, (unsigned char*) &c->win, 1);
    sendevent(c, wmatom[WMTakeFocus]);
}

void setfullscreen(Client* c, int fullscreen) {
    if (c->isdock)
        return;
    if (fullscreen && !c->isfullscreen) {
        c->isfullscreen = 1;
        c->oldstate = c->isfloating;
        c->oldbw = c->bw;
        c->bw = 0;
        c->isfloating = 1;
        Atom states[2];
        int n = 0;
        states[n++] = netatom[NetWMFullscreen];
        if (c->isabove)
            states[n++] = netatom[NetWMStateAbove];
        XChangeProperty(dpy, c->win, netatom[NetWMState], XA_ATOM, 32,
                        PropModeReplace, (unsigned char*) states, n);
        resizeclient(c, c->mon->mx, c->mon->my, c->mon->mw, c->mon->mh);
        restack(c->mon);
        state_dirty = 1;
    } else if (!fullscreen && c->isfullscreen) {
        c->isfullscreen = 0;
        c->isfloating = c->oldstate;
        c->bw = c->oldbw;
        c->x = c->oldx;
        c->y = c->oldy;
        c->w = c->oldw;
        c->h = c->oldh;
        Atom states[1];
        int n = 0;
        if (c->isabove)
            states[n++] = netatom[NetWMStateAbove];
        XChangeProperty(dpy, c->win, netatom[NetWMState], XA_ATOM, 32,
                        PropModeReplace, (unsigned char*) states, n);
        resizeclient(c, c->x, c->y, c->w, c->h);
        arrange(c->mon);
    }
}

void setlayout_mode(LayoutMode mode) {
    int idx = curtag_idx(selmon);
    selmon->pertag[idx].mode = mode;
    arrange(selmon);
}

void setmfact_val(float delta) {
    int idx = curtag_idx(selmon);
    if (selmon->pertag[idx].mode != LayoutTile)
        return;
    float f = (delta > 1.0f) ? (delta - 1.0f) : (selmon->pertag[idx].mfact + delta);
    if (f < 0.05f || f > 0.95f)
        return;
    selmon->pertag[idx].mfact = f;
    arrange(selmon);
}

void set_tagcount(int n) {
    if (n < 1 || n > AS_MAX_TAGS)
        return;
    if (n == tagcount)
        return;
    tagcount = n;
    unsigned int mask = TAGMASK;
    unsigned int last_bit = 1U << (tagcount - 1);

    for (Monitor* m = mons; m; m = m->next) {
        for (int s = 0; s < 2; s++) {
            m->tagset[s] &= mask;
            if (m->tagset[s] == 0)
                m->tagset[s] = last_bit;
        }
        for (Client* c = m->clients; c; c = c->next) {
            if (c->isdock)
                continue;
            c->tags &= mask;
            if (c->tags == 0)
                c->tags = last_bit;
            updateclientdesktop(c);
        }
    }
    update_ewmh_desktops();
    focus(NULL);
    arrange(NULL);
}

void seturgent(Client* c, int urg) {
    XWMHints* wmh;
    c->isurgent = urg;
    if (!(wmh = XGetWMHints(dpy, c->win)))
        return;
    wmh->flags = urg ? (wmh->flags | XUrgencyHint) : (wmh->flags & ~XUrgencyHint);
    XSetWMHints(dpy, c->win, wmh);
    XFree(wmh);
    state_dirty = 1;
}

void showhide(Client* c) {
    if (!c)
        return;
    if (ISVISIBLE(c)) {
        XMoveResizeWindow(dpy, c->win, c->x, c->y, c->w, c->h);
        LayoutMode mode = c->mon->pertag[curtag_idx(c->mon)].mode;
        if (!c->isdock && (mode == LayoutFloat || c->isfloating) && !c->isfullscreen)
            resize(c, c->x, c->y, c->w, c->h, 0);
        showhide(c->snext);
    } else {
        showhide(c->snext);
        XMoveWindow(dpy, c->win, WIDTH(c) * -2, c->y);
    }
}

void tag_client(unsigned int mask) {
    if (selmon->sel && !selmon->sel->isdock && (mask & TAGMASK)) {
        selmon->sel->tags = mask & TAGMASK;
        updateclientdesktop(selmon->sel);
        focus(NULL);
        arrange(selmon);
    }
}

void tagmon_dir(int dir) {
    if (!selmon->sel || !mons->next)
        return;
    sendmon(selmon->sel, dirtomon(dir));
}

void tile(Monitor* m) {
    unsigned int i, n, h, mw, my, ty;
    Client* c;
    int idx = curtag_idx(m);
    int nmaster = m->pertag[idx].nmaster;
    float mfact = m->pertag[idx].mfact;
    int g = (int) opt_gappx;

    for (n = 0, c = nexttiled(m->clients); c; c = nexttiled(c->next), n++);
    if (n == 0)
        return;

    int ww = MAX(1, m->ww - 2 * g);
    int wh = MAX(1, m->wh - 2 * g);
    int wx = m->wx + g;
    int wy = m->wy + g;

    if ((int) n > nmaster)
        mw = nmaster ? (unsigned int) (ww * mfact) : 0;
    else
        mw = (unsigned int) ww;

    for (i = my = ty = 0, c = nexttiled(m->clients); c; c = nexttiled(c->next), i++) {
        int split = ((int) n > nmaster && nmaster > 0);
        if ((int) i < nmaster) {
            unsigned int rem = (unsigned int) MIN((int) n, nmaster) - i;
            int avail = wh - (int) my - (int) (rem - 1) * g;
            h = (unsigned int) MAX(1, avail / (int) rem);
            int mw_col = (int) mw - (split ? g / 2 : 0);
            int mx_col = (opt_master_right && split) ? (wx + ww - mw_col) : wx;
            int cw = mw_col - 2 * c->bw;
            resize(c, mx_col, wy + (int) my, MAX(1, cw), MAX(1, (int) h - 2 * c->bw), 0);
            if ((int) my + HEIGHT(c) + g < wh)
                my += (unsigned int) (HEIGHT(c) + g);
        } else {
            unsigned int rem = n - i;
            int avail = wh - (int) ty - (int) (rem - 1) * g;
            h = (unsigned int) MAX(1, avail / (int) rem);
            int sw_col = split ? (ww - (int) mw - (g - g / 2)) : ww;
            int sx_col = (opt_master_right || !split) ? wx : (wx + (int) mw + (g - g / 2));
            int cw = sw_col - 2 * c->bw;
            resize(c, sx_col, wy + (int) ty, MAX(1, cw), MAX(1, (int) h - 2 * c->bw), 0);
            if ((int) ty + HEIGHT(c) + g < wh)
                ty += (unsigned int) (HEIGHT(c) + g);
        }
    }
}

void togglefloating_cur(void) {
    if (!selmon->sel || selmon->sel->isfullscreen || selmon->sel->isdock)
        return;
    selmon->sel->isfloating = !selmon->sel->isfloating || selmon->sel->isfixed;
    if (selmon->sel->isfloating)
        resize(selmon->sel, selmon->sel->x, selmon->sel->y,
               selmon->sel->w, selmon->sel->h, 0);
    arrange(selmon);
}

void toggleview_mask(unsigned int mask) {
    unsigned int newtagset = selmon->tagset[selmon->seltags] ^ (mask & TAGMASK);
    if (newtagset) {
        selmon->tagset[selmon->seltags] = newtagset;
        update_ewmh_desktops();
        focus(NULL);
        arrange(selmon);
    }
}

void unfocus(Client* c, int setfocus_flag) {
    if (!c)
        return;
    grabbuttons(c, 0);
    if (!c->isdock)
        XSetWindowBorder(dpy, c->win, col_border_norm);
    if (setfocus_flag) {
        XSetInputFocus(dpy, root, RevertToPointerRoot, CurrentTime);
        XDeleteProperty(dpy, root, netatom[NetActiveWindow]);
    }
}

void unmanage(Client* c, int destroyed) {
    Monitor* m = c->mon;
    int was_dock = c->isdock;
    XWindowChanges wc;

    detach(c);
    detachstack(c);
    if (!destroyed) {
        wc.border_width = c->oldbw;
        XGrabServer(dpy);
        XSetErrorHandler(xerrordummy);
        XSelectInput(dpy, c->win, NoEventMask);
        XConfigureWindow(dpy, c->win, CWBorderWidth, &wc);
        XUngrabButton(dpy, AnyButton, AnyModifier, c->win);
        setclientstate(c, WithdrawnState);
        XSync(dpy, False);
        XSetErrorHandler(xerror);
        XUngrabServer(dpy);
    }
    free(c);
    updateclientlist();
    if (was_dock) {
        update_workareas();
        update_ewmh_desktops();
        arrange(NULL);
    } else {
        focus(NULL);
        arrange(m);
    }
}

void unmapnotify(XEvent* e) {
    Client* c;
    XUnmapEvent* ev = &e->xunmap;
    if ((c = wintoclient(ev->window))) {
        if (ev->send_event)
            setclientstate(c, WithdrawnState);
        else
            unmanage(c, 0);
    }
}

void updateclientdesktop(Client* c) {
    if (c->isdock) {
        unsigned long all = 0xffffffffUL;
        XChangeProperty(dpy, c->win, netatom[NetWMDesktop], XA_CARDINAL, 32,
                        PropModeReplace, (unsigned char*) &all, 1);
        return;
    }
    unsigned long desktop = 0;
    for (int i = 0; i < tagcount; i++) {
        if (c->tags & (1U << i)) {
            desktop = (unsigned long) i;
            break;
        }
    }
    XChangeProperty(dpy, c->win, netatom[NetWMDesktop], XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char*) &desktop, 1);
}

void update_ewmh_desktops(void) {
    unsigned long ndesk = (unsigned long) tagcount;
    unsigned long cur = (unsigned long) (selmon ? curtag_idx(selmon) : 0);

    XChangeProperty(dpy, root, netatom[NetNumberOfDesktops], XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char*) &ndesk, 1);
    XChangeProperty(dpy, root, netatom[NetCurrentDesktop], XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char*) &cur, 1);

    if (mons) {
        unsigned long wa[AS_MAX_TAGS * 4];
        for (int i = 0; i < tagcount; i++) {
            wa[i * 4 + 0] = (unsigned long) mons->wx;
            wa[i * 4 + 1] = (unsigned long) mons->wy;
            wa[i * 4 + 2] = (unsigned long) mons->ww;
            wa[i * 4 + 3] = (unsigned long) mons->wh;
        }
        XChangeProperty(dpy, root, netatom[NetWorkarea], XA_CARDINAL, 32,
                        PropModeReplace, (unsigned char*) wa, tagcount * 4);
    }
}

/* Multi-monitor strut deduction: supports standard _NET_WM_STRUT_PARTIAL on outer edges
 * and monitor-local deduction for inner dock bars on tiled multi-monitor setups. */
void update_workareas(void) {
    for (Monitor* m = mons; m; m = m->next) {
        int left = m->mx;
        int right = m->mx + m->mw;
        int top = m->my;
        int bottom = m->my + m->mh;

        for (Monitor* dm = mons; dm; dm = dm->next) {
            for (Client* c = dm->clients; c; c = c->next) {
                if (!c->isdock)
                    continue;
                int in_mon = (INTERSECT(c->x, c->y, c->w, c->h, m) > 0);
                if (c->has_strut) {
                    long sl = c->strut[0], sr = c->strut[1], st = c->strut[2], sb = c->strut[3];
                    long lys = c->strut[4], lye = c->strut[5];
                    long rys = c->strut[6], rye = c->strut[7];
                    long txs = c->strut[8], txe = c->strut[9];
                    long bxs = c->strut[10], bxe = c->strut[11];

                    if (st > 0 && txe >= m->mx && txs < m->mx + m->mw) {
                        int edge = (int) st;
                        if (in_mon && c->y >= m->my && c->y + c->h <= m->my + m->mh / 2)
                            edge = MAX(edge, c->y + c->h);
                        if (edge > top && edge < bottom)
                            top = edge;
                    }
                    if (sb > 0 && bxe >= m->mx && bxs < m->mx + m->mw) {
                        int edge = sh - (int) sb;
                        if (in_mon && c->y >= m->my + m->mh / 2)
                            edge = MIN(edge, c->y);
                        if (edge < bottom && edge > top)
                            bottom = edge;
                    }
                    if (sl > 0 && lye >= m->my && lys < m->my + m->mh) {
                        int edge = (int) sl;
                        if (in_mon && c->x >= m->mx && c->x + c->w <= m->mx + m->mw / 2)
                            edge = MAX(edge, c->x + c->w);
                        if (edge > left && edge < right)
                            left = edge;
                    }
                    if (sr > 0 && rye >= m->my && rys < m->my + m->mh) {
                        int edge = sw - (int) sr;
                        if (in_mon && c->x >= m->mx + m->mw / 2)
                            edge = MIN(edge, c->x);
                        if (edge < right && edge > left)
                            right = edge;
                    }
                } else if (in_mon) {
                    /* Fallback for dock without strut property: deduct from monitor geometry directly */
                    if (c->w >= m->mw / 2 && c->h < m->mh / 4) {
                        if (c->y <= m->my + 4)
                            top = MAX(top, c->y + c->h);
                        else if (c->y + c->h >= m->my + m->mh - 4)
                            bottom = MIN(bottom, c->y);
                    } else if (c->h >= m->mh / 2 && c->w < m->mw / 4) {
                        if (c->x <= m->mx + 4)
                            left = MAX(left, c->x + c->w);
                        else if (c->x + c->w >= m->mx + m->mw - 4)
                            right = MIN(right, c->x);
                    }
                }
            }
        }

        m->wx = left;
        m->wy = top;
        m->ww = MAX(1, right - left);
        m->wh = MAX(1, bottom - top);
    }
}

void updateclientlist(void) {
    XDeleteProperty(dpy, root, netatom[NetClientList]);
    for (Monitor* m = mons; m; m = m->next)
        for (Client* c = m->clients; c; c = c->next)
            XChangeProperty(dpy, root, netatom[NetClientList],
                            XA_WINDOW, 32, PropModeAppend,
                            (unsigned char*) &(c->win), 1);
}

#ifdef XINERAMA
static int
isuniquegeom(XineramaScreenInfo* unique, size_t n, XineramaScreenInfo* info) {
    while (n--)
        if (unique[n].x_org == info->x_org && unique[n].y_org == info->y_org &&
            unique[n].width == info->width && unique[n].height == info->height)
            return 0;
    return 1;
}
#endif

int updategeom(void) {
    int dirty = 0;

#ifdef XINERAMA
    if (XineramaIsActive(dpy)) {
        int i, j, n, nn;
        Client* c;
        Monitor* m;
        XineramaScreenInfo* info = XineramaQueryScreens(dpy, &nn);
        XineramaScreenInfo* unique = ecalloc((size_t) nn, sizeof(XineramaScreenInfo));

        for (n = 0, m = mons; m; m = m->next, n++);
        for (i = 0, j = 0; i < nn; i++)
            if (isuniquegeom(unique, (size_t) j, &info[i]))
                memcpy(&unique[j++], &info[i], sizeof(XineramaScreenInfo));
        XFree(info);
        nn = j;

        for (i = n; i < nn; i++) {
            for (m = mons; m && m->next; m = m->next);
            if (m)
                m->next = createmon();
            else
                mons = createmon();
        }
        for (i = 0, m = mons; i < nn && m; m = m->next, i++) {
            if (i >= n ||
                unique[i].x_org != m->mx || unique[i].y_org != m->my ||
                unique[i].width != m->mw || unique[i].height != m->mh) {
                dirty = 1;
                m->num = i;
                m->mx = m->wx = unique[i].x_org;
                m->my = m->wy = unique[i].y_org;
                m->mw = m->ww = unique[i].width;
                m->mh = m->wh = unique[i].height;
            }
        }
        for (i = nn; i < n; i++) {
            for (m = mons; m && m->next; m = m->next);
            while ((c = m->clients)) {
                dirty = 1;
                m->clients = c->next;
                detachstack(c);
                c->mon = mons;
                attach(c);
                attachstack(c);
            }
            if (m == selmon)
                selmon = mons;
            cleanupmon(m);
        }
        free(unique);
    } else
#endif
    {
        if (!mons)
            mons = createmon();
        if (mons->mw != sw || mons->mh != sh) {
            dirty = 1;
            mons->num = 0;
            mons->mx = mons->wx = 0;
            mons->my = mons->wy = 0;
            mons->mw = mons->ww = sw;
            mons->mh = mons->wh = sh;
        }
    }
    if (dirty) {
        selmon = mons;
        selmon = wintomon(root);
    }
    return dirty;
}

void updatenumlockmask(void) {
    XModifierKeymap* modmap = XGetModifierMapping(dpy);
    numlockmask = 0;
    if (!modmap)
        return;
    KeyCode nl = XKeysymToKeycode(dpy, XK_Num_Lock);
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < modmap->max_keypermod; j++)
            if (modmap->modifiermap[i * modmap->max_keypermod + j] == nl)
                numlockmask = (1U << i);
    XFreeModifiermap(modmap);
}

void updatesizehints(Client* c) {
    long msize;
    XSizeHints size;

    if (c->ignorehints) {
        c->basew = c->baseh = 0;
        c->incw = c->inch = 0;
        c->maxw = c->maxh = 0;
        c->minw = c->minh = 0;
        c->mina = c->maxa = 0.0f;
        c->isfixed = 0;
        c->hintsvalid = 1;
        return;
    }

    if (!XGetWMNormalHints(dpy, c->win, &size, &msize))
        size.flags = PSize;
    if (size.flags & PBaseSize) {
        c->basew = MAX(0, size.base_width);
        c->baseh = MAX(0, size.base_height);
    } else if (size.flags & PMinSize) {
        c->basew = MAX(0, size.min_width);
        c->baseh = MAX(0, size.min_height);
    } else {
        c->basew = c->baseh = 0;
    }
    if (size.flags & PResizeInc) {
        c->incw = MAX(0, size.width_inc);
        c->inch = MAX(0, size.height_inc);
    } else {
        c->incw = c->inch = 0;
    }
    if (size.flags & PMaxSize) {
        c->maxw = MAX(0, size.max_width);
        c->maxh = MAX(0, size.max_height);
    } else {
        c->maxw = c->maxh = 0;
    }
    if (size.flags & PMinSize) {
        c->minw = MAX(0, size.min_width);
        c->minh = MAX(0, size.min_height);
    } else if (size.flags & PBaseSize) {
        c->minw = MAX(0, size.base_width);
        c->minh = MAX(0, size.base_height);
    } else {
        c->minw = c->minh = 0;
    }
    if ((size.flags & PAspect) && size.min_aspect.x > 0 && size.max_aspect.y > 0) {
        c->mina = (float) size.min_aspect.y / (float) size.min_aspect.x;
        c->maxa = (float) size.max_aspect.x / (float) size.max_aspect.y;
    } else {
        c->maxa = c->mina = 0.0f;
    }
    c->isfixed = (c->maxw && c->maxh && c->maxw == c->minw && c->maxh == c->minh);
    c->hintsvalid = 1;
}

void updatestrut(Client* c) {
    int di;
    unsigned long nitems = 0, dl = 0;
    unsigned char* p = NULL;
    Atom da;

    memset(c->strut, 0, sizeof(c->strut));
    c->has_strut = 0;

    if (XGetWindowProperty(dpy, c->win, netatom[NetWMStrutPartial], 0L, 12L, False, XA_CARDINAL,
                           &da, &di, &nitems, &dl, &p) == Success &&
        p) {
        if (nitems >= 12) {
            unsigned long* vals = (unsigned long*) p;
            for (int i = 0; i < 12; i++)
                c->strut[i] = (long) vals[i];
            c->has_strut = 1;
        }
        XFree(p);
        if (c->has_strut)
            return;
    }
    if (XGetWindowProperty(dpy, c->win, netatom[NetWMStrut], 0L, 4L, False, XA_CARDINAL,
                           &da, &di, &nitems, &dl, &p) == Success &&
        p) {
        if (nitems >= 4) {
            unsigned long* vals = (unsigned long*) p;
            for (int i = 0; i < 4; i++)
                c->strut[i] = (long) vals[i];
            c->strut[4] = 0;
            c->strut[5] = sh;
            c->strut[6] = 0;
            c->strut[7] = sh;
            c->strut[8] = 0;
            c->strut[9] = sw;
            c->strut[10] = 0;
            c->strut[11] = sw;
            c->has_strut = 1;
        }
        XFree(p);
    }
}

void updatetitle(Client* c) {
    if (!gettextprop(c->win, netatom[NetWMName], c->name, sizeof(c->name)))
        gettextprop(c->win, XA_WM_NAME, c->name, sizeof(c->name));
    if (c->name[0] == '\0')
        snprintf(c->name, sizeof(c->name), "%s", broken);
}

void updatewindowtype(Client* c) {
    int di;
    unsigned long nitems = 0, dl = 0;
    unsigned char* p = NULL;
    Atom da;

    if (XGetWindowProperty(dpy, c->win, netatom[NetWMState], 0L, 16L, False, XA_ATOM,
                           &da, &di, &nitems, &dl, &p) == Success &&
        p) {
        Atom* atoms = (Atom*) p;
        for (unsigned long i = 0; i < nitems; i++) {
            if (atoms[i] == netatom[NetWMFullscreen])
                setfullscreen(c, 1);
            if (atoms[i] == netatom[NetWMStateAbove]) {
                c->isabove = 1;
                c->isfloating = 1;
            }
        }
        XFree(p);
    }

    Atom wtype = getatomprop(c, netatom[NetWMWindowType]);
    if (wtype == netatom[NetWMWindowTypeDialog])
        c->isfloating = 1;
    if (wtype == netatom[NetWMWindowTypeDock]) {
        c->isdock = 1;
        c->isfloating = 1;
    }
}

void updatewmhints(Client* c) {
    XWMHints* wmh = XGetWMHints(dpy, c->win);
    if (!wmh)
        return;
    if (c == selmon->sel && (wmh->flags & XUrgencyHint)) {
        wmh->flags &= ~XUrgencyHint;
        XSetWMHints(dpy, c->win, wmh);
    } else {
        c->isurgent = (wmh->flags & XUrgencyHint) ? 1 : 0;
    }
    if (wmh->flags & InputHint)
        c->neverfocus = !wmh->input;
    else
        c->neverfocus = 0;
    XFree(wmh);
}

void view_mask(unsigned int mask) {
    if (mask == 0) {
        selmon->seltags ^= 1;
    } else {
        unsigned int m = mask & TAGMASK;
        if (!m || m == selmon->tagset[selmon->seltags])
            return;
        selmon->seltags ^= 1;
        selmon->tagset[selmon->seltags] = m;
    }
    update_ewmh_desktops();
    focus(NULL);
    arrange(selmon);
}

Client*
wintoclient(Window w) {
    for (Monitor* m = mons; m; m = m->next)
        for (Client* c = m->clients; c; c = c->next)
            if (c->win == w)
                return c;
    return NULL;
}

Monitor*
wintomon(Window w) {
    int x, y;
    Client* c;
    if (w == root && getrootptr(&x, &y))
        return recttomon(x, y, 1, 1);
    if ((c = wintoclient(w)))
        return c->mon;
    return selmon;
}

int xerror(Display* d, XErrorEvent* ee) {
    if (ee->error_code == BadWindow ||
        (ee->request_code == X_SetInputFocus && ee->error_code == BadMatch) ||
        (ee->request_code == X_PolyText8 && ee->error_code == BadDrawable) ||
        (ee->request_code == X_PolyFillRectangle && ee->error_code == BadDrawable) ||
        (ee->request_code == X_PolySegment && ee->error_code == BadDrawable) ||
        (ee->request_code == X_ConfigureWindow && ee->error_code == BadMatch) ||
        (ee->request_code == X_GrabButton && ee->error_code == BadAccess) ||
        (ee->request_code == X_GrabKey && ee->error_code == BadAccess) ||
        (ee->request_code == X_CopyArea && ee->error_code == BadDrawable))
        return 0;
    as_log("dwm-modern", "fatal X error: request=%d error=%d", ee->request_code, ee->error_code);
    return xerrorxlib(d, ee);
}

int xerrordummy(Display* d, XErrorEvent* ee) {
    (void) d;
    (void) ee;
    return 0;
}

int xerrorstart(Display* d, XErrorEvent* ee) {
    (void) d;
    (void) ee;
    as_die("dwm-modern", "another window manager is already running");
    return -1;
}

void zoom_cur(void) {
    Client* c = selmon->sel;
    if (!c || c->isfloating || c->isdock ||
        selmon->pertag[curtag_idx(selmon)].mode != LayoutTile)
        return;
    if (c == nexttiled(selmon->clients) && !(c = nexttiled(c->next)))
        return;
    pop(c);
}

/* ---------- Supervisor & Watchdog ---------- */

void sighandler(int sig) {
    if (sig == SIGTERM || sig == SIGINT)
        running = 0;
    if (sigpipe[1] >= 0) {
        char b = (char) sig;
        ssize_t r = write(sigpipe[1], &b, 1);
        (void) r;
    }
}

void spawn_core(void) {
    if (!supervisor_enabled || !running)
        return;

    const char* bin = getenv("DWM_MODERN_CORE_BIN");
    if (!bin || bin[0] == '\0')
        bin = "dwm-core";

    pid_t pid = fork();
    if (pid < 0) {
        as_log("dwm-modern", "fork dwm-core failed: %s", strerror(errno));
        supervisor_record_failure("fork failed");
        return;
    }
    if (pid == 0) {
        if (dpy)
            close(ConnectionNumber(dpy));
        if (listen_fd >= 0)
            close(listen_fd);
        if (sigpipe[0] >= 0) close(sigpipe[0]);
        if (sigpipe[1] >= 0) close(sigpipe[1]);

        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_DFL;
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGPIPE, &sa, NULL);

        execlp(bin, bin, (char*) NULL);
        fprintf(stderr, "[dwm-modern] exec '%s' failed: %s\n", bin, strerror(errno));
        _exit(127);
    }

    core_pid = pid;
    last_ping_ms = as_now_ms();
    last_watchdog_ms = last_ping_ms;
    watchdog_misses = 0;
    as_log("dwm-modern", "started dwm-core (pid=%ld)", (long) core_pid);
}

void supervisor_record_failure(const char* reason) {
    uint64_t now = as_now_ms();
    int kept = 0;
    for (int i = 0; i < fail_count; i++) {
        if (now - fail_times[i] <= AS_CIRCUIT_WINDOW_MS)
            fail_times[kept++] = fail_times[i];
    }
    fail_count = kept;
    if (fail_count < AS_CIRCUIT_MAX_FAILS)
        fail_times[fail_count++] = now;

    as_log("dwm-modern", "dwm-core failure (%s) [%d/%d in %ds]",
           reason, fail_count, AS_CIRCUIT_MAX_FAILS, AS_CIRCUIT_WINDOW_MS / 1000);

    if (fail_count >= AS_CIRCUIT_MAX_FAILS) {
        as_log("dwm-modern", "circuit breaker tripped: dwm-core failed %d times within %ds; exiting to TTY",
               AS_CIRCUIT_MAX_FAILS, AS_CIRCUIT_WINDOW_MS / 1000);
        running = 0;
        exit_code = EXIT_FAILURE;
        return;
    }

    spawn_core();
}

void supervisor_watchdog_tick(uint64_t now) {
    if (!supervisor_enabled || core_pid <= 0)
        return;
    if (now - last_watchdog_ms < AS_WATCHDOG_INTERVAL_MS)
        return;
    last_watchdog_ms = now;

    if (now - last_ping_ms >= AS_WATCHDOG_INTERVAL_MS) {
        watchdog_misses++;
        as_log("dwm-modern", "dwm-core heartbeat miss %d/%d", watchdog_misses, AS_WATCHDOG_MAX_MISS);
        if (watchdog_misses >= AS_WATCHDOG_MAX_MISS) {
            as_log("dwm-modern", "dwm-core unresponsive (pid=%ld), sending SIGKILL", (long) core_pid);
            pid_t dead = core_pid;
            core_pid = -1;
            kill(dead, SIGKILL);
            waitpid(dead, NULL, 0);
            supervisor_record_failure("heartbeat timeout");
        }
    }
}

void reap_children(void) {
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        if (pid == core_pid) {
            core_pid = -1;
            if (running && supervisor_enabled)
                supervisor_record_failure("process exited");
        }
    }
}

/* ---------- IPC Control Plane (dwm.sock) ---------- */

static void
ipc_reply(int fd, const char* msg) {
    if (fd < 0)
        return;
    as_write_all_timeout(fd, msg, strlen(msg), 200);
}

static unsigned int
parse_mod_mask(const char* s) {
    unsigned int mask = 0;
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", s);
    char* save = NULL;
    for (char* tok = strtok_r(buf, "|+", &save); tok; tok = strtok_r(NULL, "|+", &save)) {
        if (strcasecmp(tok, "Mod4") == 0 || strcasecmp(tok, "Super") == 0)
            mask |= Mod4Mask;
        else if (strcasecmp(tok, "Mod1") == 0 || strcasecmp(tok, "Alt") == 0)
            mask |= Mod1Mask;
        else if (strcasecmp(tok, "Shift") == 0)
            mask |= ShiftMask;
        else if (strcasecmp(tok, "Control") == 0 || strcasecmp(tok, "Ctrl") == 0)
            mask |= ControlMask;
        else if (strcasecmp(tok, "None") == 0 || strcmp(tok, "0") == 0)
            mask |= 0;
    }
    return mask;
}

static unsigned int
parse_button_num(const char* s) {
    if (strncasecmp(s, "Button", 6) == 0)
        s += 6;
    int b = atoi(s);
    return (b >= 1 && b <= 9) ? (unsigned int) b : 0;
}

static int
parse_btn_action(const char* s, BtnAction* out) {
    if (strcmp(s, "move") == 0) {
        *out = BtnMove;
        return 0;
    }
    if (strcmp(s, "resize") == 0) {
        *out = BtnResize;
        return 0;
    }
    if (strcmp(s, "togglefloat") == 0) {
        *out = BtnToggleFloat;
        return 0;
    }
    return -1;
}

void ipc_accept(void) {
    for (;;) {
        int cfd = accept(listen_fd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        as_set_cloexec(cfd);
        as_set_nonblock(cfd);

        int slot = -1;
        for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
            if (ipc_clients[i].fd < 0) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            ipc_reply(cfd, "err too many clients\n");
            close(cfd);
            continue;
        }
        ipc_clients[slot].fd = cfd;
        as_ipc_linebuf_init(&ipc_clients[slot].lb);
        ipc_clients[slot].in_batch = 0;
        ipc_clients[slot].pending_nbtns = 0;
        ipc_clients[slot].pending_dirty = 0;
        ipc_clients[slot].pending_nrules = 0;
        ipc_clients[slot].pending_rules_dirty = 0;
        ipc_clients[slot].pending_rules_reset = 0;
    }
}

void ipc_close_client(IpcClient* ic) {
    if (ic->fd >= 0) {
        close(ic->fd);
        ic->fd = -1;
    }
    ic->in_batch = 0;
    ic->pending_nbtns = 0;
    ic->pending_dirty = 0;
    ic->pending_nrules = 0;
    ic->pending_rules_dirty = 0;
    ic->pending_rules_reset = 0;
}

void ipc_read_client(IpcClient* ic) {
    for (;;) {
        int r = as_ipc_linebuf_read(&ic->lb, ic->fd);
        if (r == -1)
            break;
        if (r <= 0) {
            ipc_close_client(ic);
            return;
        }
        char line[AS_IPC_LINE_MAX];
        for (;;) {
            int got = as_ipc_linebuf_next(&ic->lb, line, sizeof(line));
            if (got == 0)
                break;
            if (got < 0) {
                ipc_reply(ic->fd, "err line too long\n");
                continue;
            }
            ipc_handle_line(ic, line);
            if (ic->fd < 0)
                return;
        }
    }
}

void ipc_handle_line(IpcClient* ic, char* line) {
    char* argv[16];
    int argc = 0;
    char* save = NULL;
    for (char* tok = strtok_r(line, " \t", &save); tok && argc < 16; tok = strtok_r(NULL, " \t", &save))
        argv[argc++] = tok;

    if (argc == 0)
        return;

    const char* cmd = argv[0];

    if (strcmp(cmd, "ping") == 0) {
        last_ping_ms = as_now_ms();
        watchdog_misses = 0;
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "begin_batch") == 0) {
        ic->in_batch = 1;
        ic->pending_nbtns = active_nbtns;
        memcpy(ic->pending_btns, active_btns, (size_t) active_nbtns * sizeof(BtnBind));
        ic->pending_dirty = 0;
        ic->pending_nrules = active_nrules;
        memcpy(ic->pending_rules, active_rules, (size_t) active_nrules * sizeof(DynRule));
        ic->pending_rules_dirty = 0;
        ic->pending_rules_reset = 0;
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "commit") == 0) {
        if (!ic->in_batch) {
            ipc_reply(ic->fd, "err not in batch\n");
            return;
        }
        if (ic->pending_dirty) {
            active_nbtns = ic->pending_nbtns;
            memcpy(active_btns, ic->pending_btns, (size_t) active_nbtns * sizeof(BtnBind));
            grabbuttons_all();
        }
        if (ic->pending_rules_reset) {
            active_nrules = 0;
            use_dyn_rules = 0;
        } else if (ic->pending_rules_dirty) {
            active_nrules = ic->pending_nrules;
            memcpy(active_rules, ic->pending_rules, (size_t) active_nrules * sizeof(DynRule));
            use_dyn_rules = 1;
        }
        ic->in_batch = 0;
        ic->pending_dirty = 0;
        ic->pending_rules_dirty = 0;
        ic->pending_rules_reset = 0;
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "set_tags") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: set_tags <1..31>\n");
            return;
        }
        int n = atoi(argv[1]);
        if (n < 1 || n > AS_MAX_TAGS) {
            ipc_reply(ic->fd, "err tagcount out of range\n");
            return;
        }
        set_tagcount(n);
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "view") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: view <idx|0xmask|prev>\n");
            return;
        }
        if (strcmp(argv[1], "prev") == 0) {
            view_mask(0);
        } else if (strncmp(argv[1], "0x", 2) == 0 || strncmp(argv[1], "0X", 2) == 0) {
            unsigned long mask = strtoul(argv[1], NULL, 16);
            view_mask((unsigned int) mask);
        } else {
            int idx = atoi(argv[1]);
            if (idx < 0 || idx >= tagcount) {
                ipc_reply(ic->fd, "err tag index out of range\n");
                return;
            }
            view_mask(1U << idx);
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "toggleview") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: toggleview <idx>\n");
            return;
        }
        int idx = atoi(argv[1]);
        if (idx < 0 || idx >= tagcount) {
            ipc_reply(ic->fd, "err tag index out of range\n");
            return;
        }
        toggleview_mask(1U << idx);
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "setlayout") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: setlayout <T|M|F>\n");
            return;
        }
        if (strcmp(argv[1], "T") == 0)
            setlayout_mode(LayoutTile);
        else if (strcmp(argv[1], "M") == 0)
            setlayout_mode(LayoutMonocle);
        else if (strcmp(argv[1], "F") == 0)
            setlayout_mode(LayoutFloat);
        else {
            ipc_reply(ic->fd, "err invalid layout\n");
            return;
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "setmfact") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: setmfact <delta>\n");
            return;
        }
        setmfact_val((float) atof(argv[1]));
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "incnmaster") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: incnmaster <delta>\n");
            return;
        }
        incnmaster_delta(atoi(argv[1]));
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "focus") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: focus <win_id>\n");
            return;
        }
        Window w = (Window) strtoul(argv[1], NULL, 0);
        Client* c = wintoclient(w);
        if (!c || c->isdock) {
            ipc_reply(ic->fd, "err window not found\n");
            return;
        }
        if (c->mon != selmon) {
            unfocus(selmon->sel, 0);
            selmon = c->mon;
        }
        if (c->ishidden) {
            c->ishidden = 0;
            arrange(selmon);
        }
        if (!ISVISIBLE(c)) {
            selmon->seltags ^= 1;
            selmon->tagset[selmon->seltags] = c->tags;
            update_ewmh_desktops();
            arrange(selmon);
        }
        focus(c);
        restack(selmon);
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "togglehide") == 0) {
        Client* c = selmon->sel;
        if (argc >= 2) {
            Window w = (Window) strtoul(argv[1], NULL, 0);
            c = wintoclient(w);
        }
        if (!c || c->isdock) {
            ipc_reply(ic->fd, "err window not found\n");
            return;
        }
        c->ishidden = !c->ishidden;
        if (c->ishidden) {
            if (c->mon->sel == c)
                focus(NULL);
        } else {
            if (c->mon != selmon) {
                unfocus(selmon->sel, 0);
                selmon = c->mon;
            }
            if (!(c->tags & selmon->tagset[selmon->seltags])) {
                selmon->seltags ^= 1;
                selmon->tagset[selmon->seltags] = c->tags;
                update_ewmh_desktops();
            }
            focus(c);
        }
        arrange(c->mon);
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "focusstack") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: focusstack <+1|-1>\n");
            return;
        }
        focusstack_dir(atoi(argv[1]));
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "tag") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: tag <idx>\n");
            return;
        }
        int idx = atoi(argv[1]);
        if (idx < 0 || idx >= tagcount) {
            ipc_reply(ic->fd, "err tag index out of range\n");
            return;
        }
        tag_client(1U << idx);
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "kill") == 0) {
        Client* c = selmon->sel;
        if (argc >= 2) {
            Window w = (Window) strtoul(argv[1], NULL, 0);
            c = wintoclient(w);
        }
        killclient_win(c);
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "togglefloating") == 0) {
        togglefloating_cur();
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "zoom") == 0) {
        zoom_cur();
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "move") == 0) {
        if (argc < 3) {
            ipc_reply(ic->fd, "err usage: move <dx> <dy>\n");
            return;
        }
        Client* c = selmon->sel;
        if (c && !c->isfullscreen && !c->isdock) {
            if (!c->isfloating)
                c->isfloating = 1;
            resize(c, c->x + atoi(argv[1]), c->y + atoi(argv[2]), c->w, c->h, 1);
            arrange(selmon);
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "resize") == 0) {
        if (argc < 3) {
            ipc_reply(ic->fd, "err usage: resize <dw> <dh>\n");
            return;
        }
        Client* c = selmon->sel;
        if (c && !c->isfullscreen && !c->isdock) {
            if (!c->isfloating)
                c->isfloating = 1;
            resize(c, c->x, c->y, c->w + atoi(argv[1]), c->h + atoi(argv[2]), 1);
            arrange(selmon);
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "rule_reset") == 0) {
        if (ic->in_batch) {
            ic->pending_nrules = 0;
            ic->pending_rules_dirty = 0;
            ic->pending_rules_reset = 1;
        } else {
            active_nrules = 0;
            use_dyn_rules = 0;
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "rule_clear") == 0) {
        if (ic->in_batch) {
            ic->pending_nrules = 0;
            ic->pending_rules_dirty = 1;
            ic->pending_rules_reset = 0;
        } else {
            active_nrules = 0;
            use_dyn_rules = 1;
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "rule_add") == 0) {
        if (argc < 9) {
            ipc_reply(ic->fd, "err usage: rule_add <class> <instance> <title> <tags> <floating> <above> <ignorehints> <monitor>\n");
            return;
        }
        DynRule* arr = ic->in_batch ? ic->pending_rules : active_rules;
        int* narr = ic->in_batch ? &ic->pending_nrules : &active_nrules;
        if (*narr >= MAX_DYN_RULES) {
            ipc_reply(ic->fd, "err too many rules\n");
            return;
        }
        DynRule* r = &arr[*narr];
        memset(r, 0, sizeof(*r));
        if (strcmp(argv[1], "-") != 0)
            snprintf(r->class, sizeof(r->class), "%s", argv[1]);
        if (strcmp(argv[2], "-") != 0)
            snprintf(r->instance, sizeof(r->instance), "%s", argv[2]);
        if (strcmp(argv[3], "-") != 0)
            snprintf(r->title, sizeof(r->title), "%s", argv[3]);
        r->tags = (unsigned int) strtoul(argv[4], NULL, 0);
        r->isfloating = (atoi(argv[5]) != 0);
        r->isabove = (atoi(argv[6]) != 0);
        r->ignorehints = (atoi(argv[7]) != 0);
        r->monitor = atoi(argv[8]);
        (*narr)++;
        if (ic->in_batch) {
            ic->pending_rules_dirty = 1;
            ic->pending_rules_reset = 0;
        } else {
            use_dyn_rules = 1;
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "bind_btn") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: bind_btn <clear|mod btn action>\n");
            return;
        }
        BtnBind* arr = ic->in_batch ? ic->pending_btns : active_btns;
        int* narr = ic->in_batch ? &ic->pending_nbtns : &active_nbtns;

        if (strcmp(argv[1], "clear") == 0) {
            *narr = 0;
        } else {
            if (argc < 4) {
                ipc_reply(ic->fd, "err usage: bind_btn <mod> <btn> <move|resize|togglefloat>\n");
                return;
            }
            unsigned int mod = parse_mod_mask(argv[1]);
            unsigned int btn = parse_button_num(argv[2]);
            BtnAction act;
            if (!btn || parse_btn_action(argv[3], &act) != 0) {
                ipc_reply(ic->fd, "err invalid button binding\n");
                return;
            }
            if (*narr >= MAX_BTN_BINDS) {
                ipc_reply(ic->fd, "err too many button bindings\n");
                return;
            }
            arr[*narr].mask = mod;
            arr[*narr].button = btn;
            arr[*narr].action = act;
            (*narr)++;
        }
        if (ic->in_batch)
            ic->pending_dirty = 1;
        else
            grabbuttons_all();
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "set_opt") == 0) {
        if (argc < 3) {
            ipc_reply(ic->fd, "err usage: set_opt <key> <val>\n");
            return;
        }
        if (strcmp(argv[1], "border_px") == 0) {
            int v = atoi(argv[2]);
            if (v < 0 || v > 32) {
                ipc_reply(ic->fd, "err border_px out of range\n");
                return;
            }
            if (opt_borderpx != (unsigned int) v) {
                opt_borderpx = (unsigned int) v;
                for (Monitor* m = mons; m; m = m->next) {
                    for (Client* c = m->clients; c; c = c->next) {
                        if (!c->isdock && !c->isfullscreen) {
                            c->bw = (int) opt_borderpx;
                            if (ISVISIBLE(c))
                                resizeclient(c, c->x, c->y, c->w, c->h);
                            else
                                XSetWindowBorderWidth(dpy, c->win, (unsigned int) c->bw);
                        }
                    }
                }
                arrange(NULL);
            }
        } else if (strcmp(argv[1], "gap_px") == 0) {
            int v = atoi(argv[2]);
            if (v < 0 || v > 128) {
                ipc_reply(ic->fd, "err gap_px out of range\n");
                return;
            }
            if (opt_gappx != (unsigned int) v) {
                opt_gappx = (unsigned int) v;
                arrange(NULL);
            }
        } else if (strcmp(argv[1], "pin_above_fullscreen") == 0) {
            int new_pin = (atoi(argv[2]) != 0);
            if (opt_pin_above_fs != new_pin) {
                opt_pin_above_fs = new_pin;
                for (Monitor* m = mons; m; m = m->next)
                    restack(m);
            }
        } else if (strcmp(argv[1], "master_side") == 0) {
            int new_right = opt_master_right;
            if (strcmp(argv[2], "right") == 0 || strcmp(argv[2], "1") == 0) {
                new_right = 1;
            } else if (strcmp(argv[2], "left") == 0 || strcmp(argv[2], "0") == 0) {
                new_right = 0;
            } else if (strcmp(argv[2], "toggle") == 0) {
                new_right = !opt_master_right;
            } else {
                ipc_reply(ic->fd, "err master_side must be left|right|toggle\n");
                return;
            }
            if (new_right != opt_master_right) {
                opt_master_right = new_right;
                arrange(NULL);
            }
        } else if (strcmp(argv[1], "border_norm") == 0) {
            col_border_norm = parse_color(argv[2], col_border_norm);
            for (Monitor* m = mons; m; m = m->next)
                for (Client* c = m->clients; c; c = c->next)
                    if (!c->isdock && !(m == selmon && m->sel == c))
                        XSetWindowBorder(dpy, c->win, col_border_norm);
        } else if (strcmp(argv[1], "border_sel") == 0) {
            col_border_sel = parse_color(argv[2], col_border_sel);
            if (selmon && selmon->sel && !selmon->sel->isdock)
                XSetWindowBorder(dpy, selmon->sel->win, col_border_sel);
        } else if (strcmp(argv[1], "cursor_theme") == 0 || strcmp(argv[1], "cursor_size") == 0) {
            if (strcmp(argv[1], "cursor_theme") == 0) {
                XcursorSetTheme(dpy, argv[2]);
            } else {
                int sz = atoi(argv[2]);
                if (sz < 12 || sz > 64) {
                    ipc_reply(ic->fd, "err cursor_size out of range\n");
                    return;
                }
                XcursorSetDefaultSize(dpy, sz);
            }
            for (int i = 0; i < CurLast; i++)
                if (cursor[i])
                    XFreeCursor(dpy, cursor[i]);
            cursor[CurNormal] = XCreateFontCursor(dpy, XC_left_ptr);
            cursor[CurResize] = XCreateFontCursor(dpy, XC_sizing);
            cursor[CurMove] = XCreateFontCursor(dpy, XC_fleur);
            XDefineCursor(dpy, root, cursor[CurNormal]);
            XFlush(dpy);
        } else {
            ipc_reply(ic->fd, "err unknown option\n");
            return;
        }
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "focusmon") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: focusmon <+1|-1>\n");
            return;
        }
        focusmon_dir(atoi(argv[1]));
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "tagmon") == 0) {
        if (argc < 2) {
            ipc_reply(ic->fd, "err usage: tagmon <+1|-1>\n");
            return;
        }
        tagmon_dir(atoi(argv[1]));
        ipc_reply(ic->fd, "ok\n");
        return;
    }
    if (strcmp(cmd, "quit") == 0) {
        running = 0;
        ipc_reply(ic->fd, "ok\n");
        return;
    }

    ipc_reply(ic->fd, "err unknown command\n");
}

/* ---------- Main Setup & Event Loop ---------- */

void setup(void) {
    /* Become subreaper to own orphan grandchildren (e.g. dwm-clip when dwm-core restarts). */
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0)
        as_log("dwm-modern", "warning: PR_SET_CHILD_SUBREAPER failed: %s", strerror(errno));

    if (pipe(sigpipe) != 0)
        as_die("dwm-modern", "pipe() failed: %s", strerror(errno));
    as_set_cloexec(sigpipe[0]);
    as_set_cloexec(sigpipe[1]);
    as_set_nonblock(sigpipe[0]);
    as_set_nonblock(sigpipe[1]);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sighandler;
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    while (waitpid(-1, NULL, WNOHANG) > 0);

    /* Init runtime defaults & button bindings */
    tagcount = default_tagcount;
    opt_borderpx = default_borderpx;
    opt_gappx = default_gappx;
    opt_pin_above_fs = default_pin_above_fs;
    opt_master_right = default_master_right;

    active_nbtns = (int) MIN(LENGTH(default_buttons), (size_t) MAX_BTN_BINDS);
    memcpy(active_btns, default_buttons, (size_t) active_nbtns * sizeof(BtnBind));

    for (int i = 0; i < MAX_IPC_CLIENTS; i++)
        ipc_clients[i].fd = -1;

    /* Init screen */
    screen = DefaultScreen(dpy);
    sw = DisplayWidth(dpy, screen);
    sh = DisplayHeight(dpy, screen);
    root = RootWindow(dpy, screen);
    updategeom();

    /* Init atoms */
    atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    atom_state = XInternAtom(dpy, AS_ATOM_STATE, False);
    wmatom[WMProtocols] = XInternAtom(dpy, "WM_PROTOCOLS", False);
    wmatom[WMDelete] = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    wmatom[WMState] = XInternAtom(dpy, "WM_STATE", False);
    wmatom[WMTakeFocus] = XInternAtom(dpy, "WM_TAKE_FOCUS", False);
    wmatom[WMChangeState] = XInternAtom(dpy, "WM_CHANGE_STATE", False);

    netatom[NetSupported] = XInternAtom(dpy, "_NET_SUPPORTED", False);
    netatom[NetWMName] = XInternAtom(dpy, "_NET_WM_NAME", False);
    netatom[NetWMState] = XInternAtom(dpy, "_NET_WM_STATE", False);
    netatom[NetWMCheck] = XInternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", False);
    netatom[NetWMFullscreen] = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
    netatom[NetWMStateAbove] = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    netatom[NetActiveWindow] = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    netatom[NetWMWindowType] = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    netatom[NetWMWindowTypeDialog] = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DIALOG", False);
    netatom[NetWMWindowTypeDock] = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
    netatom[NetClientList] = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
    netatom[NetNumberOfDesktops] = XInternAtom(dpy, "_NET_NUMBER_OF_DESKTOPS", False);
    netatom[NetCurrentDesktop] = XInternAtom(dpy, "_NET_CURRENT_DESKTOP", False);
    netatom[NetWorkarea] = XInternAtom(dpy, "_NET_WORKAREA", False);
    netatom[NetWMDesktop] = XInternAtom(dpy, "_NET_WM_DESKTOP", False);
    netatom[NetWMStrut] = XInternAtom(dpy, "_NET_WM_STRUT", False);
    netatom[NetWMStrutPartial] = XInternAtom(dpy, "_NET_WM_STRUT_PARTIAL", False);
    netatom[NetWMPid] = XInternAtom(dpy, "_NET_WM_PID", False);

    /* Init cursors & border colors */
    cursor[CurNormal] = XCreateFontCursor(dpy, XC_left_ptr);
    cursor[CurResize] = XCreateFontCursor(dpy, XC_sizing);
    cursor[CurMove] = XCreateFontCursor(dpy, XC_fleur);
    col_border_norm = parse_color(default_border_norm, BlackPixel(dpy, screen));
    col_border_sel = parse_color(default_border_sel, WhitePixel(dpy, screen));

    /* Supporting window for EWMH */
    wmcheckwin = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
    XChangeProperty(dpy, wmcheckwin, netatom[NetWMCheck], XA_WINDOW, 32,
                    PropModeReplace, (unsigned char*) &wmcheckwin, 1);
    XChangeProperty(dpy, wmcheckwin, netatom[NetWMName], atom_utf8, 8,
                    PropModeReplace, (unsigned char*) "dwm-modern", 10);
    XChangeProperty(dpy, root, netatom[NetWMCheck], XA_WINDOW, 32,
                    PropModeReplace, (unsigned char*) &wmcheckwin, 1);
    XChangeProperty(dpy, root, netatom[NetSupported], XA_ATOM, 32,
                    PropModeReplace, (unsigned char*) netatom, NetLast);
    XDeleteProperty(dpy, root, netatom[NetClientList]);

    /* Select root events (zero XGrabKey!) */
    XSetWindowAttributes wa;
    wa.cursor = cursor[CurNormal];
    wa.event_mask = SubstructureRedirectMask | SubstructureNotifyMask |
                    ButtonPressMask | PointerMotionMask | EnterWindowMask |
                    LeaveWindowMask | StructureNotifyMask | PropertyChangeMask;
    XChangeWindowAttributes(dpy, root, CWEventMask | CWCursor, &wa);
    XSelectInput(dpy, root, wa.event_mask);

    update_workareas();
    update_ewmh_desktops();
    focus(NULL);

    /* Contract: bind() + listen() dwm.sock BEFORE fork() dwm-core */
    listen_fd = as_ipc_listen(AS_SOCK_DWM, dwm_sock_path, sizeof(dwm_sock_path));
    if (listen_fd < 0)
        as_die("dwm-modern", "failed to listen on %s: %s", AS_SOCK_DWM, strerror(errno));
}

void run(void) {
    int xfd = ConnectionNumber(dpy);
    XSync(dpy, False);
    broadcast_state();

    spawn_core();

    while (running) {
        /* Always drain Xlib user-space queue before poll() */
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (handler[ev.type])
                handler[ev.type](&ev);
        }
        if (state_dirty)
            broadcast_state();
        XFlush(dpy);

        struct pollfd pfds[3 + MAX_IPC_CLIENTS];
        int client_map[MAX_IPC_CLIENTS];
        nfds_t nfds = 0;

        pfds[nfds].fd = xfd;
        pfds[nfds].events = POLLIN;
        nfds++;

        pfds[nfds].fd = listen_fd;
        pfds[nfds].events = POLLIN;
        nfds++;

        pfds[nfds].fd = sigpipe[0];
        pfds[nfds].events = POLLIN;
        nfds++;

        int nclients = 0;
        for (int i = 0; i < MAX_IPC_CLIENTS; i++) {
            if (ipc_clients[i].fd >= 0) {
                pfds[nfds].fd = ipc_clients[i].fd;
                pfds[nfds].events = POLLIN;
                client_map[nclients++] = i;
                nfds++;
            }
        }

        int timeout_ms = 500;
        if (supervisor_enabled && core_pid > 0) {
            uint64_t now = as_now_ms();
            uint64_t elapsed = now - last_watchdog_ms;
            timeout_ms = (elapsed >= AS_WATCHDOG_INTERVAL_MS)
                             ? 0
                             : (int) (AS_WATCHDOG_INTERVAL_MS - elapsed);
        }

        int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0 && errno != EINTR) {
            as_log("dwm-modern", "poll error: %s", strerror(errno));
            break;
        }

        if (pr > 0) {
            if (pfds[1].revents & POLLIN)
                ipc_accept();

            if (pfds[2].revents & POLLIN) {
                char drain[64];
                while (read(sigpipe[0], drain, sizeof(drain)) > 0);
                reap_children();
            }

            for (int k = 0; k < nclients; k++) {
                if (pfds[3 + k].revents & (POLLIN | POLLHUP | POLLERR))
                    ipc_read_client(&ipc_clients[client_map[k]]);
            }
            if (state_dirty)
                broadcast_state();
            XFlush(dpy);
        }

        supervisor_watchdog_tick(as_now_ms());
    }
}

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            puts("dwm-modern-" VERSION);
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--no-supervisor") == 0) {
            supervisor_enabled = 0;
        } else {
            fprintf(stderr, "usage: dwm-modern [-v] [--no-supervisor]\n");
            return EXIT_FAILURE;
        }
    }

    const char* env_nosup = getenv("DWM_MODERN_NO_SUPERVISOR");
    if (env_nosup && strcmp(env_nosup, "1") == 0)
        supervisor_enabled = 0;

    if (!setlocale(LC_CTYPE, "") || !XSupportsLocale())
        as_log("dwm-modern", "warning: no locale support");
    if (!(dpy = XOpenDisplay(NULL)))
        as_die("dwm-modern", "cannot open display");

    checkotherwm();
    setup();
    scan();
    run();
    cleanup();
    XCloseDisplay(dpy);
    return exit_code;
}
