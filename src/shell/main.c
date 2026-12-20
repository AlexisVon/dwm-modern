/* dwm-shell - Unified 0-Alpha persistent visual shell (bar/tray/notify/ime/menu/wallpaper).
 * Strict event-loop paradigm:
 *   drain XPending() -> drain DBus dispatch -> timers -> coalesce Dirty Flags & render -> poll().
 */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/ipc.h"
#include "common/util.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_DBUS_WATCHES 16

static DBusWatch* dbus_watches[MAX_DBUS_WATCHES];
static int ndbus_watches = 0;

static int core_fd = -1;
static as_ipc_linebuf core_lb;
static int wm_fd = -1;

/* ---------- IPC helpers ---------- */

static void
wm_drain(void) {
    if (wm_fd < 0)
        return;
    char sink[256];
    for (;;) {
        ssize_t r = read(wm_fd, sink, sizeof(sink));
        if (r > 0)
            continue;
        if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            close(wm_fd);
            wm_fd = -1;
        }
        return;
    }
}

static void
send_oneshot(const char* sock, const char* cmd) {
    int fd = as_ipc_connect(sock, 0);
    if (fd < 0)
        return;
    char buf[AS_IPC_LINE_MAX];
    int n = snprintf(buf, sizeof(buf), "%s\n", cmd);
    if (n > 0 && (size_t) n < sizeof(buf))
        as_write_all(fd, buf, (size_t) n);
    close(fd);
}

void shell_send_wm(const char* cmd) {
    if (wm_fd < 0)
        wm_fd = as_ipc_connect(AS_SOCK_DWM, 1);
    else
        wm_drain();
    if (wm_fd < 0)
        wm_fd = as_ipc_connect(AS_SOCK_DWM, 1);
    if (wm_fd < 0)
        return;

    char buf[AS_IPC_LINE_MAX];
    int n = snprintf(buf, sizeof(buf), "%s\n", cmd);
    if (n > 0 && (size_t) n < sizeof(buf)) {
        if (as_write_all(wm_fd, buf, (size_t) n) != 0) {
            close(wm_fd);
            wm_fd = -1;
            wm_fd = as_ipc_connect(AS_SOCK_DWM, 1);
            if (wm_fd >= 0)
                as_write_all(wm_fd, buf, (size_t) n);
        }
    }
}

void shell_send_core(const char* cmd) {
    send_oneshot(AS_SOCK_CORE, cmd);
}

void shell_reset_child_signals(void) {
    sigset_t empty;
    sigemptyset(&empty);
    sigprocmask(SIG_SETMASK, &empty, NULL);
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
}

static int
focus_xerr_ignore(Display* d, XErrorEvent* ee) {
    (void) d;
    (void) ee;
    return 0;
}

Window shell_save_focus(Display* dpy) {
    Window w = None;
    int rev = RevertToPointerRoot;
    XGetInputFocus(dpy, &w, &rev);
    return w;
}

void shell_restore_focus(Display* dpy, Window prev) {
    if (prev == None || prev == PointerRoot)
        return;
    int (*old)(Display*, XErrorEvent*) = XSetErrorHandler(focus_xerr_ignore);
    XSetInputFocus(dpy, prev, RevertToPointerRoot, CurrentTime);
    XSync(dpy, False);
    XSetErrorHandler(old);
}

/* ---------- DBusWatch integration ---------- */

static dbus_bool_t
add_dbus_watch(DBusWatch* w, void* data) {
    (void) data;
    if (ndbus_watches >= MAX_DBUS_WATCHES)
        return FALSE;
    dbus_watches[ndbus_watches++] = w;
    return TRUE;
}

static void
remove_dbus_watch(DBusWatch* w, void* data) {
    (void) data;
    for (int i = 0; i < ndbus_watches; i++) {
        if (dbus_watches[i] == w) {
            dbus_watches[i] = dbus_watches[--ndbus_watches];
            return;
        }
    }
}

static void
toggle_dbus_watch(DBusWatch* w, void* data) {
    (void) w;
    (void) data;
}

/* ---------- core.sock subscription ---------- */

static void
core_connect_subscribe(void) {
    if (core_fd >= 0)
        return;
    core_fd = as_ipc_connect(AS_SOCK_CORE, 1);
    if (core_fd < 0)
        return;
    as_ipc_linebuf_init(&core_lb);
    const char* sub = "subscribe\n";
    as_write_all(core_fd, sub, strlen(sub));
}

static void
reload_all(AshellCtx* ctx) {
    as_cfg_free(&ctx->cfg);
    as_cfg_init(&ctx->cfg);
    as_theme_load_user(&ctx->theme, &ctx->cfg);
    wallpaper_apply(ctx);
    bar_reload(ctx);
    notify_reload(ctx);
    ime_reload(ctx);
    menu_reload(ctx);
    calendar_reload(ctx);
    if (page_is_open("script_popup"))
        page_close(ctx);
    script_popup_destroy(ctx);
    ctx->dirty_bar = 1;
    ctx->dirty_notify = 1;
    ctx->dirty_ime = 1;
    ctx->dirty_menu = 1;
    ctx->dirty_page = 1;
    ctx->dirty_switcher = 1;
}

static void
core_handle_line(AshellCtx* ctx, const char* line) {
    if (strcmp(line, "event cfg_reload") == 0) {
        reload_all(ctx);
    } else if (strcmp(line, "event lock_enter") == 0) {
        ctx->locked = 1;
        menu_close(ctx);
        page_close(ctx);
        script_popup_destroy(ctx);
        switcher_close(ctx);
        notify_set_locked(ctx, 1);
    } else if (strcmp(line, "event lock_exit") == 0) {
        ctx->locked = 0;
        notify_set_locked(ctx, 0);
    } else if (strncmp(line, "event switcher show ", 20) == 0) {
        int target = -1, empty = -1;
        char empty_tok[16] = "-";
        char csv[256] = "";
        if (sscanf(line + 20, "%d %15s %255s", &target, empty_tok, csv) >= 2) {
            if (strcmp(empty_tok, "-") != 0)
                empty = atoi(empty_tok);
            int order[AS_MAX_TAGS + 1];
            int no = 0;
            char* save = NULL;
            for (char* tok = strtok_r(csv, ",", &save); tok && no < AS_MAX_TAGS + 1;
                 tok = strtok_r(NULL, ",", &save)) {
                int idx = atoi(tok);
                if (idx >= 0 && idx < AS_MAX_TAGS)
                    order[no++] = idx;
            }
            switcher_show(ctx, target, empty, order, no);
        }
    } else if (strncmp(line, "event switcher target ", 22) == 0) {
        switcher_set_target(ctx, atoi(line + 22));
    } else if (strcmp(line, "event switcher close") == 0) {
        switcher_close(ctx);
    } else if (strncmp(line, "event action menu", 17) == 0) {
        const char* arg = line + 17;
        while (*arg == ' ') arg++;
        menu_open(ctx, *arg ? arg : "apps");
    } else if (strcmp(line, "event action sysmon") == 0) {
        page_toggle(ctx, "sysmon");
    } else if (strcmp(line, "event action notify") == 0) {
        page_toggle(ctx, "notify");
    } else if (strncmp(line, "event action page ", 18) == 0) {
        const char* id = line + 18;
        while (*id == ' ') id++;
        if (*id) page_toggle(ctx, id);
    } else if (strcmp(line, "event action calendar") == 0) {
        page_toggle(ctx, "calendar");
    } else if (strcmp(line, "event action reminder") == 0) {
        page_toggle(ctx, "reminder");
    } else if (strncmp(line, "event svc_exit ", 15) == 0) {
        char name[64] = "";
        int code = -1;
        if (sscanf(line + 15, "%63s %d", name, &code) == 2) {
            char body[160];
            snprintf(body, sizeof(body), "%s exited unexpectedly (code %d)", name, code);
            notify_push_local(ctx, "dwm-core", "Service Exited", body);
        }
    }
}

static void
core_on_readable(AshellCtx* ctx) {
    for (;;) {
        int r = as_ipc_linebuf_read(&core_lb, core_fd);
        if (r == -1)
            break;
        if (r <= 0) {
            close(core_fd);
            core_fd = -1;
            return;
        }
        char line[AS_IPC_LINE_MAX];
        while (as_ipc_linebuf_next(&core_lb, line, sizeof(line)) > 0)
            core_handle_line(ctx, line);
    }
}

/* ---------- Main ---------- */

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            puts("dwm-shell-0.1.0");
            return EXIT_SUCCESS;
        }
    }

    signal(SIGPIPE, SIG_IGN);

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGCHLD);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sigfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    AshellCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.running = 1;
    snprintf(ctx.ime_label, sizeof(ctx.ime_label), "EN");

    ctx.dpy = XOpenDisplay(NULL);
    if (!ctx.dpy)
        as_die("dwm-shell", "cannot open X display");
    ctx.screen = DefaultScreen(ctx.dpy);
    ctx.root = RootWindow(ctx.dpy, ctx.screen);
    ctx.sw = DisplayWidth(ctx.dpy, ctx.screen);
    ctx.sh = DisplayHeight(ctx.dpy, ctx.screen);

    as_cfg_init(&ctx.cfg);
    as_theme_load_user(&ctx.theme, &ctx.cfg);

    /* Optional session D-Bus (gracefully degrades if no bus in headless test) */
    DBusError derr;
    dbus_error_init(&derr);
    ctx.dbus = dbus_bus_get(DBUS_BUS_SESSION, &derr);
    if (dbus_error_is_set(&derr)) {
        as_log("dwm-shell", "D-Bus unavailable (%s); continuing without D-Bus", derr.message);
        dbus_error_free(&derr);
        ctx.dbus = NULL;
    }
    if (ctx.dbus) {
        dbus_connection_set_exit_on_disconnect(ctx.dbus, FALSE);
        dbus_connection_set_watch_functions(ctx.dbus, add_dbus_watch,
                                            remove_dbus_watch, toggle_dbus_watch, NULL, NULL);
    }

    /* Initialize all modules sharing one X11 Display & D-Bus connection */
    wallpaper_init(&ctx);
    bar_init(&ctx);
    tray_init(&ctx);
    page_init(&ctx);
    notify_init(&ctx);
    ime_init(&ctx);
    menu_init(&ctx);
    sysmon_init(&ctx);
    script_popup_init(&ctx);
    calendar_init(&ctx);
    reminder_init(&ctx);
    switcher_init(&ctx);
    core_connect_subscribe();

    uint64_t last_core_retry = as_now_ms();
    int xfd = ConnectionNumber(ctx.dpy);

    while (ctx.running) {
        /* 1. Drain X11 user-space event queue */
        while (XPending(ctx.dpy)) {
            XEvent ev;
            XNextEvent(ctx.dpy, &ev);
            if (ev.type == ConfigureNotify && ev.xconfigure.window == ctx.root) {
                ctx.sw = ev.xconfigure.width;
                ctx.sh = ev.xconfigure.height;
                page_close(&ctx);
                menu_close(&ctx);
                wallpaper_apply(&ctx);
                bar_reload(&ctx);
                tray_reposition(&ctx);
            }
            if (bar_handle_xevent(&ctx, &ev))
                continue;
            tray_handle_xevent(&ctx, &ev);
            notify_handle_xevent(&ctx, &ev);
            ime_handle_xevent(&ctx, &ev);
            menu_handle_xevent(&ctx, &ev);
            page_handle_xevent(&ctx, &ev);
            switcher_handle_event(&ctx, &ev);
        }

        /* 2. Drain D-Bus incoming queue */
        if (ctx.dbus) {
            while (dbus_connection_get_dispatch_status(ctx.dbus) == DBUS_DISPATCH_DATA_REMAINS)
                dbus_connection_dispatch(ctx.dbus);
            dbus_connection_flush(ctx.dbus);
        }

        /* 3. Periodic timers */
        uint64_t now = as_now_ms();
        bar_tick(&ctx, now);
        notify_tick(&ctx, now);
        wallpaper_tick(&ctx, now);
        ime_tick(&ctx, now);
        page_tick(&ctx, now);
        script_popup_tick(&ctx, now);
        reminder_tick(&ctx, now);
        if (core_fd < 0 && now - last_core_retry >= 2000) {
            last_core_retry = now;
            core_connect_subscribe();
        }

        /* 4. Coalesce Dirty Flags & render once at frame end */
        if (ctx.dirty_bar) bar_render(&ctx);
        if (ctx.dirty_notify) notify_render(&ctx);
        if (ctx.dirty_ime) ime_render(&ctx);
        if (ctx.dirty_menu) menu_render(&ctx);
        if (ctx.dirty_page) page_render(&ctx);
        if (ctx.dirty_switcher) switcher_render(&ctx);
        XFlush(ctx.dpy);

        /* 5. Build pollfd set & wait until next event or nearest timer */
        struct pollfd pfds[7 + 24 + MAX_DBUS_WATCHES];
        int dbus_map[MAX_DBUS_WATCHES];
        int p_fds[24];
        nfds_t nfds = 0;

        int idx_x = (int) nfds;
        pfds[nfds++] = (struct pollfd){.fd = xfd, .events = POLLIN};

        int idx_sig = (sigfd >= 0) ? (int) nfds : -1;
        if (sigfd >= 0)
            pfds[nfds++] = (struct pollfd){.fd = sigfd, .events = POLLIN};

        int idx_core = (core_fd >= 0) ? (int) nfds : -1;
        if (core_fd >= 0)
            pfds[nfds++] = (struct pollfd){.fd = core_fd, .events = POLLIN};

        int mfd = menu_listen_fd();
        int idx_mlisten = (mfd >= 0) ? (int) nfds : -1;
        if (mfd >= 0)
            pfds[nfds++] = (struct pollfd){.fd = mfd, .events = POLLIN};

        int efd = menu_event_fd();
        int idx_mevt = (efd >= 0) ? (int) nfds : -1;
        if (efd >= 0)
            pfds[nfds++] = (struct pollfd){.fd = efd, .events = POLLIN};

        int npf = bar_plugin_fds(p_fds, 24);
        int p_base = (int) nfds;
        for (int i = 0; i < npf; i++)
            pfds[nfds++] = (struct pollfd){.fd = p_fds[i], .events = POLLIN};

        int spfd = script_popup_fd();
        int idx_sp = (spfd >= 0) ? (int) nfds : -1;
        if (spfd >= 0)
            pfds[nfds++] = (struct pollfd){.fd = spfd, .events = POLLIN};

        int ndw = 0;
        for (int i = 0; i < ndbus_watches; i++) {
            if (!dbus_watch_get_enabled(dbus_watches[i]))
                continue;
            int wfd = dbus_watch_get_unix_fd(dbus_watches[i]);
            unsigned int fl = dbus_watch_get_flags(dbus_watches[i]);
            short evs = 0;
            if (fl & DBUS_WATCH_READABLE) evs |= POLLIN;
            if (fl & DBUS_WATCH_WRITABLE) evs |= POLLOUT;
            if (wfd >= 0 && evs) {
                dbus_map[ndw] = i;
                pfds[nfds++] = (struct pollfd){.fd = wfd, .events = evs};
                ndw++;
            }
        }

        int timeout_ms = 1000;
        int bt = bar_next_timeout_ms(now);
        if (bt >= 0 && bt < timeout_ms)
            timeout_ms = bt;
        int nt = notify_next_timeout_ms(now);
        if (nt >= 0 && nt < timeout_ms)
            timeout_ms = nt;
        int rt = reminder_next_timeout_ms(now);
        if (rt >= 0 && rt < timeout_ms)
            timeout_ms = rt;
        int st = script_popup_next_timeout_ms(now);
        if (st >= 0 && st < timeout_ms)
            timeout_ms = st;

        if (XPending(ctx.dpy) > 0)
            timeout_ms = 0;

        int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0 && errno != EINTR)
            break;
        if (pr <= 0)
            continue;

        (void) idx_x;
        if (idx_sig >= 0 && (pfds[idx_sig].revents & POLLIN)) {
            struct signalfd_siginfo si;
            while (read(sigfd, &si, sizeof(si)) == (ssize_t) sizeof(si)) {
                if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT)
                    ctx.running = 0;
                else if (si.ssi_signo == SIGCHLD)
                    while (waitpid(-1, NULL, WNOHANG) > 0);
            }
        }
        if (idx_core >= 0 && (pfds[idx_core].revents & (POLLIN | POLLHUP | POLLERR)))
            core_on_readable(&ctx);
        if (idx_mlisten >= 0 && (pfds[idx_mlisten].revents & POLLIN))
            menu_on_ipc_accept(&ctx);
        if (idx_mevt >= 0 && (pfds[idx_mevt].revents & POLLIN))
            menu_on_worker_ready(&ctx);
        for (int i = 0; i < npf; i++) {
            if (pfds[p_base + i].revents & (POLLIN | POLLHUP | POLLERR))
                bar_plugin_on_readable(&ctx, p_fds[i]);
        }
        if (idx_sp >= 0 && (pfds[idx_sp].revents & (POLLIN | POLLHUP | POLLERR)))
            script_popup_on_readable(&ctx);

        int dw_base = (int) nfds - ndw;
        DBusWatch* ready_w[MAX_DBUS_WATCHES];
        unsigned int ready_fl[MAX_DBUS_WATCHES];
        int nready = 0;
        for (int k = 0; k < ndw; k++) {
            short rev = pfds[dw_base + k].revents;
            if (!rev) continue;
            unsigned int fl = 0;
            if (rev & POLLIN) fl |= DBUS_WATCH_READABLE;
            if (rev & POLLOUT) fl |= DBUS_WATCH_WRITABLE;
            if (rev & POLLERR) fl |= DBUS_WATCH_ERROR;
            if (rev & POLLHUP) fl |= DBUS_WATCH_HANGUP;
            ready_w[nready] = dbus_watches[dbus_map[k]];
            ready_fl[nready] = fl;
            nready++;
        }
        for (int k = 0; k < nready; k++) {
            int alive = 0;
            for (int m = 0; m < ndbus_watches; m++) {
                if (dbus_watches[m] == ready_w[k]) {
                    alive = 1;
                    break;
                }
            }
            if (alive)
                dbus_watch_handle(ready_w[k], ready_fl[k]);
        }
    }

    switcher_destroy(&ctx);
    script_popup_destroy(&ctx);
    page_destroy(&ctx);
    menu_destroy(&ctx);
    ime_destroy(&ctx);
    notify_destroy(&ctx);
    tray_destroy(&ctx);
    bar_destroy(&ctx);
    wallpaper_destroy(&ctx);
    if (core_fd >= 0) close(core_fd);
    if (wm_fd >= 0) close(wm_fd);
    if (sigfd >= 0) close(sigfd);
    if (ctx.dbus) dbus_connection_unref(ctx.dbus);
    as_cfg_free(&ctx.cfg);
    XCloseDisplay(ctx.dpy);
    return EXIT_SUCCESS;
}
