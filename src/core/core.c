/* dwm-modern Layer 1 headless session hub (dwm-core).
 * Single-threaded poll() loop, zero GUI dependencies:
 * - 2s heartbeat to dwm.sock & atomic config/button sync
 * - Centralized config/theme hot-reload (~/.config/dwm-modern/)
 * - Global XGrabKey router with lock_enter/lock_exit coordination
 * - PR_SET_PDEATHSIG child supervision (dwm-shell) & logical attach (dwm-clip)
 */
#include "common/cfg.h"
#include "common/ipc.h"
#include "common/util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/sync.h>
#include <X11/keysym.h>
#include <dbus/dbus.h>

#define MAX_CORE_CLIENTS 64
#define MAX_KEY_BINDS 128
#define MAX_ATTACHED_SVCS 16
#define SVC_MAX_FAILS 5
#define SVC_FAIL_WIN_MS 10000

typedef enum {
    AttStopped = 0,
    AttDelayed,
    AttRunning,
    AttStopping,
    AttExited
} AttState;

typedef struct {
    char name[48];
    char cmd[256];
    char stop_cmd[256];
    int delay_ms;
    pid_t pid;
    pid_t pgid;
    AttState state;
    int last_exit_code;
    uint64_t due_ms;
    int sigterm_sent;
    int restart_pending;
} AttachedSvc;

typedef struct {
    pid_t pid;
    pid_t pgid;
    uint64_t due_ms;
    int sigterm_sent;
} StoppingProc;

typedef struct {
    unsigned int mod;
    KeySym keysym;
    KeyCode keycode;
    char action[256];
} KeyBind;

typedef struct {
    int fd;
    as_ipc_linebuf lb;
    int subscribed;
} CoreClient;

typedef struct {
    const char* name;
    pid_t pid;
    int use_pdeathsig;
    int disabled;
    uint64_t fail_times[SVC_MAX_FAILS];
    int fail_count;
} ManagedSvc;

static Display* dpy = NULL;
static Window root = None;
static unsigned int numlockmask = 0;

/* XSync IDLETIME alarm state */
static int sync_ok = 0;
static int sync_ev_base = 0;
static int sync_err_base = 0;
static XSyncCounter idle_counter = None;
static XSyncAlarm idle_alarm = None;

/* systemd-logind delay inhibit lock state */
static DBusConnection* sys_dbus = NULL;
static int inhibit_fd = -1;
static int sleep_lock_pending = 0;
static uint64_t sleep_lock_deadline_ms = 0;

static void idle_init(void);
static void idle_configure(int idle_sec);
static void logind_init(void);
static void logind_close(void);
static void logind_inhibit(void);
static void logind_release(void);
static void logind_dispatch(void);
static int dispatch_action(const char* target, const char* args);

static volatile sig_atomic_t running = 1;
static volatile sig_atomic_t reload_pending = 0;
static int sigpipe[2] = {-1, -1};

static int listen_fd = -1;
static char core_sock_path[256];
static CoreClient clients[MAX_CORE_CLIENTS];

static int dwm_fd = -1;
static uint64_t last_ping_sent_ms = 0;

static as_cfg cfg;
static KeyBind keybinds[MAX_KEY_BINDS];
static int nkeybinds = 0;

static int screen_locked = 0;
static int services_enabled = 1;

static ManagedSvc svc_shell = {"dwm-shell", -1, 1, 0, {0}, 0};
static ManagedSvc svc_clip = {"dwm-clip", -1, 0, 0, {0}, 0};
static ManagedSvc svc_fcitx = {"fcitx5", -1, 1, 1, {0}, 0};

static AttachedSvc attached[MAX_ATTACHED_SVCS];
static int nattached = 0;
static StoppingProc stopping_procs[MAX_ATTACHED_SVCS];
static int nstopping = 0;

/* ---------- Signal handling ---------- */

static void
sighandler(int sig) {
    if (sig == SIGTERM || sig == SIGINT)
        running = 0;
    else if (sig == SIGHUP)
        reload_pending = 1;
    if (sigpipe[1] >= 0) {
        char b = (char) sig;
        ssize_t r = write(sigpipe[1], &b, 1);
        (void) r;
    }
}

/* ---------- dwm.sock client ---------- */

static void
dwm_disconnect(void) {
    if (dwm_fd >= 0) {
        close(dwm_fd);
        dwm_fd = -1;
    }
}

static int
dwm_ensure_connected(void) {
    if (dwm_fd >= 0)
        return 0;
    dwm_fd = as_ipc_connect(AS_SOCK_DWM, 0);
    return (dwm_fd >= 0) ? 0 : -1;
}

static void
dwm_drain_replies(void) {
    if (dwm_fd < 0)
        return;
    char sink[512];
    for (;;) {
        ssize_t r = recv(dwm_fd, sink, sizeof(sink), MSG_DONTWAIT);
        if (r > 0)
            continue;
        if (r == 0) {
            dwm_disconnect();
            return;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            return;
        dwm_disconnect();
        return;
    }
}

/* Non-blocking fire-and-forget dispatch for hot-path keybindings (zero round-trip stall). */
static int
dwm_send_cmd_async(const char* cmd) {
    if (dwm_ensure_connected() != 0)
        return -1;
    dwm_drain_replies();
    if (dwm_fd < 0 && dwm_ensure_connected() != 0)
        return -1;

    char line[AS_IPC_LINE_MAX];
    int n = snprintf(line, sizeof(line), "%s\n", cmd);
    if (n <= 0 || (size_t) n >= sizeof(line))
        return -1;

    if (as_write_all(dwm_fd, line, (size_t) n) != 0) {
        dwm_disconnect();
        return -1;
    }
    return 0;
}

static int
dwm_send_cmd(const char* cmd) {
    if (dwm_ensure_connected() != 0)
        return -1;
    dwm_drain_replies();
    if (dwm_fd < 0 && dwm_ensure_connected() != 0)
        return -1;

    char line[AS_IPC_LINE_MAX];
    int n = snprintf(line, sizeof(line), "%s\n", cmd);
    if (n <= 0 || (size_t) n >= sizeof(line))
        return -1;

    if (as_write_all(dwm_fd, line, (size_t) n) != 0) {
        dwm_disconnect();
        return -1;
    }

    /* Read single-line reply with short timeout so dwm-core never stalls. */
    struct pollfd pfd = {.fd = dwm_fd, .events = POLLIN};
    char resp[256];
    size_t rlen = 0;
    while (rlen + 1 < sizeof(resp)) {
        int pr = poll(&pfd, 1, 500);
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR)
                continue;
            dwm_disconnect();
            return -1;
        }
        ssize_t r = read(dwm_fd, resp + rlen, sizeof(resp) - 1 - rlen);
        if (r <= 0) {
            dwm_disconnect();
            return -1;
        }
        rlen += (size_t) r;
        resp[rlen] = '\0';
        if (strchr(resp, '\n'))
            break;
    }
    return strncmp(resp, "ok", 2) == 0 ? 0 : -1;
}

/* ---------- Broadcast to subscribers ---------- */

static void
broadcast_event(const char* msg) {
    size_t len = strlen(msg);
    for (int i = 0; i < MAX_CORE_CLIENTS; i++) {
        if (clients[i].fd >= 0 && clients[i].subscribed) {
            if (as_write_all_timeout(clients[i].fd, msg, len, 200) != 0) {
                close(clients[i].fd);
                clients[i].fd = -1;
                clients[i].subscribed = 0;
            }
        }
    }
}

/* ---------- Alt+Tab non-empty tag switcher ---------- */

typedef struct {
    int active;
    int shown;
    int target_pos;
    int empty_idx;
    int order[AS_MAX_TAGS + 1];
    int norder;
    uint64_t deadline_ms;
} SwitcherState;

static SwitcherState sw;

static const char*
json_find_int(const char* p, const char* key, long* out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char* k = strstr(p, pat);
    if (!k)
        return NULL;
    k += strlen(pat);
    *out = strtol(k, NULL, 10);
    return k;
}

static int
parse_focused_state(int* out_tagcount, unsigned int* out_mask, int* out_occ) {
    Atom state_atom = XInternAtom(dpy, AS_ATOM_STATE, False);
    Atom da;
    int di;
    unsigned long nitems = 0, dl = 0;
    unsigned char* prop = NULL;
    if (XGetWindowProperty(dpy, root, state_atom, 0, 65536, False, AnyPropertyType,
                           &da, &di, &nitems, &dl, &prop) != Success ||
        !prop)
        return -1;

    const char* json = (const char*) prop;
    long v = 0;
    if (!json_find_int(json, "tagcount", &v) || v < 1 || v > AS_MAX_TAGS) {
        XFree(prop);
        return -1;
    }
    int tagcount = (int) v;

    const char* mons = strstr(json, "\"monitors\":[");
    const char* focused = NULL;
    if (mons) {
        const char* p = mons + strlen("\"monitors\":[");
        while (*p) {
            const char* ob = strchr(p, '{');
            if (!ob) break;
            int depth = 0;
            const char* q = ob;
            for (; *q; q++) {
                if (*q == '{') depth++;
                else if (*q == '}') {
                    depth--;
                    if (depth == 0) {
                        q++;
                        break;
                    }
                }
            }
            if (depth != 0) break;
            const char* fp = strstr(ob, "\"focused\":1");
            if (fp && fp < q) {
                focused = ob;
                break;
            }
            p = q;
        }
    }
    if (!focused) {
        XFree(prop);
        return -1;
    }

    long mask = 1;
    json_find_int(focused, "active_tag_mask", &mask);
    memset(out_occ, 0, sizeof(int) * AS_MAX_TAGS);
    const char* tp = strstr(focused, "\"tags\":[");
    if (tp) {
        const char* p = tp;
        for (int i = 0; i < tagcount; i++) {
            const char* ob = strchr(p, '{');
            if (!ob) break;
            const char* en = strchr(ob, '}');
            if (!en) break;
            long idx = i, occ = 0;
            json_find_int(ob, "index", &idx);
            json_find_int(ob, "occupied", &occ);
            if (idx >= 0 && idx < AS_MAX_TAGS)
                out_occ[idx] = (int) occ;
            p = en + 1;
        }
    }

    *out_tagcount = tagcount;
    *out_mask = (unsigned int) mask;
    XFree(prop);
    return 0;
}

static int
mod1_key_down(void) {
    XModifierKeymap* map = XGetModifierMapping(dpy);
    if (!map)
        return 0;
    char keys[32];
    XQueryKeymap(dpy, keys);
    int down = 0;
    KeyCode* row = map->modifiermap + Mod1MapIndex * map->max_keypermod;
    for (int i = 0; i < map->max_keypermod && !down; i++) {
        KeyCode kc = row[i];
        if (kc && (keys[kc / 8] & (1 << (kc % 8))))
            down = 1;
    }
    XFreeModifiermap(map);
    return down;
}

static void
switcher_ungrab(void) {
    if (!sw.active)
        return;
    sw.active = 0;
    sw.shown = 0;
    if (dpy)
        XUngrabKeyboard(dpy, CurrentTime);
}

static void
switcher_cancel(void) {
    if (!sw.active)
        return;
    if (sw.shown)
        broadcast_event("event switcher close\n");
    switcher_ungrab();
}

static void
switcher_commit(void) {
    if (!sw.active)
        return;
    int target = sw.order[sw.target_pos];
    int was_shown = sw.shown;
    switcher_ungrab();
    if (was_shown)
        broadcast_event("event switcher close\n");
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "view %d", target);
    dwm_send_cmd_async(cmd);
}

static void
switcher_send_show(void) {
    char csv[256];
    size_t off = 0;
    csv[0] = '\0';
    for (int i = 0; i < sw.norder; i++) {
        int n = snprintf(csv + off, sizeof(csv) - off, "%s%d", i ? "," : "", sw.order[i]);
        if (n < 0 || (size_t) n >= sizeof(csv) - off)
            break;
        off += (size_t) n;
    }
    char empty[16];
    if (sw.empty_idx >= 0)
        snprintf(empty, sizeof(empty), "%d", sw.empty_idx);
    else
        snprintf(empty, sizeof(empty), "-");
    char msg[512];
    snprintf(msg, sizeof(msg), "event switcher show %d %s %s\n",
             sw.order[sw.target_pos], empty, csv);
    broadcast_event(msg);
    sw.shown = 1;
}

static void
switcher_navigate(int delta) {
    if (!sw.active || sw.norder <= 0)
        return;
    sw.target_pos = (sw.target_pos + delta + sw.norder) % sw.norder;
    if (sw.shown) {
        char msg[64];
        snprintf(msg, sizeof(msg), "event switcher target %d\n", sw.order[sw.target_pos]);
        broadcast_event(msg);
    } else {
        switcher_send_show();
    }
}

static void
switcher_trigger(int dir) {
    if (sw.active || screen_locked || !dpy)
        return;
    int tagcount = 0;
    unsigned int active = 0;
    int occ[AS_MAX_TAGS];
    if (parse_focused_state(&tagcount, &active, occ) != 0)
        return;
    if (tagcount <= 1)
        return;

    int cur = 0;
    for (int i = 0; i < tagcount; i++) {
        if (active & (1U << i)) {
            cur = i;
            break;
        }
    }

    int other_occ = 0;
    for (int i = 0; i < tagcount; i++) {
        if (occ[i] && i != cur)
            other_occ++;
    }

    int empty = -1;
    for (int step = 1; step < tagcount; step++) {
        int idx = (cur + step) % tagcount;
        if (!occ[idx]) {
            empty = idx;
            break;
        }
    }

    int order[AS_MAX_TAGS + 1];
    int n = 0;
    for (int i = 0; i < tagcount; i++) {
        if (occ[i])
            order[n++] = i;
    }
    if (empty >= 0)
        order[n++] = empty;

    int target = -1;
    if (other_occ == 0) {
        target = empty;
    } else if (dir < 0) {
        for (int step = 1; step <= tagcount; step++) {
            int idx = ((cur - step) % tagcount + tagcount) % tagcount;
            if (occ[idx]) {
                target = idx;
                break;
            }
        }
    } else {
        for (int step = 1; step <= tagcount; step++) {
            int idx = (cur + step) % tagcount;
            if (occ[idx]) {
                target = idx;
                break;
            }
        }
    }
    if (target < 0 || n <= 0)
        return;

    int pos = 0;
    for (int i = 0; i < n; i++) {
        if (order[i] == target) {
            pos = i;
            break;
        }
    }

    int grabbed = 0;
    for (int i = 0; i < 5; i++) {
        if (XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime) ==
            GrabSuccess) {
            grabbed = 1;
            break;
        }
        usleep(5000);
    }
    if (!grabbed) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "view %d", target);
        dwm_send_cmd_async(cmd);
        return;
    }

    sw.active = 1;
    sw.shown = 0;
    sw.empty_idx = empty;
    sw.norder = n;
    memcpy(sw.order, order, sizeof(int) * (size_t) n);
    sw.target_pos = pos;
    sw.deadline_ms = as_now_ms() + 200;
    XFlush(dpy);
}

static void
switcher_tick(uint64_t now) {
    if (!sw.active || sw.shown)
        return;
    if (now >= sw.deadline_ms) {
        if (!mod1_key_down()) {
            switcher_commit();
            return;
        }
        switcher_send_show();
    }
}

static int
switcher_handle_xevent(XEvent* ev) {
    if (!sw.active)
        return 0;
    if (ev->type == KeyPress) {
        KeySym sym = XkbKeycodeToKeysym(dpy, (KeyCode) ev->xkey.keycode, 0, 0);
        unsigned int st = ev->xkey.state;
        int backward = (sym == XK_ISO_Left_Tab) ||
                       (sym == XK_Tab && (st & ShiftMask));
        if (sym == XK_Escape) {
            switcher_cancel();
        } else if (sym == XK_Tab || sym == XK_ISO_Left_Tab) {
            switcher_navigate(backward ? -1 : 1);
        } else if (sym == XK_Right || sym == XK_Down) {
            switcher_navigate(1);
        } else if (sym == XK_Left || sym == XK_Up) {
            switcher_navigate(-1);
        }
        return 1;
    }
    if (ev->type == KeyRelease) {
        if (!mod1_key_down())
            switcher_commit();
        return 1;
    }
    return 0;
}

/* ---------- Process spawning & supervision ---------- */

static pid_t
spawn_exec(const char* const argv[], int set_pdeathsig, int new_session) {
    pid_t ppid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        as_log("dwm-core", "fork(%s) failed: %s", argv[0], strerror(errno));
        return -1;
    }
    if (pid == 0) {
        /* Contract: set PR_SET_PDEATHSIG immediately after fork(), before execve() */
        if (set_pdeathsig) {
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != ppid)
                _exit(0);
        }
        if (new_session) {
            setsid();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                if (dn > 2)
                    close(dn);
            }
        }
        if (dpy)
            close(ConnectionNumber(dpy));
        if (listen_fd >= 0)
            close(listen_fd);
        if (dwm_fd >= 0)
            close(dwm_fd);
        if (sigpipe[0] >= 0) close(sigpipe[0]);
        if (sigpipe[1] >= 0) close(sigpipe[1]);

        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_DFL;
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
        sigaction(SIGPIPE, &sa, NULL);

        execvp(argv[0], (char* const*) argv);
        fprintf(stderr, "[dwm-core] exec '%s' failed: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    return pid;
}

static void
spawn_shell_cmd(const char* cmd) {
    const char* argv[] = {"/bin/sh", "-c", cmd, NULL};
    spawn_exec(argv, 0, 1);
}

static int
clip_is_running_externally(void) {
    int fd = as_ipc_connect(AS_SOCK_CLIP, 0);
    if (fd >= 0) {
        close(fd);
        return 1;
    }
    return 0;
}

static int
bin_in_path(const char* name) {
    const char* path = getenv("PATH");
    if (!path || !name || !name[0])
        return 0;
    const char* p = path;
    while (*p) {
        const char* sep = strchr(p, ':');
        size_t dlen = sep ? (size_t) (sep - p) : strlen(p);
        if (dlen > 0 && dlen + strlen(name) + 2 < 512) {
            char full[512];
            memcpy(full, p, dlen);
            full[dlen] = '/';
            strcpy(full + dlen + 1, name);
            if (access(full, X_OK) == 0)
                return 1;
        }
        if (!sep)
            break;
        p = sep + 1;
    }
    return 0;
}

static void
init_builtin_ime(void) {
    if (as_cfg_get_bool(&cfg, "ime.builtin", 1) && bin_in_path("fcitx5")) {
        setenv("GTK_IM_MODULE", "fcitx", 1);
        setenv("QT_IM_MODULE", "fcitx", 1);
        setenv("XMODIFIERS", "@im=fcitx", 1);
        svc_fcitx.disabled = 0;
    } else {
        svc_fcitx.disabled = 1;
    }
}

static void
svc_start(ManagedSvc* svc) {
    if (!services_enabled || svc->disabled || svc->pid > 0)
        return;
    if (svc == &svc_clip && clip_is_running_externally()) {
        as_log("dwm-core", "attached to existing dwm-clip daemon via clip.sock");
        return;
    }

    const char* argv_shell[] = {"dwm-shell", NULL};
    const char* argv_clip[] = {"dwm-clip", "daemon", NULL};
    const char* argv_fcitx[] = {"fcitx5", "--disable=classicui,wayland,waylandim,clipboard", NULL};
    const char* const* argv = (svc == &svc_shell)  ? argv_shell
                              : (svc == &svc_clip) ? argv_clip
                                                   : argv_fcitx;

    pid_t pid = spawn_exec(argv, svc->use_pdeathsig, 0);
    if (pid > 0) {
        svc->pid = pid;
        as_log("dwm-core", "started %s (pid=%ld)", svc->name, (long) pid);
    }
}

static void
svc_stop_proc(ManagedSvc* svc, int disable) {
    if (disable)
        svc->disabled = 1;
    if (svc->pid <= 0)
        return;
    kill(svc->pid, SIGTERM);
    uint64_t deadline = as_now_ms() + 500;
    while (as_now_ms() < deadline) {
        pid_t r = waitpid(svc->pid, NULL, WNOHANG);
        if (r == svc->pid || r < 0) {
            svc->pid = -1;
            return;
        }
        usleep(20000);
    }
    kill(svc->pid, SIGKILL);
    waitpid(svc->pid, NULL, WNOHANG);
    svc->pid = -1;
}

static void
svc_stop_essential(ManagedSvc* svc) {
    svc_stop_proc(svc, 1);
}

static void
svc_restart(ManagedSvc* svc) {
    svc_stop_proc(svc, 0);
    svc->disabled = 0;
    svc->fail_count = 0;
    svc_start(svc);
}

static void
svc_on_exit(ManagedSvc* svc, int status) {
    svc->pid = -1;
    if (!running || !services_enabled)
        return;

    if (WIFEXITED(status) && WEXITSTATUS(status) == 127) {
        as_log("dwm-core", "%s binary not found; disabling auto-restart until manual svc restart", svc->name);
        svc->disabled = 1;
        return;
    }

    uint64_t now = as_now_ms();
    int kept = 0;
    for (int i = 0; i < svc->fail_count; i++) {
        if (now - svc->fail_times[i] <= SVC_FAIL_WIN_MS)
            svc->fail_times[kept++] = svc->fail_times[i];
    }
    svc->fail_count = kept;
    if (svc->fail_count < SVC_MAX_FAILS)
        svc->fail_times[svc->fail_count++] = now;

    if (svc->fail_count >= SVC_MAX_FAILS) {
        as_log("dwm-core", "%s crashed %d times in %ds; pausing auto-restart",
               svc->name, SVC_MAX_FAILS, SVC_FAIL_WIN_MS / 1000);
        svc->disabled = 1;
        return;
    }
    svc_start(svc);
}

static int
attached_spawn(AttachedSvc* a) {
    if (!a->cmd[0] || a->pid > 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0) {
        as_log("dwm-core", "fork(attached:%s) failed: %s", a->name, strerror(errno));
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0);
        if (dpy)
            close(ConnectionNumber(dpy));
        if (listen_fd >= 0)
            close(listen_fd);
        if (dwm_fd >= 0)
            close(dwm_fd);
        if (inhibit_fd >= 0)
            close(inhibit_fd);
        for (int i = 0; i < MAX_CORE_CLIENTS; i++) {
            if (clients[i].fd >= 0)
                close(clients[i].fd);
        }
        if (sigpipe[0] >= 0) close(sigpipe[0]);
        if (sigpipe[1] >= 0) close(sigpipe[1]);

        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_DFL;
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
        sigaction(SIGPIPE, &sa, NULL);

        execl("/bin/sh", "sh", "-c", a->cmd, (char*) NULL);
        _exit(127);
    }
    setpgid(pid, pid);
    a->pid = pid;
    a->pgid = pid;
    a->state = AttRunning;
    a->sigterm_sent = 0;
    a->last_exit_code = 0;
    as_log("dwm-core", "started attached:%s (pid=%ld pgid=%ld)", a->name, (long) pid, (long) pid);
    return 0;
}

static void
attached_stop(AttachedSvc* a, uint64_t now) {
    if (a->state == AttDelayed) {
        a->state = AttStopped;
        return;
    }
    if (a->state != AttRunning || a->pid <= 0)
        return;
    if (a->stop_cmd[0]) {
        spawn_shell_cmd(a->stop_cmd);
        a->state = AttStopping;
        a->sigterm_sent = 0;
        a->due_ms = now + 2000;
    } else {
        if (a->pgid > 0)
            kill(-a->pgid, SIGTERM);
        a->state = AttStopping;
        a->sigterm_sent = 1;
        a->due_ms = now + 2000;
    }
}

static void
attached_on_exit(AttachedSvc* a, int status) {
    a->last_exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                                          : (WIFSIGNALED(status) ? -WTERMSIG(status) : -1);
    a->pid = -1;
    a->pgid = -1;
    if (a->state == AttStopping) {
        a->state = AttStopped;
        if (a->restart_pending && running) {
            a->restart_pending = 0;
            attached_spawn(a);
        }
        return;
    }
    a->restart_pending = 0;
    /* Attached services never auto-restart; notify dwm-shell instead. */
    a->state = AttExited;
    if (running) {
        as_log("dwm-core", "attached:%s exited unexpectedly (code=%d)", a->name, a->last_exit_code);
        char msg[128];
        snprintf(msg, sizeof(msg), "event svc_exit %s %d\n", a->name, a->last_exit_code);
        broadcast_event(msg);
    }
}

static void
stopping_add(pid_t pid, pid_t pgid, uint64_t due_ms, int sigterm_sent) {
    if (pid <= 0 || nstopping >= MAX_ATTACHED_SVCS)
        return;
    stopping_procs[nstopping++] = (StoppingProc){pid, pgid, due_ms, sigterm_sent};
}

static void
attached_tick(uint64_t now) {
    for (int i = 0; i < nattached; i++) {
        AttachedSvc* a = &attached[i];
        if (a->state == AttDelayed && now >= a->due_ms) {
            attached_spawn(a);
        } else if (a->state == AttStopping && now >= a->due_ms) {
            if (!a->sigterm_sent) {
                if (a->pgid > 0)
                    kill(-a->pgid, SIGTERM);
                a->sigterm_sent = 1;
                a->due_ms = now + 2000;
            } else {
                if (a->pgid > 0)
                    kill(-a->pgid, SIGKILL);
                if (a->pid > 0)
                    waitpid(a->pid, NULL, WNOHANG);
                a->pid = -1;
                a->pgid = -1;
                a->state = AttStopped;
                if (a->restart_pending && running) {
                    a->restart_pending = 0;
                    attached_spawn(a);
                }
            }
        }
    }
    for (int i = 0; i < nstopping;) {
        StoppingProc* sp = &stopping_procs[i];
        if (now >= sp->due_ms) {
            if (!sp->sigterm_sent) {
                if (sp->pgid > 0)
                    kill(-sp->pgid, SIGTERM);
                sp->sigterm_sent = 1;
                sp->due_ms = now + 2000;
            } else {
                if (sp->pgid > 0)
                    kill(-sp->pgid, SIGKILL);
                waitpid(sp->pid, NULL, WNOHANG);
                stopping_procs[i] = stopping_procs[--nstopping];
                continue;
            }
        }
        i++;
    }
}

static void
attached_stop_all(void) {
    int any = 0;
    int ran_stop_cmd = 0;
    for (int i = 0; i < nattached; i++) {
        AttachedSvc* a = &attached[i];
        if (a->state == AttRunning && a->stop_cmd[0]) {
            spawn_shell_cmd(a->stop_cmd);
            ran_stop_cmd = 1;
        }
    }
    if (ran_stop_cmd) {
        uint64_t grace = as_now_ms() + 200;
        while (as_now_ms() < grace) {
            int alive = 0;
            for (int i = 0; i < nattached; i++) {
                AttachedSvc* a = &attached[i];
                if (a->pid > 0) {
                    if (waitpid(a->pid, NULL, WNOHANG) == a->pid) {
                        a->pid = -1;
                        a->pgid = -1;
                        a->state = AttStopped;
                    } else {
                        alive = 1;
                    }
                }
            }
            if (!alive)
                break;
            usleep(20000);
        }
    }
    for (int i = 0; i < nattached; i++) {
        AttachedSvc* a = &attached[i];
        if ((a->state == AttRunning || a->state == AttStopping) && a->pgid > 0) {
            kill(-a->pgid, SIGTERM);
            any = 1;
        }
    }
    for (int i = 0; i < nstopping; i++) {
        if (stopping_procs[i].pgid > 0) {
            kill(-stopping_procs[i].pgid, SIGTERM);
            any = 1;
        }
    }
    if (!any)
        return;

    uint64_t deadline = as_now_ms() + 1500;
    while (as_now_ms() < deadline) {
        int alive = 0;
        for (int i = 0; i < nattached; i++) {
            AttachedSvc* a = &attached[i];
            if (a->pid > 0) {
                int st = 0;
                pid_t r = waitpid(a->pid, &st, WNOHANG);
                if (r == a->pid || r < 0) {
                    a->pid = -1;
                    a->pgid = -1;
                    a->state = AttStopped;
                } else {
                    alive = 1;
                }
            }
        }
        for (int i = 0; i < nstopping;) {
            pid_t r = waitpid(stopping_procs[i].pid, NULL, WNOHANG);
            if (r == stopping_procs[i].pid || r < 0) {
                stopping_procs[i] = stopping_procs[--nstopping];
                continue;
            }
            alive = 1;
            i++;
        }
        if (!alive)
            return;
        usleep(20000);
    }
    for (int i = 0; i < nattached; i++) {
        AttachedSvc* a = &attached[i];
        if (a->pid > 0) {
            if (a->pgid > 0)
                kill(-a->pgid, SIGKILL);
            waitpid(a->pid, NULL, WNOHANG);
            a->pid = -1;
            a->pgid = -1;
            a->state = AttStopped;
        }
    }
    for (int i = 0; i < nstopping; i++) {
        if (stopping_procs[i].pgid > 0)
            kill(-stopping_procs[i].pgid, SIGKILL);
        waitpid(stopping_procs[i].pid, NULL, WNOHANG);
    }
    nstopping = 0;
}

static AttachedSvc*
find_attached(const char* name) {
    for (int i = 0; i < nattached; i++) {
        if (strcmp(attached[i].name, name) == 0)
            return &attached[i];
    }
    return NULL;
}

static void
load_attached_cfg(int initial) {
    int count = as_cfg_get_int(&cfg, "svc.attached.count", 0);
    if (count < 0) count = 0;
    if (count > MAX_ATTACHED_SVCS) count = MAX_ATTACHED_SVCS;

    AttachedSvc next[MAX_ATTACHED_SVCS];
    memset(next, 0, sizeof(next));
    uint64_t now = as_now_ms();

    for (int i = 0; i < count; i++) {
        char k[64], defname[32];
        snprintf(defname, sizeof(defname), "svc%d", i);
        snprintf(k, sizeof(k), "svc.attached.%d.name", i);
        snprintf(next[i].name, sizeof(next[i].name), "%s", as_cfg_get(&cfg, k, defname));
        snprintf(k, sizeof(k), "svc.attached.%d.cmd", i);
        snprintf(next[i].cmd, sizeof(next[i].cmd), "%s", as_cfg_get(&cfg, k, ""));
        snprintf(k, sizeof(k), "svc.attached.%d.stop_cmd", i);
        snprintf(next[i].stop_cmd, sizeof(next[i].stop_cmd), "%s", as_cfg_get(&cfg, k, ""));
        snprintf(k, sizeof(k), "svc.attached.%d.delay_ms", i);
        int delay = as_cfg_get_int(&cfg, k, 0);
        if (delay < 0) delay = 0;
        if (delay > 60000) delay = 60000;
        next[i].delay_ms = delay;
        next[i].pid = -1;
        next[i].pgid = -1;
        next[i].state = AttStopped;
    }

    if (!initial) {
        for (int i = 0; i < nattached; i++) {
            AttachedSvc* old = &attached[i];
            int matched = 0;
            for (int j = 0; j < count; j++) {
                if (strcmp(old->name, next[j].name) == 0 &&
                    strcmp(old->cmd, next[j].cmd) == 0) {
                    next[j].pid = old->pid;
                    next[j].pgid = old->pgid;
                    next[j].state = old->state;
                    next[j].last_exit_code = old->last_exit_code;
                    next[j].due_ms = old->due_ms;
                    next[j].sigterm_sent = old->sigterm_sent;
                    next[j].restart_pending = old->restart_pending;
                    matched = 1;
                    break;
                }
            }
            if (!matched && old->pid > 0) {
                attached_stop(old, now);
                if (old->state == AttStopping && old->pid > 0)
                    stopping_add(old->pid, old->pgid, old->due_ms, old->sigterm_sent);
            }
        }
    }

    memcpy(attached, next, sizeof(AttachedSvc) * (size_t) count);
    nattached = count;

    if (services_enabled) {
        for (int i = 0; i < nattached; i++) {
            AttachedSvc* a = &attached[i];
            if (a->state == AttStopped && a->cmd[0]) {
                if (a->delay_ms > 0) {
                    a->state = AttDelayed;
                    a->due_ms = now + (uint64_t) a->delay_ms;
                } else {
                    attached_spawn(a);
                }
            }
        }
    }
}

static void
reap_children(void) {
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        if (pid == svc_shell.pid) {
            svc_on_exit(&svc_shell, status);
            continue;
        }
        if (pid == svc_clip.pid) {
            svc_on_exit(&svc_clip, status);
            continue;
        }
        if (pid == svc_fcitx.pid) {
            svc_on_exit(&svc_fcitx, status);
            continue;
        }
        int handled = 0;
        for (int i = 0; i < nattached; i++) {
            if (pid == attached[i].pid) {
                attached_on_exit(&attached[i], status);
                handled = 1;
                break;
            }
        }
        if (!handled) {
            for (int i = 0; i < nstopping; i++) {
                if (pid == stopping_procs[i].pid) {
                    stopping_procs[i] = stopping_procs[--nstopping];
                    break;
                }
            }
        }
    }
}

/* ---------- Config & Theme management ---------- */

static void
load_all_config(void) {
    as_cfg_free(&cfg);
    as_cfg_init(&cfg);

    /* 1. Built-in defaults (including survival keybinds for cold-start) */
    as_cfg_set(&cfg, "theme.name", "gruvbox");
    as_cfg_set(&cfg, "wm.tags", "9");
    as_cfg_set(&cfg, "wm.border_px", "1");
    as_cfg_set(&cfg, "wm.gap_px", "0");
    as_cfg_set(&cfg, "wm.pin_above_fullscreen", "false");
    as_cfg_set(&cfg, "wm.master_side", "left");
    as_cfg_set(&cfg, "color.border.focus", "#458588");
    as_cfg_set(&cfg, "color.border.unfocused", "#504945");
    as_cfg_set(&cfg, "btn.Mod1+1", "move");
    as_cfg_set(&cfg, "btn.Mod1+2", "togglefloat");
    as_cfg_set(&cfg, "btn.Mod1+3", "resize");
    as_cfg_set(&cfg, "key.Mod1+Shift+Return", "spawn dwm-st");
    as_cfg_set(&cfg, "key.Mod1+p", "action menu apps");
    as_cfg_set(&cfg, "key.Super_L", "action menu apps");
    as_cfg_set(&cfg, "key.Mod1+Shift+c", "wm kill");
    as_cfg_set(&cfg, "key.Mod1+Shift+l", "action lock");
    as_cfg_set(&cfg, "key.Mod1+Shift+q", "wm quit");
    as_cfg_set(&cfg, "key.Mod1+Shift+r", "cfg reload");
    as_cfg_set(&cfg, "key.Mod1+j", "wm focusstack +1");
    as_cfg_set(&cfg, "key.Mod1+k", "wm focusstack -1");
    for (int t = 0; t < 9; t++) {
        char kbuf[32], vbuf[32];
        snprintf(kbuf, sizeof(kbuf), "key.Mod1+%d", t + 1);
        snprintf(vbuf, sizeof(vbuf), "wm view %d", t);
        as_cfg_set(&cfg, kbuf, vbuf);
    }

    char udir[256], uconf[320], tpath[320];
    as_user_config_dir(udir, sizeof(udir));
    snprintf(uconf, sizeof(uconf), "%s/dwm-modern.conf", udir);

    /* 2. Template dwm-modern.conf */
    if (as_find_template_file("dwm-modern.conf", tpath, sizeof(tpath)) == 0)
        as_cfg_load_file(&cfg, tpath);

    /* 3. User dwm-modern.conf (first pass to pick up theme.name) */
    as_cfg_load_file(&cfg, uconf);

    /* 4. Theme file (template then user override) */
    const char* theme = as_cfg_get(&cfg, "theme.name", "gruvbox");
    char rel[128];
    snprintf(rel, sizeof(rel), "themes/%s.theme", theme);
    if (as_find_template_file(rel, tpath, sizeof(tpath)) == 0)
        as_cfg_load_file(&cfg, tpath);
    snprintf(tpath, sizeof(tpath), "%s/themes/%s.theme", udir, theme);
    as_cfg_load_file(&cfg, tpath);

    /* 5. User dwm-modern.conf (final pass so per-token color overrides win) */
    as_cfg_load_file(&cfg, uconf);
}

static void
sync_dwm_config(void) {
    char cmd[256];

    int tags = as_cfg_get_int(&cfg, "wm.tags", 9);
    if (tags < 1) tags = 1;
    if (tags > AS_MAX_TAGS) tags = AS_MAX_TAGS;
    snprintf(cmd, sizeof(cmd), "set_tags %d", tags);
    dwm_send_cmd(cmd);

    snprintf(cmd, sizeof(cmd), "set_opt border_px %d", as_cfg_get_int(&cfg, "wm.border_px", 1));
    dwm_send_cmd(cmd);

    snprintf(cmd, sizeof(cmd), "set_opt gap_px %d", as_cfg_get_int(&cfg, "wm.gap_px", 0));
    dwm_send_cmd(cmd);

    snprintf(cmd, sizeof(cmd), "set_opt pin_above_fullscreen %d",
             as_cfg_get_bool(&cfg, "wm.pin_above_fullscreen", 0));
    dwm_send_cmd(cmd);

    const char* mside = as_cfg_get(&cfg, "wm.master_side", "left");
    snprintf(cmd, sizeof(cmd), "set_opt master_side %s",
             strcmp(mside, "right") == 0 ? "right" : "left");
    dwm_send_cmd(cmd);

    snprintf(cmd, sizeof(cmd), "set_opt border_norm %s",
             as_cfg_get(&cfg, "color.border.unfocused", "#504945"));
    dwm_send_cmd(cmd);

    snprintf(cmd, sizeof(cmd), "set_opt border_sel %s",
             as_cfg_get(&cfg, "color.border.focus", "#458588"));
    dwm_send_cmd(cmd);

    const char* ctheme = as_cfg_get(&cfg, "cursor.theme", "Adwaita");
    int csize = as_cfg_get_int(&cfg, "cursor.size", 24);
    if (csize < 12) csize = 12;
    if (csize > 64) csize = 64;
    char csize_s[16];
    snprintf(csize_s, sizeof(csize_s), "%d", csize);
    setenv("XCURSOR_THEME", ctheme, 1);
    setenv("XCURSOR_SIZE", csize_s, 1);
    if (dpy) {
        as_strbuf sb;
        as_sb_init(&sb, 512);
        Atom actual = None;
        int format = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char* prop = NULL;
        if (XGetWindowProperty(dpy, root, XA_RESOURCE_MANAGER, 0, 16384, False,
                               XA_STRING, &actual, &format, &nitems, &bytes_after,
                               &prop) == Success &&
            prop) {
            if (format == 8 && nitems > 0) {
                char* copy = as_xmalloc(nitems + 1);
                memcpy(copy, prop, nitems);
                copy[nitems] = '\0';
                char* line = copy;
                while (*line) {
                    char* nl = strchr(line, '\n');
                    size_t len = nl ? (size_t) (nl - line) : strlen(line);
                    if (strncmp(line, "Xcursor.theme:", 14) != 0 &&
                        strncmp(line, "Xcursor.size:", 13) != 0 && len > 0) {
                        as_sb_append(&sb, line, len);
                        as_sb_append(&sb, "\n", 1);
                    }
                    if (!nl)
                        break;
                    line = nl + 1;
                }
                free(copy);
            }
            XFree(prop);
        }
        as_sb_appendf(&sb, "Xcursor.theme: %s\nXcursor.size: %d\n", ctheme, csize);
        XChangeProperty(dpy, root, XA_RESOURCE_MANAGER, XA_STRING, 8,
                        PropModeReplace, (unsigned char*) sb.data, (int) sb.len);
        XFlush(dpy);
        as_sb_free(&sb);
    }
    snprintf(cmd, sizeof(cmd), "set_opt cursor_theme %s", ctheme);
    dwm_send_cmd(cmd);
    snprintf(cmd, sizeof(cmd), "set_opt cursor_size %d", csize);
    dwm_send_cmd(cmd);

    /* Atomic button rebind & dynamic rule transaction */
    if (dwm_send_cmd("begin_batch") == 0) {
        dwm_send_cmd("bind_btn clear");
        for (size_t i = 0; i < cfg.count; i++) {
            if (strncmp(cfg.items[i].key, "btn.", 4) != 0)
                continue;
            const char* spec = cfg.items[i].key + 4;
            const char* plus = strrchr(spec, '+');
            if (!plus || plus == spec)
                continue;
            char mod[64];
            size_t mlen = (size_t) (plus - spec);
            if (mlen >= sizeof(mod))
                mlen = sizeof(mod) - 1;
            memcpy(mod, spec, mlen);
            mod[mlen] = '\0';
            const char* btn = plus + 1;
            snprintf(cmd, sizeof(cmd), "bind_btn %s %s %s", mod, btn, cfg.items[i].val);
            dwm_send_cmd(cmd);
        }
        int has_rules = 0;
        for (size_t i = 0; i < cfg.count; i++) {
            if (strncmp(cfg.items[i].key, "rule.", 5) == 0 && cfg.items[i].val[0] != '\0') {
                has_rules = 1;
                break;
            }
        }
        if (has_rules) {
            dwm_send_cmd("rule_clear");
            for (size_t i = 0; i < cfg.count; i++) {
                if (strncmp(cfg.items[i].key, "rule.", 5) != 0 || cfg.items[i].val[0] == '\0')
                    continue;
                char rbuf[256];
                snprintf(rbuf, sizeof(rbuf), "%s", cfg.items[i].val);
                const char* f[8] = {"-", "-", "-", "0", "0", "0", "0", "-1"};
                char* p = rbuf;
                for (int k = 0; k < 8 && p; k++) {
                    char* comma = (k < 7) ? strchr(p, ',') : NULL;
                    if (comma)
                        *comma = '\0';
                    while (*p == ' ' || *p == '\t') p++;
                    size_t flen = strlen(p);
                    while (flen > 0 && (p[flen - 1] == ' ' || p[flen - 1] == '\t'))
                        p[--flen] = '\0';
                    if (flen > 0)
                        f[k] = p;
                    p = comma ? comma + 1 : NULL;
                }
                snprintf(cmd, sizeof(cmd), "rule_add %s %s %s %s %s %s %s %s",
                         f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
                dwm_send_cmd(cmd);
            }
        } else {
            dwm_send_cmd("rule_reset");
        }
        dwm_send_cmd("commit");
    }
}

/* ---------- Idle (XSync IDLETIME) & Sleep (systemd-logind) lock ---------- */

static void
idle_init(void) {
    if (!XSyncQueryExtension(dpy, &sync_ev_base, &sync_err_base)) {
        as_log("dwm-core", "XSync extension unavailable; idle lock disabled");
        return;
    }
    int maj = 0, min = 0;
    if (!XSyncInitialize(dpy, &maj, &min)) {
        as_log("dwm-core", "XSyncInitialize failed; idle lock disabled");
        return;
    }
    int nc = 0;
    XSyncSystemCounter* list = XSyncListSystemCounters(dpy, &nc);
    if (!list)
        return;
    for (int i = 0; i < nc; i++) {
        if (list[i].name && strcmp(list[i].name, "IDLETIME") == 0) {
            idle_counter = list[i].counter;
            sync_ok = 1;
            break;
        }
    }
    XSyncFreeSystemCounterList(list);
    if (!sync_ok)
        as_log("dwm-core", "XSync IDLETIME counter not found; idle lock disabled");
}

static void
idle_configure(int idle_sec) {
    if (!dpy)
        return;
    if (idle_alarm != None) {
        XSyncDestroyAlarm(dpy, idle_alarm);
        idle_alarm = None;
    }
    if (!sync_ok || idle_counter == None || idle_sec <= 0)
        return;
    XSyncAlarmAttributes attr;
    memset(&attr, 0, sizeof(attr));
    attr.trigger.counter = idle_counter;
    attr.trigger.value_type = XSyncAbsolute;
    int64_t ms = (int64_t) idle_sec * 1000;
    XSyncIntsToValue(&attr.trigger.wait_value, (unsigned int) (ms & 0xffffffffLL), (int) (ms >> 32));
    attr.trigger.test_type = XSyncPositiveComparison;
    XSyncIntToValue(&attr.delta, 0);
    attr.events = True;
    idle_alarm = XSyncCreateAlarm(dpy,
                                  XSyncCACounter | XSyncCAValueType | XSyncCAValue |
                                      XSyncCATestType | XSyncCADelta | XSyncCAEvents,
                                  &attr);
    XFlush(dpy);
}

static void
logind_release(void) {
    if (inhibit_fd >= 0) {
        close(inhibit_fd);
        inhibit_fd = -1;
    }
    sleep_lock_pending = 0;
}

static void
logind_close(void) {
    logind_release();
    if (sys_dbus) {
        dbus_connection_close(sys_dbus);
        dbus_connection_unref(sys_dbus);
        sys_dbus = NULL;
    }
}

static void
logind_inhibit(void) {
    if (!sys_dbus || inhibit_fd >= 0)
        return;
    DBusMessage* msg = dbus_message_new_method_call(
        "org.freedesktop.login1",
        "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager",
        "Inhibit");
    if (!msg)
        return;
    const char* what = "sleep";
    const char* who = "dwm-core";
    const char* why = "Lock before sleep";
    const char* mode = "delay";
    dbus_message_append_args(msg,
                             DBUS_TYPE_STRING, &what,
                             DBUS_TYPE_STRING, &who,
                             DBUS_TYPE_STRING, &why,
                             DBUS_TYPE_STRING, &mode,
                             DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(sys_dbus, msg, 1000, &err);
    dbus_message_unref(msg);
    if (!reply) {
        if (dbus_error_is_set(&err)) {
            as_log("dwm-core", "logind Inhibit failed: %s", err.message);
            dbus_error_free(&err);
        }
        return;
    }
    int fd = -1;
    if (dbus_message_get_args(reply, &err, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID) && fd >= 0) {
        as_set_cloexec(fd);
        inhibit_fd = fd;
    } else if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
    }
    dbus_message_unref(reply);
}

static void
logind_init(void) {
    DBusError err;
    dbus_error_init(&err);
    sys_dbus = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
    if (!sys_dbus) {
        if (dbus_error_is_set(&err)) {
            as_log("dwm-core", "system bus unavailable (%s); sleep lock disabled", err.message);
            dbus_error_free(&err);
        }
        return;
    }
    dbus_connection_set_exit_on_disconnect(sys_dbus, FALSE);
    dbus_bus_add_match(sys_dbus,
                       "type='signal',interface='org.freedesktop.login1.Manager',"
                       "member='PrepareForSleep',path='/org/freedesktop/login1'",
                       &err);
    if (dbus_error_is_set(&err)) {
        as_log("dwm-core", "logind AddMatch failed: %s", err.message);
        dbus_error_free(&err);
    }
    dbus_connection_flush(sys_dbus);
    logind_inhibit();
}

static void
logind_dispatch(void) {
    if (!sys_dbus)
        return;
    if (!dbus_connection_get_is_connected(sys_dbus)) {
        as_log("dwm-core", "system bus disconnected; disabling sleep lock");
        logind_close();
        return;
    }
    dbus_connection_read_write(sys_dbus, 0);
    DBusMessage* msg;
    while ((msg = dbus_connection_pop_message(sys_dbus)) != NULL) {
        if (dbus_message_is_signal(msg, "org.freedesktop.DBus.Local", "Disconnected")) {
            dbus_message_unref(msg);
            as_log("dwm-core", "system bus Disconnected signal; disabling sleep lock");
            logind_close();
            return;
        }
        if (dbus_message_is_signal(msg, "org.freedesktop.login1.Manager", "PrepareForSleep")) {
            dbus_bool_t going_to_sleep = FALSE;
            if (dbus_message_get_args(msg, NULL, DBUS_TYPE_BOOLEAN, &going_to_sleep, DBUS_TYPE_INVALID)) {
                if (going_to_sleep) {
                    if (screen_locked) {
                        logind_release();
                    } else {
                        sleep_lock_pending = 1;
                        sleep_lock_deadline_ms = as_now_ms() + 4000;
                        dispatch_action("lock", "");
                    }
                } else {
                    sleep_lock_pending = 0;
                    if (inhibit_fd < 0)
                        logind_inhibit();
                }
            }
        }
        dbus_message_unref(msg);
    }
}

/* ---------- Global XGrabKey router ---------- */

static void
updatenumlockmask(void) {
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

static unsigned int
clean_mask(unsigned int mask) {
    return mask & ~(numlockmask | LockMask) &
           (ShiftMask | ControlMask | Mod1Mask | Mod2Mask | Mod3Mask | Mod4Mask | Mod5Mask);
}

static int
parse_key_spec(const char* spec, unsigned int* out_mod, KeySym* out_sym) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", spec);

    unsigned int mod = 0;
    char* last = NULL;
    char* save = NULL;
    for (char* tok = strtok_r(buf, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
        if (last) {
            if (strcasecmp(last, "Mod4") == 0 || strcasecmp(last, "Super") == 0)
                mod |= Mod4Mask;
            else if (strcasecmp(last, "Mod1") == 0 || strcasecmp(last, "Alt") == 0)
                mod |= Mod1Mask;
            else if (strcasecmp(last, "Shift") == 0)
                mod |= ShiftMask;
            else if (strcasecmp(last, "Control") == 0 || strcasecmp(last, "Ctrl") == 0)
                mod |= ControlMask;
        }
        last = tok;
    }
    if (!last)
        return -1;

    KeySym sym = XStringToKeysym(last);
    if (sym == NoSymbol)
        return -1;

    *out_mod = mod;
    *out_sym = sym;
    return 0;
}

static int
xerr_ignore(Display* d, XErrorEvent* ee) {
    (void) d;
    (void) ee;
    return 0;
}

static void
rebind_keys(void) {
    if (!dpy)
        return;
    XSetErrorHandler(xerr_ignore);
    updatenumlockmask();
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    nkeybinds = 0;

    unsigned int modifiers[] = {0, LockMask, numlockmask, numlockmask | LockMask};
    for (size_t i = 0; i < cfg.count; i++) {
        if (strncmp(cfg.items[i].key, "key.", 4) != 0)
            continue;
        unsigned int mod = 0;
        KeySym sym = NoSymbol;
        if (parse_key_spec(cfg.items[i].key + 4, &mod, &sym) != 0)
            continue;
        KeyCode kc = XKeysymToKeycode(dpy, sym);
        if (!kc)
            continue;

        int existing = -1;
        for (int k = 0; k < nkeybinds; k++) {
            if (keybinds[k].mod == mod && keybinds[k].keysym == sym) {
                existing = k;
                break;
            }
        }
        if (!cfg.items[i].val[0] || strcmp(cfg.items[i].val, "none") == 0) {
            if (existing >= 0) {
                keybinds[existing] = keybinds[--nkeybinds];
            }
            continue;
        }
        if (existing >= 0) {
            snprintf(keybinds[existing].action, sizeof(keybinds[existing].action),
                     "%s", cfg.items[i].val);
            continue;
        }
        if (nkeybinds >= MAX_KEY_BINDS)
            continue;

        keybinds[nkeybinds].mod = mod;
        keybinds[nkeybinds].keysym = sym;
        keybinds[nkeybinds].keycode = kc;
        snprintf(keybinds[nkeybinds].action, sizeof(keybinds[nkeybinds].action),
                 "%s", cfg.items[i].val);
        nkeybinds++;
    }
    for (int k = 0; k < nkeybinds; k++) {
        for (size_t j = 0; j < sizeof(modifiers) / sizeof(modifiers[0]); j++) {
            XGrabKey(dpy, keybinds[k].keycode, keybinds[k].mod | modifiers[j], root, True,
                     GrabModeAsync, GrabModeAsync);
        }
    }
    XSync(dpy, False);
}

static int
dispatch_action(const char* target, const char* args) {
    if (strcmp(target, "lock") == 0) {
        const char* argv[] = {"dwm-lock", NULL};
        spawn_exec(argv, 0, 1);
        return 0;
    }
    if (screen_locked)
        return -1;

    if (strcmp(target, "settings") == 0) {
        const char* argv[] = {"dwm-settings", NULL};
        spawn_exec(argv, 0, 1);
        return 0;
    }
    if (strcmp(target, "shot") == 0) {
        const char* argv[] = {"dwm-clip", "shot", NULL};
        spawn_exec(argv, 0, 1);
        return 0;
    }
    if (strcmp(target, "pin") == 0) {
        const char* argv[] = {"dwm-clip", "pin", NULL};
        spawn_exec(argv, 0, 1);
        return 0;
    }

    /* Forward UI actions (e.g. menu open / menu clip) to subscribed dwm-shell */
    char msg[512];
    if (args && args[0] != '\0')
        snprintf(msg, sizeof(msg), "event action %s %s\n", target, args);
    else
        snprintf(msg, sizeof(msg), "event action %s\n", target);
    broadcast_event(msg);
    return 0;
}

static void
execute_binding(const char* action) {
    if (screen_locked)
        return;

    if (strncmp(action, "wm ", 3) == 0) {
        dwm_send_cmd_async(action + 3);
    } else if (strncmp(action, "spawn ", 6) == 0) {
        spawn_shell_cmd(action + 6);
    } else if (strncmp(action, "switcher ", 9) == 0) {
        if (strcmp(action + 9, "next") == 0)
            switcher_trigger(1);
        else if (strcmp(action + 9, "prev") == 0)
            switcher_trigger(-1);
    } else if (strcmp(action, "cfg reload") == 0) {
        reload_pending = 1;
    } else if (strncmp(action, "action ", 7) == 0) {
        char buf[256];
        snprintf(buf, sizeof(buf), "%s", action + 7);
        char* sp = strchr(buf, ' ');
        if (sp) {
            *sp = '\0';
            dispatch_action(buf, sp + 1);
        } else {
            dispatch_action(buf, "");
        }
    }
}

static int super_pending = 0;
static KeyCode super_kc = 0;
static uint64_t super_press_ms = 0;
static char super_action[256] = "";

static void
handle_xevent(XEvent* ev) {
    if (sync_ok && ev->type == sync_ev_base + XSyncAlarmNotify) {
        XSyncAlarmNotifyEvent* ae = (XSyncAlarmNotifyEvent*) ev;
        if (idle_alarm != None && ae->alarm == idle_alarm && !screen_locked)
            dispatch_action("lock", "");
        return;
    }
    if (switcher_handle_xevent(ev))
        return;
    if (ev->type == KeyPress) {
        if (screen_locked)
            return;
        XKeyEvent* ke = &ev->xkey;
        unsigned int mod = clean_mask(ke->state);
        KeySym sym = XkbKeycodeToKeysym(dpy, (KeyCode) ke->keycode, 0, 0);

        /* Bare Super tap-on-release: defer until KeyRelease so Super+<key> combos never misfire */
        if ((sym == XK_Super_L || sym == XK_Super_R) && mod == 0) {
            for (int i = 0; i < nkeybinds; i++) {
                if ((keybinds[i].keycode == ke->keycode || keybinds[i].keysym == sym) &&
                    clean_mask(keybinds[i].mod) == 0) {
                    super_pending = 1;
                    super_kc = (KeyCode) ke->keycode;
                    super_press_ms = as_now_ms();
                    snprintf(super_action, sizeof(super_action), "%s", keybinds[i].action);
                    return;
                }
            }
            return;
        }

        /* Any other key press cancels pending bare-Super tap */
        super_pending = 0;

        for (int i = 0; i < nkeybinds; i++) {
            if ((keybinds[i].keycode == ke->keycode || keybinds[i].keysym == sym) &&
                clean_mask(keybinds[i].mod) == mod) {
                execute_binding(keybinds[i].action);
                return;
            }
        }
    } else if (ev->type == KeyRelease) {
        if (screen_locked || !super_pending)
            return;
        XKeyEvent* ke = &ev->xkey;
        if ((KeyCode) ke->keycode == super_kc) {
            super_pending = 0;
            unsigned int other_mods = clean_mask(ke->state) & ~Mod4Mask;
            if (other_mods == 0 && (as_now_ms() - super_press_ms) < 450 && super_action[0])
                execute_binding(super_action);
        }
    } else if (ev->type == MappingNotify) {
        XRefreshKeyboardMapping(&ev->xmapping);
        if (ev->xmapping.request == MappingKeyboard ||
            ev->xmapping.request == MappingModifier)
            rebind_keys();
    }
}

/* ---------- core.sock IPC server ---------- */

static void
ipc_reply(int fd, const char* msg) {
    if (fd >= 0)
        as_write_all_timeout(fd, msg, strlen(msg), 200);
}

static void
close_client(CoreClient* c) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->subscribed = 0;
}

static void
accept_clients(void) {
    for (;;) {
        int cfd = accept(listen_fd, NULL, NULL);
        if (cfd < 0)
            break;
        as_set_cloexec(cfd);
        as_set_nonblock(cfd);

        int slot = -1;
        for (int i = 0; i < MAX_CORE_CLIENTS; i++) {
            if (clients[i].fd < 0) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            ipc_reply(cfd, "err too many clients\n");
            close(cfd);
            continue;
        }
        clients[slot].fd = cfd;
        clients[slot].subscribed = 0;
        as_ipc_linebuf_init(&clients[slot].lb);
    }
}

static void
do_reload(void) {
    reload_pending = 0;
    load_all_config();
    load_attached_cfg(0);
    sync_dwm_config();
    rebind_keys();
    idle_configure(as_cfg_get_int(&cfg, "lock.idle_sec", 0));
    broadcast_event("event cfg_reload\n");
    as_log("dwm-core", "configuration reloaded");
}

static int
save_user_cfg_override(const char* key, const char* val) {
    char udir[256], uconf[320];
    as_user_config_dir(udir, sizeof(udir));
    if (as_ensure_dir(udir, 0700) != 0)
        return -1;
    snprintf(uconf, sizeof(uconf), "%s/dwm-modern.conf", udir);

    as_cfg ucfg;
    as_cfg_init(&ucfg);
    as_cfg_load_file(&ucfg, uconf);
    as_cfg_set(&ucfg, key, val);
    int rc = as_cfg_save_file(&ucfg, uconf);
    as_cfg_free(&ucfg);
    return rc;
}

static void
handle_client_line(CoreClient* c, char* line) {
    while (*line && isspace((unsigned char) *line))
        line++;
    if (*line == '\0')
        return;

    if (strcmp(line, "ping") == 0) {
        ipc_reply(c->fd, "ok\n");
        return;
    }
    if (strcmp(line, "subscribe") == 0) {
        c->subscribed = 1;
        ipc_reply(c->fd, "ok\n");
        return;
    }
    if (strcmp(line, "lock_enter") == 0) {
        screen_locked = 1;
        switcher_cancel();
        if (sleep_lock_pending)
            logind_release();
        broadcast_event("event lock_enter\n");
        ipc_reply(c->fd, "ok\n");
        return;
    }
    if (strcmp(line, "lock_exit") == 0) {
        screen_locked = 0;
        idle_configure(as_cfg_get_int(&cfg, "lock.idle_sec", 0));
        broadcast_event("event lock_exit\n");
        ipc_reply(c->fd, "ok\n");
        return;
    }
    if (strcmp(line, "cfg reload") == 0) {
        do_reload();
        ipc_reply(c->fd, "ok\n");
        return;
    }
    if (strncmp(line, "cfg get ", 8) == 0) {
        const char* key = line + 8;
        const char* val = as_cfg_get(&cfg, key, NULL);
        if (!val) {
            ipc_reply(c->fd, "err not found\n");
            return;
        }
        char resp[AS_IPC_LINE_MAX];
        int rn = snprintf(resp, sizeof(resp), "ok %s\n", val);
        if (rn >= (int) sizeof(resp)) {
            resp[sizeof(resp) - 2] = '\n';
            resp[sizeof(resp) - 1] = '\0';
        }
        ipc_reply(c->fd, resp);
        return;
    }
    if (strncmp(line, "cfg set ", 8) == 0) {
        char* key = line + 8;
        char* sp = strchr(key, ' ');
        if (!sp) {
            ipc_reply(c->fd, "err usage: cfg set <key> <val>\n");
            return;
        }
        *sp = '\0';
        const char* val = sp + 1;
        if (save_user_cfg_override(key, val) != 0) {
            ipc_reply(c->fd, "err save failed\n");
            return;
        }
        as_cfg_set(&cfg, key, val);
        if (strcmp(key, "theme.name") == 0)
            load_all_config();
        sync_dwm_config();
        rebind_keys();
        if (strcmp(key, "lock.idle_sec") == 0)
            idle_configure(as_cfg_get_int(&cfg, "lock.idle_sec", 0));
        else if (strncmp(key, "svc.attached.", 13) == 0)
            load_attached_cfg(0);
        else if (strcmp(key, "ime.builtin") == 0) {
            if (as_cfg_get_bool(&cfg, "ime.builtin", 1))
                init_builtin_ime();
            else
                svc_stop_essential(&svc_fcitx);
        }
        broadcast_event("event cfg_reload\n");
        ipc_reply(c->fd, "ok\n");
        return;
    }
    if (strcmp(line, "svc status") == 0) {
        char shell_s[32], clip_s[32], fcitx_s[32], resp[AS_IPC_LINE_MAX];
        if (svc_shell.pid > 0)
            snprintf(shell_s, sizeof(shell_s), "%ld", (long) svc_shell.pid);
        else
            snprintf(shell_s, sizeof(shell_s), "stopped");

        if (svc_clip.pid > 0)
            snprintf(clip_s, sizeof(clip_s), "%ld", (long) svc_clip.pid);
        else if (clip_is_running_externally())
            snprintf(clip_s, sizeof(clip_s), "external");
        else
            snprintf(clip_s, sizeof(clip_s), "stopped");

        if (svc_fcitx.pid > 0)
            snprintf(fcitx_s, sizeof(fcitx_s), "%ld", (long) svc_fcitx.pid);
        else if (svc_fcitx.disabled)
            snprintf(fcitx_s, sizeof(fcitx_s), "disabled");
        else
            snprintf(fcitx_s, sizeof(fcitx_s), "stopped");

        int pos = snprintf(resp, sizeof(resp),
                           "ok dwm-shell=%s dwm-clip=%s fcitx5=%s locked=%d",
                           shell_s, clip_s, fcitx_s, screen_locked);
        for (int i = 0; i < nattached && pos > 0 && (size_t) pos < sizeof(resp) - 80; i++) {
            AttachedSvc* a = &attached[i];
            int n = 0;
            if (a->state == AttRunning)
                n = snprintf(resp + pos, sizeof(resp) - (size_t) pos,
                             " attached:%s=running:%ld", a->name, (long) a->pid);
            else if (a->state == AttDelayed)
                n = snprintf(resp + pos, sizeof(resp) - (size_t) pos,
                             " attached:%s=delayed", a->name);
            else if (a->state == AttStopping)
                n = snprintf(resp + pos, sizeof(resp) - (size_t) pos,
                             " attached:%s=stopping", a->name);
            else if (a->state == AttExited)
                n = snprintf(resp + pos, sizeof(resp) - (size_t) pos,
                             " attached:%s=exited:%d", a->name, a->last_exit_code);
            else
                n = snprintf(resp + pos, sizeof(resp) - (size_t) pos,
                             " attached:%s=stopped", a->name);
            if (n > 0 && (size_t) (pos + n) < sizeof(resp) - 2)
                pos += n;
            else
                break;
        }
        if (pos > 0 && (size_t) pos < sizeof(resp) - 2) {
            resp[pos++] = '\n';
            resp[pos] = '\0';
        } else {
            resp[sizeof(resp) - 2] = '\n';
            resp[sizeof(resp) - 1] = '\0';
        }
        ipc_reply(c->fd, resp);
        return;
    }
    if (strncmp(line, "svc start ", 10) == 0) {
        const char* name = line + 10;
        AttachedSvc* a = NULL;
        if (strcmp(name, "dwm-shell") == 0) {
            svc_shell.disabled = 0;
            svc_shell.fail_count = 0;
            svc_start(&svc_shell);
            ipc_reply(c->fd, "ok\n");
        } else if (strcmp(name, "dwm-clip") == 0) {
            svc_clip.disabled = 0;
            svc_clip.fail_count = 0;
            svc_start(&svc_clip);
            ipc_reply(c->fd, "ok\n");
        } else if (strcmp(name, "fcitx5") == 0) {
            if (bin_in_path("fcitx5")) {
                svc_fcitx.disabled = 0;
                svc_fcitx.fail_count = 0;
                svc_start(&svc_fcitx);
                ipc_reply(c->fd, "ok\n");
            } else {
                ipc_reply(c->fd, "err fcitx5 not found\n");
            }
        } else if ((a = find_attached(name)) != NULL) {
            if (a->pid <= 0)
                attached_spawn(a);
            ipc_reply(c->fd, "ok\n");
        } else {
            ipc_reply(c->fd, "err unknown service\n");
        }
        return;
    }
    if (strncmp(line, "svc stop ", 9) == 0) {
        const char* name = line + 9;
        AttachedSvc* a = NULL;
        if (strcmp(name, "dwm-shell") == 0) {
            svc_stop_essential(&svc_shell);
            ipc_reply(c->fd, "ok\n");
        } else if (strcmp(name, "dwm-clip") == 0) {
            svc_stop_essential(&svc_clip);
            ipc_reply(c->fd, "ok\n");
        } else if (strcmp(name, "fcitx5") == 0) {
            svc_stop_essential(&svc_fcitx);
            ipc_reply(c->fd, "ok\n");
        } else if ((a = find_attached(name)) != NULL) {
            attached_stop(a, as_now_ms());
            ipc_reply(c->fd, "ok\n");
        } else {
            ipc_reply(c->fd, "err unknown service\n");
        }
        return;
    }
    if (strncmp(line, "svc restart ", 12) == 0) {
        const char* name = line + 12;
        AttachedSvc* a = NULL;
        if (strcmp(name, "dwm-shell") == 0) {
            svc_restart(&svc_shell);
            ipc_reply(c->fd, "ok\n");
        } else if (strcmp(name, "dwm-clip") == 0) {
            svc_restart(&svc_clip);
            ipc_reply(c->fd, "ok\n");
        } else if (strcmp(name, "fcitx5") == 0) {
            if (bin_in_path("fcitx5")) {
                svc_restart(&svc_fcitx);
                ipc_reply(c->fd, "ok\n");
            } else {
                ipc_reply(c->fd, "err fcitx5 not found\n");
            }
        } else if ((a = find_attached(name)) != NULL) {
            if (a->pid > 0) {
                a->restart_pending = 1;
                attached_stop(a, as_now_ms());
            } else {
                a->restart_pending = 0;
                attached_spawn(a);
            }
            ipc_reply(c->fd, "ok\n");
        } else {
            ipc_reply(c->fd, "err unknown service\n");
        }
        return;
    }
    if (strncmp(line, "action ", 7) == 0) {
        char* target = line + 7;
        char* sp = strchr(target, ' ');
        const char* args = "";
        if (sp) {
            *sp = '\0';
            args = sp + 1;
        }
        if (dispatch_action(target, args) != 0)
            ipc_reply(c->fd, "err locked\n");
        else
            ipc_reply(c->fd, "ok\n");
        return;
    }

    ipc_reply(c->fd, "err unknown command\n");
}

static void
read_client(CoreClient* c) {
    for (;;) {
        int r = as_ipc_linebuf_read(&c->lb, c->fd);
        if (r == -1)
            break;
        if (r <= 0) {
            close_client(c);
            return;
        }
        char line[AS_IPC_LINE_MAX];
        for (;;) {
            int got = as_ipc_linebuf_next(&c->lb, line, sizeof(line));
            if (got == 0)
                break;
            if (got < 0) {
                ipc_reply(c->fd, "err line too long\n");
                continue;
            }
            handle_client_line(c, line);
            if (c->fd < 0)
                return;
        }
    }
}

/* ---------- Main ---------- */

static void
maybe_launch_first_run(void) {
    if (!services_enabled)
        return;
    const char* no_fr = getenv("DWM_MODERN_NO_FIRST_RUN");
    if (no_fr && strcmp(no_fr, "1") == 0)
        return;
    char udir[256], uconf[320];
    as_user_config_dir(udir, sizeof(udir));
    snprintf(uconf, sizeof(uconf), "%s/dwm-modern.conf", udir);
    if (access(uconf, F_OK) == 0)
        return;

    as_log("dwm-core", "launching first-run onboarding");
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        char exe[512];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (n > 0) {
            exe[n] = '\0';
            char* slash = strrchr(exe, '/');
            if (slash) {
                char sib[600];
                *slash = '\0';
                snprintf(sib, sizeof(sib), "%s/dwm-settings", exe);
                if (access(sib, X_OK) == 0)
                    execl(sib, "dwm-settings", "--first-run", (char*) NULL);
            }
        }
        if (access("./build/bin/dwm-settings", X_OK) == 0)
            execl("./build/bin/dwm-settings", "dwm-settings", "--first-run", (char*) NULL);
        execlp("dwm-settings", "dwm-settings", "--first-run", (char*) NULL);
        _exit(127);
    }
}

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            puts("dwm-core-0.2.0");
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--no-services") == 0) {
            services_enabled = 0;
        } else {
            fprintf(stderr, "usage: dwm-core [-v] [--no-services]\n");
            return EXIT_FAILURE;
        }
    }

    const char* env_nosvc = getenv("DWM_MODERN_NO_SERVICES");
    if (env_nosvc && strcmp(env_nosvc, "1") == 0)
        services_enabled = 0;

    if (pipe(sigpipe) != 0)
        as_die("dwm-core", "pipe() failed: %s", strerror(errno));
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
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    for (int i = 0; i < MAX_CORE_CLIENTS; i++)
        clients[i].fd = -1;

    dpy = XOpenDisplay(NULL);
    if (!dpy)
        as_die("dwm-core", "cannot open X display");
    root = DefaultRootWindow(dpy);
    XSelectInput(dpy, root, KeyPressMask | KeyReleaseMask);

    listen_fd = as_ipc_listen(AS_SOCK_CORE, core_sock_path, sizeof(core_sock_path));
    if (listen_fd < 0)
        as_die("dwm-core", "failed to listen on %s: %s", AS_SOCK_CORE, strerror(errno));

    as_cfg_init(&cfg);
    load_all_config();
    init_builtin_ime();

    /* Initial heartbeat & config push to dwm-modern */
    dwm_send_cmd("ping");
    last_ping_sent_ms = as_now_ms();
    sync_dwm_config();
    rebind_keys();

    idle_init();
    idle_configure(as_cfg_get_int(&cfg, "lock.idle_sec", 0));
    logind_init();

    /* Start managed Layer 2 daemons & attached user services */
    svc_start(&svc_fcitx);
    svc_start(&svc_shell);
    svc_start(&svc_clip);
    load_attached_cfg(1);
    maybe_launch_first_run();

    int xfd = ConnectionNumber(dpy);
    while (running) {
        if (reload_pending)
            do_reload();

        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            handle_xevent(&ev);
        }
        XFlush(dpy);

        uint64_t now = as_now_ms();
        if (now - last_ping_sent_ms >= AS_WATCHDOG_INTERVAL_MS / 2) {
            dwm_send_cmd("ping");
            last_ping_sent_ms = now;
        }

        struct pollfd pfds[5 + MAX_CORE_CLIENTS];
        int cmap[MAX_CORE_CLIENTS];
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

        int idx_dwm = (dwm_fd >= 0) ? (int) nfds : -1;
        if (dwm_fd >= 0) {
            pfds[nfds].fd = dwm_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }

        int idx_dbus = -1;
        int dbus_fd = -1;
        if (sys_dbus && dbus_connection_get_unix_fd(sys_dbus, &dbus_fd) && dbus_fd >= 0) {
            idx_dbus = (int) nfds;
            pfds[nfds].fd = dbus_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }

        int client_base = (int) nfds;
        int nc = 0;
        for (int i = 0; i < MAX_CORE_CLIENTS; i++) {
            if (clients[i].fd >= 0) {
                pfds[nfds].fd = clients[i].fd;
                pfds[nfds].events = POLLIN;
                cmap[nc++] = i;
                nfds++;
            }
        }

        uint64_t since_ping = now - last_ping_sent_ms;
        int timeout_ms = (since_ping >= AS_WATCHDOG_INTERVAL_MS / 2)
                             ? 0
                             : (int) (AS_WATCHDOG_INTERVAL_MS / 2 - since_ping);
        if (sw.active && !sw.shown) {
            uint64_t swn = as_now_ms();
            int rem = (swn >= sw.deadline_ms) ? 0 : (int) (sw.deadline_ms - swn);
            if (rem < timeout_ms)
                timeout_ms = rem;
        }
        if (sleep_lock_pending) {
            uint64_t sln = as_now_ms();
            int rem = (sln >= sleep_lock_deadline_ms) ? 0 : (int) (sleep_lock_deadline_ms - sln);
            if (rem < timeout_ms)
                timeout_ms = rem;
        }
        for (int i = 0; i < nattached; i++) {
            if (attached[i].state == AttDelayed || attached[i].state == AttStopping) {
                uint64_t an = as_now_ms();
                int rem = (an >= attached[i].due_ms) ? 0 : (int) (attached[i].due_ms - an);
                if (rem < timeout_ms)
                    timeout_ms = rem;
            }
        }
        for (int i = 0; i < nstopping; i++) {
            uint64_t sn = as_now_ms();
            int rem = (sn >= stopping_procs[i].due_ms) ? 0 : (int) (stopping_procs[i].due_ms - sn);
            if (rem < timeout_ms)
                timeout_ms = rem;
        }

        int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0 && errno != EINTR)
            break;

        if (pr > 0) {
            if (pfds[1].revents & POLLIN)
                accept_clients();

            if (pfds[2].revents & POLLIN) {
                char drain[64];
                while (read(sigpipe[0], drain, sizeof(drain)) > 0);
                reap_children();
            }

            if (idx_dwm >= 0 && (pfds[idx_dwm].revents & (POLLIN | POLLHUP | POLLERR)))
                dwm_drain_replies();

            if (idx_dbus >= 0 && (pfds[idx_dbus].revents & (POLLIN | POLLHUP | POLLERR))) {
                if (pfds[idx_dbus].revents & (POLLHUP | POLLERR)) {
                    as_log("dwm-core", "system bus fd hangup/error; disabling sleep lock");
                    logind_close();
                } else {
                    logind_dispatch();
                }
            }

            for (int k = 0; k < nc; k++) {
                if (pfds[client_base + k].revents & (POLLIN | POLLHUP | POLLERR))
                    read_client(&clients[cmap[k]]);
            }
        }
        if (sleep_lock_pending && as_now_ms() >= sleep_lock_deadline_ms) {
            as_log("dwm-core", "sleep lock timeout (4s); releasing logind inhibit fd");
            logind_release();
        }
        attached_tick(as_now_ms());
        switcher_tick(as_now_ms());
    }

    /* Cleanup: stop attached process groups, dwm-shell/fcitx5 have PDEATHSIG */
    switcher_cancel();
    attached_stop_all();
    logind_close();
    if (idle_alarm != None && dpy) {
        XSyncDestroyAlarm(dpy, idle_alarm);
        idle_alarm = None;
    }
    if (svc_fcitx.pid > 0)
        kill(svc_fcitx.pid, SIGTERM);
    if (svc_shell.pid > 0)
        kill(svc_shell.pid, SIGTERM);
    for (int i = 0; i < MAX_CORE_CLIENTS; i++)
        close_client(&clients[i]);
    if (listen_fd >= 0)
        close(listen_fd);
    if (core_sock_path[0] != '\0')
        unlink(core_sock_path);
    dwm_disconnect();
    if (sigpipe[0] >= 0) close(sigpipe[0]);
    if (sigpipe[1] >= 0) close(sigpipe[1]);
    as_cfg_free(&cfg);
    if (dpy) {
        XUngrabKey(dpy, AnyKey, AnyModifier, root);
        XCloseDisplay(dpy);
    }
    return EXIT_SUCCESS;
}
