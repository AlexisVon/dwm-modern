#ifndef ASUCKLESS_ASHELL_H
#define ASUCKLESS_ASHELL_H

#include "common/cfg.h"
#include "common/ipc.h"
#include "ui/theme.h"

#include <dbus/dbus.h>
#include <poll.h>
#include <stdint.h>
#include <X11/Xlib.h>

#define AS_SOCK_MENU "menu.sock"
#define MAX_SHELL_WINS 64
#define SHELL_SYS_HIST 60

typedef struct {
    int cpu_pct;
    int ram_pct;
    double ram_used_gb;
    double ram_total_gb;
    double net_rx_kbs;
    double net_tx_kbs;
    int nhist;
    int cpu_hist[SHELL_SYS_HIST];
    double net_rx_hist[SHELL_SYS_HIST];
    double net_tx_hist[SHELL_SYS_HIST];
} ShellSysStats;

typedef struct {
    int index;
    char mode;
    int occupied;
    int urgent;
} ShellTagState;

typedef struct {
    int id;
    int x, y, w, h;
} ShellMonRect;

typedef struct {
    unsigned long win_id;
    unsigned int tag_mask;
    int mon_id;
    char cls[64];
    char title[128];
    int is_focused;
    int is_hidden;
} ShellWinState;

typedef struct {
    int tagcount;
    unsigned int active_mask;
    ShellTagState tags[AS_MAX_TAGS];
    int nwins;
    ShellWinState wins[MAX_SHELL_WINS];
    int mon_id;
    int mon_x, mon_y, mon_w, mon_h;
} ShellWmState;

typedef struct {
    Display* dpy;
    int screen;
    Window root;
    int sw;
    int sh;

    DBusConnection* dbus;

    as_cfg cfg;
    as_theme theme;

    int locked;
    int running;

    /* Shared IME indicator label updated in-process by ime.c and rendered by bar.c */
    char ime_label[16];

    /* Dirty flags coalesced at frame end */
    int dirty_bar;
    int dirty_notify;
    int dirty_ime;
    int dirty_menu;
    int dirty_page;
    int dirty_switcher;
} AshellCtx;

/* Helper to send one-line command to dwm.sock or core.sock */
void shell_send_wm(const char* cmd);
void shell_send_core(const char* cmd);
void shell_reset_child_signals(void);
Window shell_save_focus(Display* dpy);
void shell_restore_focus(Display* dpy, Window prev);

/* wallpaper.c */
void wallpaper_init(AshellCtx* ctx);
void wallpaper_apply(AshellCtx* ctx);
void wallpaper_tick(AshellCtx* ctx, uint64_t now);
void wallpaper_destroy(AshellCtx* ctx);

/* bar.c */
int bar_plugin_fds(int* out_fds, int cap);
int bar_next_timeout_ms(uint64_t now);
void bar_plugin_on_readable(AshellCtx* ctx, int fd);
ShellMonRect shell_get_active_monitor_rect(const AshellCtx* ctx);
const ShellSysStats* bar_sys_stats(void);
void bar_init(AshellCtx* ctx);
void bar_reload(AshellCtx* ctx);
void bar_tick(AshellCtx* ctx, uint64_t now);
void bar_render(AshellCtx* ctx);
int bar_handle_xevent(AshellCtx* ctx, XEvent* ev);
void bar_destroy(AshellCtx* ctx);
Window bar_window(void);
int bar_height(void);
int bar_tray_x(void);
void bar_set_tray_width(AshellCtx* ctx, int w);
int shell_wm_snapshot(AshellCtx* ctx, ShellWmState* out);

/* tray.c */
void tray_reposition(AshellCtx* ctx);
void tray_init(AshellCtx* ctx);
void tray_handle_xevent(AshellCtx* ctx, XEvent* ev);
void tray_destroy(AshellCtx* ctx);
int tray_width(void);

/* notify.c */
void notify_init(AshellCtx* ctx);
void notify_reload(AshellCtx* ctx);
void notify_set_locked(AshellCtx* ctx, int locked);
int notify_unread_count(void);
int notify_dnd(void);
void notify_handle_xevent(AshellCtx* ctx, XEvent* ev);
void notify_tick(AshellCtx* ctx, uint64_t now);
int notify_next_timeout_ms(uint64_t now);
void notify_render(AshellCtx* ctx);
void notify_destroy(AshellCtx* ctx);
void notify_push_local(AshellCtx* ctx, const char* app, const char* summary, const char* body);

/* ime.c */
void ime_init(AshellCtx* ctx);
void ime_reload(AshellCtx* ctx);
void ime_tick(AshellCtx* ctx, uint64_t now);
void ime_handle_xevent(AshellCtx* ctx, XEvent* ev);
void ime_render(AshellCtx* ctx);
void ime_destroy(AshellCtx* ctx);

/* sysmon.c */
void sysmon_init(AshellCtx* ctx);

/* calendar.c */
void calendar_init(AshellCtx* ctx);
void calendar_reload(AshellCtx* ctx);

/* reminder.c */
void reminder_init(AshellCtx* ctx);
void reminder_tick(AshellCtx* ctx, uint64_t now);
int reminder_next_timeout_ms(uint64_t now);
int reminder_active_count(void);

/* switcher.c */
void switcher_init(AshellCtx* ctx);
void switcher_close(AshellCtx* ctx);
void switcher_show(AshellCtx* ctx, int target, int empty_idx, const int* order, int norder);
void switcher_set_target(AshellCtx* ctx, int target);
void switcher_handle_event(AshellCtx* ctx, XEvent* ev);
void switcher_render(AshellCtx* ctx);
void switcher_destroy(AshellCtx* ctx);

/* script_popup.c */
void script_popup_init(AshellCtx* ctx);
void script_popup_toggle(AshellCtx* ctx, int slot_idx, const char* title,
                         const char* cmd, const char* cwd, int click_interval_ms);
int script_popup_fd(void);
void script_popup_on_readable(AshellCtx* ctx);
void script_popup_tick(AshellCtx* ctx, uint64_t now);
int script_popup_next_timeout_ms(uint64_t now);
void script_popup_destroy(AshellCtx* ctx);

/* menu.c */
void menu_on_worker_ready(AshellCtx* ctx);
void menu_init(AshellCtx* ctx);
void menu_reload(AshellCtx* ctx);
void menu_open(AshellCtx* ctx, const char* mode);
void menu_close(AshellCtx* ctx);
void menu_handle_xevent(AshellCtx* ctx, XEvent* ev);
void menu_on_ipc_accept(AshellCtx* ctx);
void menu_render(AshellCtx* ctx);
void menu_destroy(AshellCtx* ctx);
int menu_listen_fd(void);
int menu_event_fd(void);

#endif
