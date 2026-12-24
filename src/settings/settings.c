/* dwm-settings - On-demand 0-Alpha 7-group settings panel (launches on demand, exits cleanly). */
#include "common/cfg.h"
#include "common/ipc.h"
#include "common/util.h"
#include "settings/fcitx_dbus.h"
#include "ui/surface.h"
#include "ui/theme.h"
#include "ui/wallpaper_art.h"

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#define WIN_W 860
#define WIN_H 560
#define SIDEBAR_W 200
#define SIDEBAR_Y 64
#define CONTENT_Y 56
#define MAX_ROWS 16

typedef enum {
    CtrlCycle = 0,
    CtrlStepInt,
    CtrlStepFloat,
    CtrlAction,
    CtrlCursorTheme,
    CtrlPathInput,
    CtrlWallpaperCur
} CtrlKind;

typedef struct {
    int group;
    const char* label;
    const char* cfg_key;
    CtrlKind kind;
    const char* options[12];
    int noptions;
    int imin, imax, istep;
    double fmin, fmax, fstep;
} SettingItem;

typedef enum {
    GRP_APPEARANCE = 0,
    GRP_WINDOWS,
    GRP_BAR,
    GRP_SCRIPTS,
    GRP_KEYS,
    GRP_CLIP,
    GRP_IME,
    GRP_LOCK,
    GRP_SERVICES,
    NUM_GROUPS
} SettingGroup;

static const char* group_names[NUM_GROUPS] = {
    "Appearance",
    "Windows",
    "Bar & Notify",
    "Bar Scripts",
    "Keybindings",
    "Clipboard",
    "Input Method",
    "Lock & Apps",
    "Services"};

static const SettingItem setting_items[] = {
    /* Appearance & Desktop Wallpaper */
    {GRP_APPEARANCE, "Theme Preset", "theme.name", CtrlCycle, {"gruvbox", "dark", "light", "nord", "catppuccin", "tokyo-night"}, 6, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Surface Style", "ui.surface_style", CtrlCycle, {"machined", "flat"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Inner Shape", "ui.inner_shape", CtrlCycle, {"chamfer", "round", "rect"}, 3, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Inner Radius (px)", "ui.inner_radius", CtrlStepInt, {0}, 0, 0, 8, 1, 0, 0, 0},
    {GRP_APPEARANCE, "Desktop Bg Mode", "wallpaper.mode", CtrlCycle, {"solid", "builtin_svg", "image", "dir_random"}, 4, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Current Bg", "__wp_next__", CtrlWallpaperCur, {"Next"}, 1, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Auto Rotate", "wallpaper.builtin_rotate", CtrlCycle, {"off", "cycle", "random"}, 3, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Desktop Bg Path", "wallpaper.path", CtrlPathInput, {""}, 1, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Desktop Bg Color", "wallpaper.color", CtrlCycle, {"#1D2021", "#282828", "#000000", "#0E1116"}, 4, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Rotate Interval (s)", "wallpaper.interval_sec", CtrlStepInt, {0}, 0, 0, 3600, 60, 0, 0, 0},
    {GRP_APPEARANCE, "Rotate On Startup", "wallpaper.on_startup", CtrlCycle, {"true", "false"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Cursor Theme", "cursor.theme", CtrlCursorTheme, {"Adwaita"}, 1, 0, 0, 0, 0, 0, 0},
    {GRP_APPEARANCE, "Cursor Size (px)", "cursor.size", CtrlStepInt, {0}, 0, 16, 48, 4, 0, 0, 0},

    /* Windows & Workspaces */
    {GRP_WINDOWS, "Workspaces (Tags)", "wm.tags", CtrlStepInt, {0}, 0, 1, 12, 1, 0, 0, 0},
    {GRP_WINDOWS, "Border Width (px)", "wm.border_px", CtrlStepInt, {0}, 0, 0, 8, 1, 0, 0, 0},
    {GRP_WINDOWS, "Tile Gap (px)", "wm.gap_px", CtrlStepInt, {0}, 0, 0, 32, 2, 0, 0, 0},
    {GRP_WINDOWS, "Pin Above Fullscr", "wm.pin_above_fullscreen", CtrlCycle, {"false", "true"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_WINDOWS, "Tile Master Side", "wm.master_side", CtrlCycle, {"left", "right"}, 2, 0, 0, 0, 0, 0, 0},

    /* Bar & Notifications */
    {GRP_BAR, "Bar Height (px)", "bar.height", CtrlStepInt, {0}, 0, 18, 36, 2, 0, 0, 0},
    {GRP_BAR, "Bar Position", "bar.position", CtrlCycle, {"top", "bottom"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_BAR, "Bar Island Style", "bar.island_style", CtrlCycle, {"false", "true"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_BAR, "Bar Sparkline", "bar.sparkline", CtrlCycle, {"false", "true"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_BAR, "Window Tab Policy", "bar.tab_policy", CtrlCycle, {"auto_mf", "always", "title_only"}, 3, 0, 0, 0, 0, 0, 0},
    {GRP_BAR, "Window Tab Width (px)", "bar.tab_width", CtrlStepInt, {0}, 0, 80, 360, 10, 0, 0, 0},
    {GRP_BAR, "Calendar Week Start", "calendar.week_start", CtrlCycle, {"monday", "sunday"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_BAR, "Max Notifications", "notify.max", CtrlStepInt, {0}, 0, 1, 8, 1, 0, 0, 0},
    {GRP_BAR, "Notify Timeout ms", "notify.timeout_ms", CtrlStepInt, {0}, 0, 2000, 15000, 1000, 0, 0, 0},

    /* Bar Scripts */
    {GRP_SCRIPTS, "Status Scripts", "bar.scripts.count", CtrlStepInt, {0}, 0, 0, 8, 1, 0, 0, 0},

    /* Keybindings */
    {GRP_KEYS, "Reload Config Now", "__reload__", CtrlAction, {"Reload"}, 1, 0, 0, 0, 0, 0, 0},

    /* Clipboard & Shot */
    {GRP_CLIP, "Shot Dim Factor", "shot.mask.dim_factor", CtrlStepFloat, {0}, 0, 0, 0, 0, 0.20, 0.80, 0.05},
    {GRP_CLIP, "Clear RAM History", "__clear_clip__", CtrlAction, {"Clear"}, 1, 0, 0, 0, 0, 0, 0},

    /* Input Method (syncs fcitx5) */
    {GRP_IME, "IME Orientation", "ime.orientation", CtrlCycle, {"horizontal", "vertical"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_IME, "IME Page Size", "ime.page_size", CtrlStepInt, {0}, 0, 3, 9, 1, 0, 0, 0},

    /* Lock & Default Apps (writes ~/.config/mimeapps.list) */
    {GRP_LOCK, "Idle Lock (sec)", "lock.idle_sec", CtrlStepInt, {0}, 0, 0, 1800, 60, 0, 0, 0},
    {GRP_LOCK, "Lock Bg Mode", "lock.wallpaper.mode", CtrlCycle, {"follow", "solid", "builtin_svg", "image", "dir_random"}, 5, 0, 0, 0, 0, 0, 0},
    {GRP_LOCK, "Lock Bg Path", "lock.wallpaper.path", CtrlPathInput, {""}, 1, 0, 0, 0, 0, 0, 0},
    {GRP_LOCK, "Lock Bg Color", "lock.wallpaper.color", CtrlCycle, {"#1D2021", "#282828", "#000000", "#0E1116"}, 4, 0, 0, 0, 0, 0, 0},
    {GRP_LOCK, "Default Terminal", "app.terminal", CtrlCycle, {"dwm-st", "alacritty", "kitty"}, 3, 0, 0, 0, 0, 0, 0},
    {GRP_LOCK, "Terminal Scrollback", "st.scrollback_lines", CtrlStepInt, {0}, 0, 500, 20000, 500, 0, 0, 0},
    {GRP_LOCK, "Default Browser", "app.browser", CtrlCycle, {"firefox", "chromium"}, 2, 0, 0, 0, 0, 0, 0},
    {GRP_LOCK, "Default Files", "app.files", CtrlCycle, {"dwm-modern-fm", "pcmanfm", "thunar"}, 3, 0, 0, 0, 0, 0, 0},

    /* Attached Services (supervised by dwm-core) */
    {GRP_SERVICES, "Attached Services", "svc.attached.count", CtrlStepInt, {0}, 0, 0, 16, 1, 0, 0, 0},
    {GRP_SERVICES, "Refresh Status", "__svc_refresh__", CtrlAction, {"Refresh"}, 1, 0, 0, 0, 0, 0, 0},
};

typedef struct {
    int x, y, w, h;
    int item_idx;
    int dir; /* -1, 0, +1 */
    int dyn_kind; /* 0=static, 1..5=script slots, 6=script_up, 7=script_down, 8=script_min_w, 9=bar_mod_toggle, 10=kb_add, 11=kb_del, 20..24=ime, 30..31=first_run, 41..44=svc fields, 45..47=svc start/stop/restart */
    int slot_idx;
    int sub_idx;
} BtnRect;

#define MAX_KB_GROUPS 64
#define MAX_KB_PER_GROUP 8

typedef struct {
    char action[160];
    char keys[MAX_KB_PER_GROUP][64];
    int nkeys;
} KbGroup;

static as_cfg cfg;
static as_theme theme;
static int active_group = 0;
static BtnRect btns[512];
static int nbtns = 0;
static int first_run_mode = 0;
static int app_running = 1;

static KbGroup kb_groups[MAX_KB_GROUPS];
static int nkb_groups = 0;
static int kb_rec_active = 0;
static char kb_rec_action[160] = "";
static char kb_rec_conflict[256] = "";
static char kb_rec_confirm_spec[64] = "";
static KeySym kb_pending_super_ks = NoSymbol;

static FcitxState fcitx_st;
static const char* ime_page_presets[4][2] = {
    {"Up", "Down"},
    {"minus", "equal"},
    {"Page_Up", "Page_Down"},
    {"bracketleft", "bracketright"}};

static char cursor_themes[32][64];
static int ncursor_themes = 0;

static Atom atom_wp_name = None;
static char cur_wp_name[256] = "";

static void
refresh_wp_name(Display* dpy, Window root) {
    if (atom_wp_name == None)
        return;
    Atom actual = None;
    int format = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char* prop = NULL;
    if (XGetWindowProperty(dpy, root, atom_wp_name, 0, 64, False, AnyPropertyType,
                           &actual, &format, &nitems, &bytes_after, &prop) == Success &&
        prop && format == 8) {
        size_t len = (nitems < sizeof(cur_wp_name) - 1) ? (size_t) nitems : sizeof(cur_wp_name) - 1;
        memcpy(cur_wp_name, prop, len);
        cur_wp_name[len] = '\0';
    } else {
        cur_wp_name[0] = '\0';
    }
    if (prop)
        XFree(prop);
}

static int
setting_item_visible(const SettingItem* it) {
    const char* wmode = as_cfg_get(&cfg, "wallpaper.mode", "solid");
    const char* brot = as_cfg_get(&cfg, "wallpaper.builtin_rotate", "off");
    if (strcmp(it->cfg_key, "__wp_next__") == 0)
        return strcmp(wmode, "dir_random") == 0 || strcmp(wmode, "builtin_svg") == 0;
    if (strcmp(it->cfg_key, "wallpaper.builtin_rotate") == 0)
        return strcmp(wmode, "builtin_svg") == 0;
    if (strcmp(it->cfg_key, "wallpaper.path") == 0)
        return strcmp(wmode, "image") == 0 || strcmp(wmode, "dir_random") == 0;
    if (strcmp(it->cfg_key, "wallpaper.color") == 0)
        return strcmp(wmode, "solid") == 0 || strcmp(wmode, "image") == 0;
    if (strcmp(it->cfg_key, "wallpaper.interval_sec") == 0 ||
        strcmp(it->cfg_key, "wallpaper.on_startup") == 0)
        return strcmp(wmode, "dir_random") == 0 ||
               (strcmp(wmode, "builtin_svg") == 0 && strcmp(brot, "off") != 0);

    const char* lmode = as_cfg_get(&cfg, "lock.wallpaper.mode", "follow");
    if (strcmp(it->cfg_key, "lock.wallpaper.path") == 0)
        return strcmp(lmode, "image") == 0 || strcmp(lmode, "dir_random") == 0;
    if (strcmp(it->cfg_key, "lock.wallpaper.color") == 0)
        return strcmp(lmode, "solid") == 0 || strcmp(lmode, "image") == 0;
    return 1;
}

/* Active inline text/path input editor state */
static int edit_active = 0;
static int edit_can_complete = 0;
static int edit_validate_path = 0;
static int edit_token_mode = 0;
static int edit_dyn_kind = 0;
static int edit_slot_idx = -1;
static char edit_key[64] = "";
static char edit_buf[256] = "";
static AsPathCands edit_path;
static int hint_x = 0, hint_y = 0, hint_w = 0;

/* Universal vertical scroll state for sidebar and right content panel */
static int scroll_y = 0, max_scroll = 0, content_bottom = WIN_H - 16;
static int side_scroll_y = 0, side_max_scroll = 0, side_bottom = WIN_H - 8;

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void
clear_edit_cands(void) {
    as_path_clear(&edit_path);
}
static int edit_err = 0;

static int path_exists_expanded(const char* raw) {
    if (!raw || !raw[0])
        return 1; /* empty path is valid (clears path) */
    char exp[512];
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\0')) {
        const char* home = getenv("HOME");
        if (home && home[0])
            snprintf(exp, sizeof(exp), "%s%s", home, raw + 1);
        else
            snprintf(exp, sizeof(exp), "%s", raw);
    } else {
        snprintf(exp, sizeof(exp), "%s", raw);
    }
    struct stat st;
    return stat(exp, &st) == 0;
}

static void scan_cursor_dir(const char* base) {
    DIR* d = opendir(base);
    if (!d)
        return;
    struct dirent* ent;
    while ((ent = readdir(d)) && ncursor_themes < 32) {
        if (ent->d_name[0] == '.')
            continue;
        char cdir[384];
        snprintf(cdir, sizeof(cdir), "%s/%s/cursors", base, ent->d_name);
        struct stat st;
        if (stat(cdir, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;
        int dup = 0;
        for (int i = 0; i < ncursor_themes; i++)
            if (strcmp(cursor_themes[i], ent->d_name) == 0)
                dup = 1;
        if (!dup)
            snprintf(cursor_themes[ncursor_themes++], sizeof(cursor_themes[0]), "%.63s", ent->d_name);
    }
    closedir(d);
}

static void init_cursor_themes(void) {
    ncursor_themes = 0;
    const char* home = getenv("HOME");
    if (home) {
        char p[320];
        snprintf(p, sizeof(p), "%s/.local/share/icons", home);
        scan_cursor_dir(p);
        snprintf(p, sizeof(p), "%s/.icons", home);
        scan_cursor_dir(p);
    }
    scan_cursor_dir("/usr/share/icons");
    if (ncursor_themes == 0)
        snprintf(cursor_themes[ncursor_themes++], sizeof(cursor_themes[0]), "Adwaita");
}

static int
query_sock_cmd(const char* sock, const char* cmd, char* out, size_t cap) {
    if (out && cap > 0)
        out[0] = '\0';
    int fd = as_ipc_connect(sock, 0);
    if (fd < 0)
        return -1;
    char buf[512];
    int rc = -1;
    int n = snprintf(buf, sizeof(buf), "%s\n", cmd);
    if (n > 0 && (size_t) n < sizeof(buf) && as_write_all(fd, buf, (size_t) n) == 0) {
        char resp[AS_IPC_LINE_MAX];
        size_t pos = 0;
        while (pos + 1 < sizeof(resp)) {
            struct pollfd pfd = {.fd = fd, .events = POLLIN};
            int pr = poll(&pfd, 1, 1000);
            if (pr <= 0) {
                if (pr < 0 && errno == EINTR)
                    continue;
                break;
            }
            ssize_t r = read(fd, resp + pos, sizeof(resp) - 1 - pos);
            if (r <= 0) {
                if (r < 0 && errno == EINTR)
                    continue;
                break;
            }
            pos += (size_t) r;
            resp[pos] = '\0';
            if (strchr(resp, '\n'))
                break;
        }
        if (pos > 0) {
            while (pos > 0 && (resp[pos - 1] == '\n' || resp[pos - 1] == '\r'))
                resp[--pos] = '\0';
            if (out && cap > 0)
                snprintf(out, cap, "%s", resp);
            rc = 0;
        }
    }
    close(fd);
    return rc;
}

static void
send_sock_cmd(const char* sock, const char* cmd) {
    query_sock_cmd(sock, cmd, NULL, 0);
}

typedef struct {
    char name[64];
    char state[48];
} SvcLiveInfo;

static SvcLiveInfo svc_live[16];
static int nsvc_live = 0;
static int svc_core_online = 0;

static void
refresh_svc_status(void) {
    nsvc_live = 0;
    svc_core_online = 0;
    char resp[AS_IPC_LINE_MAX];
    if (query_sock_cmd(AS_SOCK_CORE, "svc status", resp, sizeof(resp)) != 0)
        return;
    if (strncmp(resp, "ok ", 3) != 0)
        return;
    svc_core_online = 1;
    char* save = NULL;
    for (char* tok = strtok_r(resp + 3, " ", &save); tok && nsvc_live < 16;
         tok = strtok_r(NULL, " ", &save)) {
        if (strncmp(tok, "attached:", 9) != 0)
            continue;
        char* eq = strchr(tok + 9, '=');
        if (!eq)
            continue;
        *eq = '\0';
        snprintf(svc_live[nsvc_live].name, sizeof(svc_live[nsvc_live].name), "%s", tok + 9);
        snprintf(svc_live[nsvc_live].state, sizeof(svc_live[nsvc_live].state), "%s", eq + 1);
        nsvc_live++;
    }
}

static const char*
find_svc_state(const char* name) {
    if (!svc_core_online)
        return "offline";
    for (int i = 0; i < nsvc_live; i++) {
        if (strcmp(svc_live[i].name, name) == 0)
            return svc_live[i].state;
    }
    return "stopped";
}

static int
write_file_atomic(const char* path, const char* data, size_t len) {
    char tmp[360];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long) getpid());
    FILE* fp = fopen(tmp, "w");
    if (!fp)
        return -1;
    int ok = (len == 0 || fwrite(data, 1, len, fp) == len);
    if (fclose(fp) != 0)
        ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static void
sync_fcitx5_conf(void) {
    const char* home = getenv("HOME");
    if (!home)
        return;
    char dir[256], path[320];
    snprintf(dir, sizeof(dir), "%s/.config/fcitx5/conf", home);
    if (as_ensure_dir(dir, 0700) != 0)
        return;
    snprintf(path, sizeof(path), "%s/classicui.conf", dir);

    const char* ori = as_cfg_get(&cfg, "ime.orientation", "horizontal");
    const char* val = strcmp(ori, "vertical") == 0 ? "True" : "False";

    as_strbuf sb;
    as_sb_init(&sb, 256);
    int replaced = 0;
    FILE* fp = fopen(path, "r");
    if (fp) {
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "Vertical Candidate List=", 24) == 0) {
                if (!replaced) {
                    as_sb_appendf(&sb, "Vertical Candidate List=%s\n", val);
                    replaced = 1;
                }
            } else {
                as_sb_append_cstr(&sb, line);
            }
        }
        fclose(fp);
    }
    if (!replaced) {
        if (sb.len > 0 && sb.data[sb.len - 1] != '\n')
            as_sb_append(&sb, "\n", 1);
        as_sb_appendf(&sb, "Vertical Candidate List=%s\n", val);
    }
    write_file_atomic(path, sb.data, sb.len);
    as_sb_free(&sb);
}

static void
format_desktop_id(const char* name, char* out, size_t cap) {
    size_t len = strlen(name);
    if (len > 8 && strcmp(name + len - 8, ".desktop") == 0)
        snprintf(out, cap, "%s", name);
    else
        snprintf(out, cap, "%s.desktop", name);
}

static void
sync_mimeapps(void) {
    const char* home = getenv("HOME");
    if (!home)
        return;
    char dir[256], path[320];
    snprintf(dir, sizeof(dir), "%s/.config", home);
    if (as_ensure_dir(dir, 0700) != 0)
        return;
    snprintf(path, sizeof(path), "%s/mimeapps.list", dir);

    char browser_id[128], files_id[128];
    format_desktop_id(as_cfg_get(&cfg, "app.browser", "firefox"), browser_id, sizeof(browser_id));
    format_desktop_id(as_cfg_get(&cfg, "app.files", "pcmanfm"), files_id, sizeof(files_id));

    const char* keys[4] = {
        "text/html=",
        "x-scheme-handler/http=",
        "x-scheme-handler/https=",
        "inode/directory="};
    const char* vals[4] = {browser_id, browser_id, browser_id, files_id};
    int seen[4] = {0, 0, 0, 0};

    as_strbuf sb;
    as_sb_init(&sb, 512);
    int in_defaults = 0, saw_defaults = 0;
    FILE* fp = fopen(path, "r");
    if (fp) {
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            if (line[0] == '[') {
                if (in_defaults) {
                    for (int k = 0; k < 4; k++) {
                        if (!seen[k]) {
                            as_sb_appendf(&sb, "%s%s\n", keys[k], vals[k]);
                            seen[k] = 1;
                        }
                    }
                }
                in_defaults = (strncmp(line, "[Default Applications]", 22) == 0);
                if (in_defaults)
                    saw_defaults = 1;
                as_sb_append_cstr(&sb, line);
                continue;
            }
            if (in_defaults) {
                int matched = 0;
                for (int k = 0; k < 4; k++) {
                    size_t kl = strlen(keys[k]);
                    if (strncmp(line, keys[k], kl) == 0) {
                        if (!seen[k]) {
                            as_sb_appendf(&sb, "%s%s\n", keys[k], vals[k]);
                            seen[k] = 1;
                        }
                        matched = 1;
                        break;
                    }
                }
                if (matched)
                    continue;
            }
            as_sb_append_cstr(&sb, line);
        }
        fclose(fp);
    }
    if (!saw_defaults) {
        if (sb.len > 0 && sb.data[sb.len - 1] != '\n')
            as_sb_append(&sb, "\n", 1);
        as_sb_append_cstr(&sb, "[Default Applications]\n");
    }
    for (int k = 0; k < 4; k++) {
        if (!seen[k]) {
            if (sb.len > 0 && sb.data[sb.len - 1] != '\n')
                as_sb_append(&sb, "\n", 1);
            as_sb_appendf(&sb, "%s%s\n", keys[k], vals[k]);
        }
    }
    write_file_atomic(path, sb.data, sb.len);
    as_sb_free(&sb);
}

static void
apply_setting(const char* key, const char* val) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "cfg set %s %s", key, val);
    send_sock_cmd(AS_SOCK_CORE, cmd);

    as_cfg_set(&cfg, key, val);
    if (strcmp(key, "theme.name") == 0) {
        as_cfg_free(&cfg);
        as_cfg_init(&cfg);
        as_theme_load_user(&theme, &cfg);
        as_cfg_set(&cfg, key, val);
    } else {
        as_theme_from_cfg(&theme, &cfg);
    }
    if (strncmp(key, "ime.", 4) == 0)
        sync_fcitx5_conf();
    if (strncmp(key, "app.", 4) == 0)
        sync_mimeapps();
}

static int
parse_kb_spec(const char* spec, unsigned int* out_mod, KeySym* out_sym) {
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

static void
rebuild_kb_groups(void) {
    nkb_groups = 0;
    for (size_t i = 0; i < cfg.count; i++) {
        if (strncmp(cfg.items[i].key, "key.", 4) != 0)
            continue;
        const char* val = cfg.items[i].val;
        if (!val || !val[0] || strcmp(val, "none") == 0)
            continue;
        const char* spec = cfg.items[i].key + 4;
        int idx = -1;
        for (int g = 0; g < nkb_groups; g++) {
            if (strcmp(kb_groups[g].action, val) == 0) {
                idx = g;
                break;
            }
        }
        if (idx < 0) {
            if (nkb_groups >= MAX_KB_GROUPS)
                continue;
            idx = nkb_groups++;
            snprintf(kb_groups[idx].action, sizeof(kb_groups[0].action), "%s", val);
            kb_groups[idx].nkeys = 0;
        }
        if (kb_groups[idx].nkeys < MAX_KB_PER_GROUP) {
            snprintf(kb_groups[idx].keys[kb_groups[idx].nkeys++],
                     sizeof(kb_groups[0].keys[0]), "%s", spec);
        }
    }
}

static const char*
fcitx_im_label(const char* name) {
    for (int i = 0; i < fcitx_st.navail; i++) {
        if (strcmp(fcitx_st.avail[i].name, name) == 0 && fcitx_st.avail[i].label[0])
            return fcitx_st.avail[i].label;
    }
    return name;
}

static int
fcitx_im_is_enabled(const char* name) {
    for (int i = 0; i < fcitx_st.nenabled; i++) {
        if (strcmp(fcitx_st.enabled[i].name, name) == 0)
            return 1;
    }
    return 0;
}

static void
kb_cancel_record(Display* dpy) {
    if (kb_rec_active) {
        XUngrabKeyboard(dpy, CurrentTime);
        kb_rec_active = 0;
    }
    kb_rec_action[0] = '\0';
    kb_rec_conflict[0] = '\0';
    kb_rec_confirm_spec[0] = '\0';
    kb_pending_super_ks = NoSymbol;
}

static void
kb_try_bind(Display* dpy, const char* spec) {
    unsigned int nmod = 0;
    KeySym nsym = NoSymbol;
    if (parse_kb_spec(spec, &nmod, &nsym) != 0)
        return;

    const char* conflict_act = NULL;
    for (size_t i = 0; i < cfg.count; i++) {
        if (strncmp(cfg.items[i].key, "key.", 4) != 0)
            continue;
        const char* val = cfg.items[i].val;
        if (!val || !val[0] || strcmp(val, "none") == 0)
            continue;
        unsigned int m = 0;
        KeySym s = NoSymbol;
        if (parse_kb_spec(cfg.items[i].key + 4, &m, &s) == 0 &&
            m == nmod && s == nsym && strcmp(val, kb_rec_action) != 0) {
            conflict_act = val;
            break;
        }
    }

    if (conflict_act && strcmp(kb_rec_confirm_spec, spec) != 0) {
        snprintf(kb_rec_confirm_spec, sizeof(kb_rec_confirm_spec), "%s", spec);
        snprintf(kb_rec_conflict, sizeof(kb_rec_conflict),
                 "Conflict: %s -> %s (press again to override)", spec, conflict_act);
        return;
    }

    char kkey[128];
    snprintf(kkey, sizeof(kkey), "key.%s", spec);

    /* Unbind any alias/reordered duplicate sharing the same (mod, keysym) */
    char old_keys[8][128];
    int nold = 0;
    for (size_t i = 0; i < cfg.count && nold < 8; i++) {
        if (strncmp(cfg.items[i].key, "key.", 4) != 0)
            continue;
        if (strcmp(cfg.items[i].key, kkey) == 0)
            continue;
        const char* val = cfg.items[i].val;
        if (!val || !val[0] || strcmp(val, "none") == 0)
            continue;
        unsigned int m = 0;
        KeySym s = NoSymbol;
        if (parse_kb_spec(cfg.items[i].key + 4, &m, &s) == 0 &&
            m == nmod && s == nsym) {
            snprintf(old_keys[nold++], sizeof(old_keys[0]), "%s", cfg.items[i].key);
        }
    }
    for (int j = 0; j < nold; j++)
        apply_setting(old_keys[j], "none");

    apply_setting(kkey, kb_rec_action);
    rebuild_kb_groups();
    kb_cancel_record(dpy);
}

static void
ensure_user_config_initialized(void) {
    char udir[256], uconf[320];
    as_user_config_dir(udir, sizeof(udir));
    snprintf(uconf, sizeof(uconf), "%s/dwm-modern.conf", udir);
    if (access(uconf, F_OK) == 0)
        return;

    const char* th = as_cfg_get(&cfg, "theme.name", "gruvbox");
    apply_setting("theme.name", th);
    if (access(uconf, F_OK) != 0) {
        if (as_ensure_dir(udir, 0700) == 0) {
            as_cfg ucfg;
            as_cfg_init(&ucfg);
            as_cfg_set(&ucfg, "theme.name", th);
            as_cfg_save_file(&ucfg, uconf);
            as_cfg_free(&ucfg);
        }
    }
}

static void
render_first_run(as_surface* s) {
    cairo_t* cr = s->cr;
    PangoLayout* lo = s->layout;
    const as_theme* t = &theme;
    nbtns = 0;

    as_cairo_set_rgb(cr, t->bg_canvas);
    cairo_paint(cr);

    int pad = 36;
    int cw = s->w - pad * 2;
    if (cw < 400) cw = 400;

    /* Top 2px semantic accent bar */
    as_cairo_set_rgb(cr, t->accent);
    cairo_rectangle(cr, 0, 0, s->w, 2);
    cairo_fill(cr);

    /* Header */
    as_draw_brand_icon(cr, pad, 24, 28, t->fg_primary, t->brand);
    as_draw_text(cr, lo, t->font_ui, t->font_lg, 1, t->fg_primary,
                 pad + 40, 22, cw - 40, "WELCOME TO DWM-MODERN", NULL, NULL);
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_muted,
                 pad + 40, 44, cw - 40,
                 "Pure C11, 0-Alpha X11 desktop suite — quick start guide", NULL, NULL);

    /* Section 1: Essential keybindings */
    int y = 84;
    int kcard_h = 166;
    as_fill_round_rect(cr, pad, y, cw, kcard_h, 0, t->bg_surface, t->border_subtle, 1.0);
    as_cairo_set_rgb(cr, t->accent);
    cairo_rectangle(cr, pad, y, 2, kcard_h);
    cairo_fill(cr);
    as_draw_text(cr, lo, t->font_ui, t->font_xs, 1, t->accent,
                 pad + 18, y + 14, cw - 36, "ESSENTIAL KEYBINDINGS", NULL, NULL);

    static const char* const kb_left[][2] = {
        {"Alt + Shift + Enter", "Open Terminal (dwm-st)"},
        {"Alt + P  /  Super", "App Launcher"},
        {"Alt + Shift + C", "Close Window"}};
    static const char* const kb_right[][2] = {
        {"Alt + 1..9", "Switch Workspace"},
        {"Alt + Shift + L", "Lock Screen"},
        {"Alt + Shift + Q", "Quit Session"}};

    int col_w = (cw - 56) / 2;
    for (int i = 0; i < 3; i++) {
        int ry = y + 42 + i * 38;
        /* Left column */
        as_fill_round_rect(cr, pad + 18, ry, 168, 28, 0, t->bg_elevated, t->border_strong, 1.0);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_primary,
                     pad + 26, ry + 6, 152, kb_left[i][0], NULL, NULL);
        as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_secondary,
                     pad + 196, ry + 5, col_w - 178, kb_left[i][1], NULL, NULL);

        /* Right column */
        int rx = pad + 18 + col_w + 20;
        as_fill_round_rect(cr, rx, ry, 152, 28, 0, t->bg_elevated, t->border_strong, 1.0);
        as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->fg_primary,
                     rx + 8, ry + 6, 136, kb_right[i][0], NULL, NULL);
        as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_secondary,
                     rx + 162, ry + 5, col_w - 162, kb_right[i][1], NULL, NULL);
    }

    /* Section 2: IME & Configuration */
    y += kcard_h + 18;
    int icard_h = 122;
    as_fill_round_rect(cr, pad, y, cw, icard_h, 0, t->bg_surface, t->border_subtle, 1.0);
    as_cairo_set_rgb(cr, t->brand);
    cairo_rectangle(cr, pad, y, 2, icard_h);
    cairo_fill(cr);
    as_draw_text(cr, lo, t->font_ui, t->font_xs, 1, t->brand,
                 pad + 18, y + 14, cw - 36, "INPUT METHOD & CONFIGURATION", NULL, NULL);

    int ime_on = as_cfg_get_bool(&cfg, "ime.builtin", 1);
    char ime_line[160];
    snprintf(ime_line, sizeof(ime_line), "Managed fcitx5: %s  (%s)",
             ime_on ? "Enabled" : "Disabled",
             fcitx_st.connected ? "Connected via D-Bus" : "Standby (install fcitx5 to enable)");
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_primary,
                 pad + 18, y + 42, cw - 36, ime_line, NULL, NULL);

    as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_secondary,
                 pad + 18, y + 68, cw - 36,
                 "Config file: ~/.config/dwm-modern/dwm-modern.conf", NULL, NULL);
    as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_muted,
                 pad + 18, y + 92, cw - 36,
                 "Changes in dwm-settings are persisted and hot-reloaded across the desktop.", NULL, NULL);

    /* Action buttons */
    int by = s->h - 68;
    int bw_open = 156;
    int bw_start = 156;
    int bx_start = s->w - pad - bw_start;
    int bx_open = bx_start - 12 - bw_open;

    as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_muted,
                 pad, by + 11, bx_open - pad - 16,
                 "Press Enter or Esc to save config and start", NULL, NULL);

    as_fill_round_rect(cr, bx_open, by, bw_open, 36, 0, t->bg_elevated, t->border_strong, 1.0);
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->fg_primary,
                 bx_open + 28, by + 9, bw_open - 32, "Open Settings", NULL, NULL);
    btns[nbtns++] = (BtnRect){bx_open, by, bw_open, 36, -1, 0, 30, 0, 0};

    as_fill_round_rect(cr, bx_start, by, bw_start, 36, 0, t->accent, t->accent, 1.0);
    as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->bg_canvas,
                 bx_start + 30, by + 9, bw_start - 32, "Start Desktop", NULL, NULL);
    btns[nbtns++] = (BtnRect){bx_start, by, bw_start, 36, -1, 0, 31, 0, 0};

    as_surface_present(s);
}

static const char* const bar_mod_keys[10] = {
    "kbd", "scripts", "net", "cpu", "ram", "disk", "tray", "ime", "sysmon", "notify"};
static const char* const bar_mod_labels[10] = {
    "Kbd", "Scripts", "Net", "CPU", "RAM", "Disk", "Tray", "IME", "Sysmon", "Notify"};

static int
bar_mod_enabled(const char* list, const char* mod) {
    if (!list || !mod || !mod[0])
        return 0;
    size_t mlen = strlen(mod);
    const char* p = list;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',')
            p++;
        const char* start = p;
        while (*p && *p != ',')
            p++;
        const char* end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
            end--;
        if ((size_t) (end - start) == mlen && strncmp(start, mod, mlen) == 0)
            return 1;
    }
    return 0;
}

static void
toggle_bar_mod(const char* mod) {
    const char* cur = as_cfg_get(&cfg, "bar.modules.right",
                                 "kbd,scripts,tray,ime,sysmon,notify,clock");
    int present[11] = {0};
    char custom[16][64];
    int ncustom = 0;

    const char* p = cur;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',')
            p++;
        const char* start = p;
        while (*p && *p != ',')
            p++;
        const char* end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
            end--;
        size_t len = (size_t) (end - start);
        if (len == 0 || len >= 64)
            continue;
        char tok[64];
        memcpy(tok, start, len);
        tok[len] = '\0';

        int matched = 0;
        for (int i = 0; i < 10; i++) {
            if (strcmp(tok, bar_mod_keys[i]) == 0) {
                present[i] = 1;
                matched = 1;
                break;
            }
        }
        if (!matched && strcmp(tok, "clock") == 0) {
            present[10] = 1;
            matched = 1;
        }
        if (!matched && ncustom < 16)
            snprintf(custom[ncustom++], sizeof(custom[0]), "%s", tok);
    }

    for (int i = 0; i < 10; i++) {
        if (strcmp(mod, bar_mod_keys[i]) == 0) {
            present[i] = !present[i];
            break;
        }
    }

    char out[512];
    size_t pos = 0;
    out[0] = '\0';
    for (int i = 0; i < 10; i++) {
        if (!present[i])
            continue;
        int n = snprintf(out + pos, sizeof(out) - pos, "%s%s",
                         pos > 0 ? "," : "", bar_mod_keys[i]);
        if (n < 0 || (size_t) n >= sizeof(out) - pos) {
            pos = sizeof(out) - 1;
            break;
        }
        pos += (size_t) n;
    }
    for (int i = 0; i < ncustom && pos < sizeof(out) - 1; i++) {
        int n = snprintf(out + pos, sizeof(out) - pos, "%s%s",
                         pos > 0 ? "," : "", custom[i]);
        if (n < 0 || (size_t) n >= sizeof(out) - pos) {
            pos = sizeof(out) - 1;
            break;
        }
        pos += (size_t) n;
    }
    if (present[10] && pos < sizeof(out) - 1) {
        int n = snprintf(out + pos, sizeof(out) - pos, "%sclock",
                         pos > 0 ? "," : "");
        if (n < 0 || (size_t) n >= sizeof(out) - pos)
            out[sizeof(out) - 1] = '\0';
    }
    apply_setting("bar.modules.right", out);
}

static void
render(as_surface* s) {
    if (first_run_mode) {
        render_first_run(s);
        return;
    }
    cairo_t* cr = s->cr;
    PangoLayout* lo = s->layout;
    const as_theme* t = &theme;
    nbtns = 0;

    /* Base surface */
    as_cairo_set_rgb(cr, t->bg_surface);
    cairo_paint(cr);

    /* Left sidebar */
    as_cairo_set_rgb(cr, t->bg_bar);
    cairo_rectangle(cr, 0, 0, SIDEBAR_W, s->h);
    cairo_fill(cr);

    as_cairo_set_rgb(cr, t->border_subtle);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, SIDEBAR_W + 0.5, 0);
    cairo_line_to(cr, SIDEBAR_W + 0.5, s->h);
    cairo_stroke(cr);

    /* Brand header */
    as_draw_brand_icon(cr, 16, 16, 24, t->fg_primary, t->brand);
    as_draw_text(cr, lo, t->font_ui, t->font_lg, 1, t->fg_primary,
                 48, 16, SIDEBAR_W - 56, "dwm-modern", NULL, NULL);

    /* 7 group nav items (scrollable when window height is small) */
    int side_view_h = s->h - SIDEBAR_Y - 8;
    if (side_view_h < 1) side_view_h = 1;
    side_bottom = SIDEBAR_Y + side_view_h;
    int side_content_h = NUM_GROUPS * 44;
    side_max_scroll = (side_content_h > side_view_h) ? (side_content_h - side_view_h) : 0;
    side_scroll_y = clamp_int(side_scroll_y, 0, side_max_scroll);

    cairo_save(cr);
    cairo_rectangle(cr, 0, SIDEBAR_Y, SIDEBAR_W, side_view_h);
    cairo_clip(cr);
    for (int g = 0; g < NUM_GROUPS; g++) {
        int gy = SIDEBAR_Y + g * 44 - side_scroll_y;
        if (gy + 36 < SIDEBAR_Y || gy > side_bottom)
            continue;
        int sel = (g == active_group);
        as_fill_inner_shape(cr, 12, gy, SIDEBAR_W - 24, 36, t->inner_radius, t->inner_shape,
                            sel ? t->accent_soft : t->bg_bar,
                            sel ? t->accent : t->bg_bar,
                            sel ? 1.0 : 0.0);
        if (sel)
            as_draw_led_accent(cr, 12, gy, 4, 36, t->accent, t->accent_soft, 1);
        as_draw_text(cr, lo, t->font_ui, t->font_md, sel,
                     sel ? t->fg_primary : t->fg_secondary,
                     24, gy + 8, SIDEBAR_W - 44, group_names[g], NULL, NULL);
    }
    cairo_restore(cr);

    if (side_max_scroll > 0) {
        int thumb_h = (side_view_h * side_view_h) / side_content_h;
        if (thumb_h < 24) thumb_h = 24;
        if (thumb_h > side_view_h) thumb_h = side_view_h;
        int track = side_view_h - thumb_h;
        int thumb_y = SIDEBAR_Y + (side_max_scroll > 0 ? (track * side_scroll_y) / side_max_scroll : 0);
        as_cairo_set_rgb(cr, t->accent);
        cairo_rectangle(cr, SIDEBAR_W - 3, thumb_y, 2, thumb_h);
        cairo_fill(cr);
    }

    /* Right panel header */
    int rx = SIDEBAR_W + 24;
    int rw = s->w - rx - 24;
    as_draw_text(cr, lo, t->font_ui, t->font_lg, 1, t->fg_primary,
                 rx, 18, rw, group_names[active_group], NULL, NULL);

    /* Compute scrollable right panel height */
    int view_h = s->h - CONTENT_Y - 16;
    if (view_h < 1) view_h = 1;
    content_bottom = CONTENT_Y + view_h;

    int nrows = 0;
    for (size_t i = 0; i < sizeof(setting_items) / sizeof(setting_items[0]); i++) {
        if (setting_items[i].group == active_group && setting_item_visible(&setting_items[i]))
            nrows++;
    }
    int nscripts = 0;
    if (active_group == GRP_SCRIPTS)
        nscripts = clamp_int(as_cfg_get_int(&cfg, "bar.scripts.count", 0), 0, 8);
    int nsvcs = 0;
    if (active_group == GRP_SERVICES)
        nsvcs = clamp_int(as_cfg_get_int(&cfg, "svc.attached.count", 0), 0, 16);
    int nim_avail = 0;
    if (active_group == GRP_IME && fcitx_st.connected) {
        for (int i = 0; i < fcitx_st.navail; i++) {
            if (!fcitx_im_is_enabled(fcitx_st.avail[i].name))
                nim_avail++;
        }
    }
    int kb_h = 0;
    if (active_group == GRP_KEYS) {
        rebuild_kb_groups();
        kb_h = (kb_rec_active ? 42 : 0) + 6 + nkb_groups * 62;
    }
    int ime_h = 0;
    if (active_group == GRP_IME) {
        if (!fcitx_st.connected)
            ime_h = 46;
        else
            ime_h = 56 + 26 + fcitx_st.nenabled * 40 + 28 + ((nim_avail + 2) / 3) * 34;
    }
    int content_h = 4 + nrows * 48 +
                    (active_group == GRP_BAR ? (24 + 2 * 34) : 0) +
                    (active_group == GRP_SCRIPTS ? (nscripts * (26 + 6 * 48)) : 0) +
                    (active_group == GRP_SERVICES ? (nsvcs * (32 + 4 * 48)) : 0) +
                    kb_h + ime_h + 12;
    max_scroll = (content_h > view_h) ? (content_h - view_h) : 0;
    scroll_y = clamp_int(scroll_y, 0, max_scroll);

    /* Group settings rows inside clipped viewport */
    cairo_save(cr);
    cairo_rectangle(cr, SIDEBAR_W + 1, CONTENT_Y, s->w - SIDEBAR_W - 1, view_h);
    cairo_clip(cr);

    int ry = CONTENT_Y + 4 - scroll_y;
    hint_x = 0;
    hint_y = 0;
    hint_w = 0;
    for (size_t i = 0; i < sizeof(setting_items) / sizeof(setting_items[0]); i++) {
        const SettingItem* it = &setting_items[i];
        if (it->group != active_group || !setting_item_visible(it))
            continue;

        if (ry + 42 < CONTENT_Y || ry > content_bottom) {
            ry += 48;
            continue;
        }

        as_fill_panel(cr, rx, ry, rw, 42, t->bg_elevated, t->border_subtle, 1.0, t->surface_style);
        as_draw_text(cr, lo, t->font_ui, t->font_md, 0, t->fg_primary,
                     rx + 12, ry + 12, rw - 240, it->label, NULL, NULL);

        int bx = rx + rw - 240;
        int by = ry + 6;
        int bw = 228;
        int bh = 30;

        if (it->kind == CtrlPathInput) {
            int editing = (edit_active && edit_dyn_kind == 0 && strcmp(edit_key, it->cfg_key) == 0);
            const char* val = editing ? edit_buf : as_cfg_get(&cfg, it->cfg_key, "");
            char disp[280];
            if (editing)
                snprintf(disp, sizeof(disp), "%s_", val);
            else if (val[0])
                snprintf(disp, sizeof(disp), "%s", val);
            else
                snprintf(disp, sizeof(disp), "(click to type path, Tab)");

            as_rgb brd = editing ? (edit_err ? t->urgent : t->accent) : t->border_strong;
            as_rgb bg = editing ? t->bg_canvas : t->bg_surface;
            as_rgb fg = (editing || val[0]) ? t->fg_primary : t->fg_muted;
            as_fill_inner_shape(cr, bx, by, bw, bh, t->inner_radius, t->inner_shape,
                                bg, brd, 1.0);

            int th = 0;
            as_measure_text(lo, t->font_mono, t->font_xs, 0, "A", NULL, &th);
            as_draw_text_tail(cr, lo, t->font_mono, t->font_xs, 0,
                              (editing && edit_err) ? t->urgent : fg,
                              bx + 6, by + (bh - th) * 0.5, bw - 12, disp, NULL, NULL);
            if (editing && edit_path.has_list && edit_path.n > 0) {
                hint_x = rx;
                hint_y = ry + 42;
                hint_w = rw;
            }
            if (nbtns < 512)
                btns[nbtns++] = (BtnRect){bx, by, bw, bh, (int) i, 0, 0, -1, 0};
        } else if (it->kind == CtrlWallpaperCur) {
            const char* wmode = as_cfg_get(&cfg, "wallpaper.mode", "solid");
            const char* cur = cur_wp_name[0]
                                  ? cur_wp_name
                                  : (strcmp(wmode, "builtin_svg") == 0
                                         ? as_cfg_get(&cfg, "wallpaper.builtin", "peaks")
                                         : "(next)");
            as_fill_inner_shape(cr, bx, by, bw, bh, t->inner_radius, t->inner_shape,
                                t->accent_soft, t->accent, 1.0);
            int tw = 0, th = 0;
            as_measure_text(lo, t->font_mono, t->font_sm, 1, cur, &tw, &th);
            if (tw < bw - 12)
                as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                             bx + (bw - tw) / 2, by + (bh - th) * 0.5, bw - 12, cur, NULL, NULL);
            else
                as_draw_text_tail(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                                  bx + 6, by + (bh - th) * 0.5, bw - 12, cur, NULL, NULL);
            if (nbtns < 512)
                btns[nbtns++] = (BtnRect){bx, by, bw, bh, (int) i, 0, 0, -1, 0};
        } else if (it->kind == CtrlCycle || it->kind == CtrlAction ||
                   it->kind == CtrlCursorTheme) {
            const char* cur = (it->kind == CtrlAction)
                                  ? it->options[0]
                                  : as_cfg_get(&cfg, it->cfg_key, it->options[0]);
            as_fill_inner_shape(cr, bx, by, bw, bh, t->inner_radius, t->inner_shape,
                                it->kind == CtrlAction ? t->accent_soft : t->bg_surface,
                                t->accent, 1.0);
            int tw = 0, th = 0;
            as_measure_text(lo, t->font_mono, t->font_sm, 1, cur, &tw, &th);
            int tx = (tw < bw - 12) ? (bx + (bw - tw) / 2) : (bx + 6);
            as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                         tx, by + (bh - th) * 0.5, bw - 12, cur, NULL, NULL);
            if (nbtns < 512)
                btns[nbtns++] = (BtnRect){bx, by, bw, bh, (int) i, 0, 0, -1, 0};
        } else {
            /* -  [val]  + */
            as_fill_inner_shape(cr, bx, by, 34, bh, t->inner_radius, t->inner_shape,
                                t->bg_surface, t->border_strong, 1.0);
            as_draw_text(cr, lo, t->font_mono, t->font_md, 1, t->fg_primary,
                         bx + 12, by + 5, 0, "-", NULL, NULL);
            if (nbtns < 512)
                btns[nbtns++] = (BtnRect){bx, by, 34, bh, (int) i, -1, 0, -1, 0};

            const char* cur = as_cfg_get(&cfg, it->cfg_key, "0");
            int tw = 0, th = 0;
            as_measure_text(lo, t->font_mono, t->font_sm, 1, cur, &tw, &th);
            as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                         bx + 34 + (bw - 68 - tw) * 0.5, by + (bh - th) * 0.5, 0, cur, NULL, NULL);

            as_fill_inner_shape(cr, bx + bw - 34, by, 34, bh, t->inner_radius, t->inner_shape,
                                t->bg_surface, t->border_strong, 1.0);
            as_draw_text(cr, lo, t->font_mono, t->font_md, 1, t->fg_primary,
                         bx + bw - 22, by + 5, 0, "+", NULL, NULL);
            if (nbtns < 512)
                btns[nbtns++] = (BtnRect){bx + bw - 34, by, 34, bh, (int) i, +1, 0, -1, 0};
        }
        ry += 48;
    }

    /* Right-bar module visibility toggles in Bar & Notify group */
    if (active_group == GRP_BAR) {
        if (ry + 20 >= CONTENT_Y && ry <= content_bottom) {
            as_draw_text(cr, lo, t->font_ui, t->font_xs, 1, t->accent,
                         rx + 4, ry + 4, rw - 8, "BAR MODULES", NULL, NULL);
        }
        ry += 24;
        const char* mlist = as_cfg_get(&cfg, "bar.modules.right",
                                       "kbd,scripts,tray,ime,sysmon,notify,clock");
        int gap = 6;
        int chip_w = (rw - 4 * gap) / 5;
        int chip_h = 28;
        for (int row = 0; row < 2; row++) {
            if (ry + chip_h >= CONTENT_Y && ry <= content_bottom) {
                for (int col = 0; col < 5; col++) {
                    int m = row * 5 + col;
                    int cx = rx + col * (chip_w + gap);
                    int on = bar_mod_enabled(mlist, bar_mod_keys[m]);
                    as_fill_inner_shape(cr, cx, ry, chip_w, chip_h, t->inner_radius,
                                        t->inner_shape, on ? t->accent_soft : t->bg_surface,
                                        on ? t->accent : t->border_subtle, 1.0);
                    int tw = 0, th = 0;
                    as_measure_text(lo, t->font_ui, t->font_sm, on, bar_mod_labels[m], &tw, &th);
                    as_draw_text(cr, lo, t->font_ui, t->font_sm, on,
                                 on ? t->fg_primary : t->fg_muted,
                                 cx + (chip_w - tw) * 0.5, ry + (chip_h - th) * 0.5,
                                 chip_w - 8, bar_mod_labels[m], NULL, NULL);
                    if (nbtns < 512)
                        btns[nbtns++] = (BtnRect){cx, ry, chip_w, chip_h, -1, 0, 9, m, 0};
                }
            }
            ry += 34;
        }
    }

    /* Dynamic Status Script Slots form in Bar Scripts group */
    if (active_group == GRP_SCRIPTS && nscripts > 0) {
        static const char* flabels[6] = {"Cmd", "Dir", "Interval (ms)",
                                         "Click Cmd", "Click Refresh", "Min Size (px)"};
        static const char* fsuffix[6] = {"cmd", "cwd", "interval_ms",
                                         "click", "click_interval_ms", "min_w"};
        static const char* fplace[6] = {"(click to set cmd, Tab)", "(click to set dir, Tab)",
                                        "2000", "(optional click cmd, Tab)", "0", "0"};
        for (int si = 0; si < nscripts; si++) {
            if (ry + 22 >= CONTENT_Y && ry <= content_bottom) {
                char hdr[48];
                snprintf(hdr, sizeof(hdr), "Script #%d", si + 1);
                as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->accent,
                             rx + 4, ry + 4, rw - 68, hdr, NULL, NULL);
                if (nscripts > 1) {
                    int by = ry + 2, bh = 20, bw = 24;
                    int x_dn = rx + rw - bw;
                    int x_up = x_dn - (bw + 4);
                    as_fill_round_rect(cr, x_up, by, bw, bh, 0, t->bg_surface, t->border_strong, 1.0);
                    as_draw_icon(cr, AS_ICON_UP, x_up + 6, by + 4, 12,
                                 si > 0 ? t->fg_primary : t->fg_muted);
                    if (si > 0 && nbtns < 512)
                        btns[nbtns++] = (BtnRect){x_up, by, bw, bh, -1, 0, 6, si, 0};

                    as_fill_round_rect(cr, x_dn, by, bw, bh, 0, t->bg_surface, t->border_strong, 1.0);
                    as_draw_icon(cr, AS_ICON_DOWN, x_dn + 6, by + 4, 12,
                                 si + 1 < nscripts ? t->fg_primary : t->fg_muted);
                    if (si + 1 < nscripts && nbtns < 512)
                        btns[nbtns++] = (BtnRect){x_dn, by, bw, bh, -1, 0, 7, si, 0};
                }
            }
            ry += 26;
            for (int f = 0; f < 6; f++) {
                if (ry + 42 >= CONTENT_Y && ry <= content_bottom) {
                    char key[64];
                    snprintf(key, sizeof(key), "bar.script.%d.%s", si, fsuffix[f]);
                    int bx = rx + rw - 240;
                    int by = ry + 6;
                    int bw = 228;
                    int bh = 30;
                    int dkind = (f == 5) ? 8 : (f + 1);

                    as_fill_round_rect(cr, rx, ry, rw, 42, 0,
                                       t->bg_elevated, t->border_subtle, 1.0);
                    as_draw_text(cr, lo, t->font_ui, t->font_md, 0, t->fg_primary,
                                 rx + 12, ry + 12, rw - 240, flabels[f], NULL, NULL);

                    if (dkind == 8) {
                        int mw = clamp_int(as_cfg_get_int(&cfg, key, 0), 0, 240);
                        char disp_mw[32];
                        if (mw <= 0)
                            snprintf(disp_mw, sizeof(disp_mw), "auto");
                        else
                            snprintf(disp_mw, sizeof(disp_mw), "%d px", mw);
                        as_fill_inner_shape(cr, bx, by, 34, bh, t->inner_radius, t->inner_shape,
                                            t->bg_surface, t->border_strong, 1.0);
                        as_draw_text(cr, lo, t->font_mono, t->font_md, 1, t->fg_primary,
                                     bx + 12, by + 5, 0, "-", NULL, NULL);
                        if (nbtns < 512)
                            btns[nbtns++] = (BtnRect){bx, by, 34, bh, -1, -1, 8, si, 0};

                        int tw = 0, th = 0;
                        as_measure_text(lo, t->font_mono, t->font_sm, 1, disp_mw, &tw, &th);
                        as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                                     bx + 34 + (bw - 68 - tw) * 0.5, by + (bh - th) * 0.5, 0,
                                     disp_mw, NULL, NULL);

                        as_fill_inner_shape(cr, bx + bw - 34, by, 34, bh, t->inner_radius,
                                            t->inner_shape, t->bg_surface, t->border_strong, 1.0);
                        as_draw_text(cr, lo, t->font_mono, t->font_md, 1, t->fg_primary,
                                     bx + bw - 22, by + 5, 0, "+", NULL, NULL);
                        if (nbtns < 512)
                            btns[nbtns++] = (BtnRect){bx + bw - 34, by, 34, bh, -1, +1, 8, si, 0};
                    } else if (dkind == 3 || dkind == 5) {
                        const char* raw = as_cfg_get(&cfg, key, dkind == 3 ? "2000" : "0");
                        char disp_iv[32];
                        if (dkind == 5 && strcmp(raw, "0") == 0)
                            snprintf(disp_iv, sizeof(disp_iv), "manual");
                        else if (dkind == 5)
                            snprintf(disp_iv, sizeof(disp_iv), "%s ms", raw);
                        else
                            snprintf(disp_iv, sizeof(disp_iv), "%s", raw);
                        as_fill_round_rect(cr, bx, by, bw, bh, 0, t->bg_surface, t->accent, 1.0);
                        int tw = 0, th = 0;
                        as_measure_text(lo, t->font_mono, t->font_sm, 1, disp_iv, &tw, &th);
                        int tx = (tw < bw - 12) ? (bx + (bw - tw) / 2) : (bx + 6);
                        as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                                     tx, by + (bh - th) * 0.5, bw - 12, disp_iv, NULL, NULL);
                    } else {
                        int editing = (edit_active && edit_dyn_kind == dkind && edit_slot_idx == si);
                        const char* val = editing ? edit_buf : as_cfg_get(&cfg, key, "");
                        char disp[280];
                        if (editing)
                            snprintf(disp, sizeof(disp), "%s_", val);
                        else if (val[0])
                            snprintf(disp, sizeof(disp), "%s", val);
                        else
                            snprintf(disp, sizeof(disp), "%s", fplace[f]);

                        as_rgb brd = editing ? (edit_err ? t->urgent : t->accent) : t->border_strong;
                        as_rgb bg = editing ? t->bg_canvas : t->bg_surface;
                        as_rgb fg = (editing || val[0]) ? t->fg_primary : t->fg_muted;
                        as_fill_inner_shape(cr, bx, by, bw, bh, t->inner_radius, t->inner_shape,
                                            bg, brd, 1.0);

                        int th = 0;
                        as_measure_text(lo, t->font_mono, t->font_xs, 0, "A", NULL, &th);
                        as_draw_text_tail(cr, lo, t->font_mono, t->font_xs, 0,
                                          (editing && edit_err) ? t->urgent : fg,
                                          bx + 6, by + (bh - th) * 0.5, bw - 12, disp, NULL, NULL);
                        if (editing && edit_can_complete && edit_path.has_list && edit_path.n > 0) {
                            hint_x = rx;
                            hint_y = ry + 42;
                            hint_w = rw;
                        }
                    }
                    if (dkind != 8 && nbtns < 512)
                        btns[nbtns++] = (BtnRect){bx, by, bw, bh, -1, 0, dkind, si, 0};
                }
                ry += 48;
            }
        }
    }

    /* Group 7: Attached Services dynamic cards with live dwm-core status & controls */
    if (active_group == GRP_SERVICES && nsvcs > 0) {
        static const char* slabels[4] = {"Name", "Cmd", "Stop Cmd", "Delay (ms)"};
        static const char* ssuffix[4] = {"name", "cmd", "stop_cmd", "delay_ms"};
        static const char* splace[4] = {"(service name)", "(command to run, Tab)",
                                        "(optional stop cmd, Tab)", "0"};
        static const char* act_labels[3] = {"Start", "Stop", "Restart"};
        for (int si = 0; si < nsvcs; si++) {
            char defname[32], nkey[64];
            snprintf(defname, sizeof(defname), "svc%d", si);
            snprintf(nkey, sizeof(nkey), "svc.attached.%d.name", si);
            const char* sname = as_cfg_get(&cfg, nkey, defname);
            if (!sname[0])
                sname = defname;

            if (ry + 28 >= CONTENT_Y && ry <= content_bottom) {
                char hdr[96];
                snprintf(hdr, sizeof(hdr), "Service #%d  %s", si + 1, sname);
                const char* st = find_svc_state(sname);
                as_rgb scol = t->fg_muted;
                if (strncmp(st, "running:", 8) == 0)
                    scol = t->success;
                else if (strncmp(st, "exited:", 7) == 0)
                    scol = t->urgent;
                else if (strcmp(st, "delayed") == 0 || strcmp(st, "stopping") == 0)
                    scol = t->warning;

                int hdr_max_w = (rw > 360) ? (rw - 280) : 80;
                int hw = 0;
                as_draw_text(cr, lo, t->font_ui, t->font_sm, 1, t->accent,
                             rx + 4, ry + 8, hdr_max_w, hdr, &hw, NULL);
                int st_w = (rx + rw - 196) - (rx + 14 + hw);
                if (st_w > 20) {
                    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, scol,
                                 rx + 14 + hw, ry + 10, st_w, st, NULL, NULL);
                }

                int abw = 58, abh = 22, agap = 6;
                int ax = rx + rw - (abw * 3 + agap * 2);
                int ay = ry + 5;
                for (int a = 0; a < 3; a++) {
                    as_rgb brd = (a == 0) ? t->success : ((a == 1) ? t->urgent : t->accent);
                    as_fill_round_rect(cr, ax, ay, abw, abh, 0, t->bg_surface, brd, 1.0);
                    int tw = 0, th = 0;
                    as_measure_text(lo, t->font_ui, t->font_xs, 1, act_labels[a], &tw, &th);
                    as_draw_text(cr, lo, t->font_ui, t->font_xs, 1, t->fg_primary,
                                 ax + (abw - tw) * 0.5, ay + (abh - th) * 0.5, 0,
                                 act_labels[a], NULL, NULL);
                    if (nbtns < 512)
                        btns[nbtns++] = (BtnRect){ax, ay, abw, abh, -1, 0, 45 + a, si, 0};
                    ax += abw + agap;
                }
            }
            ry += 32;

            for (int f = 0; f < 4; f++) {
                if (ry + 42 >= CONTENT_Y && ry <= content_bottom) {
                    char key[64];
                    snprintf(key, sizeof(key), "svc.attached.%d.%s", si, ssuffix[f]);
                    int bx = rx + rw - 240;
                    int by = ry + 6;
                    int bw = 228;
                    int bh = 30;
                    int dkind = 41 + f;

                    as_fill_round_rect(cr, rx, ry, rw, 42, 0,
                                       t->bg_elevated, t->border_subtle, 1.0);
                    as_draw_text(cr, lo, t->font_ui, t->font_md, 0, t->fg_primary,
                                 rx + 12, ry + 12, rw - 240, slabels[f], NULL, NULL);

                    if (dkind == 44) {
                        const char* cur = as_cfg_get(&cfg, key, "0");
                        as_fill_round_rect(cr, bx, by, bw, bh, 0, t->bg_surface, t->accent, 1.0);
                        int tw = 0, th = 0;
                        as_measure_text(lo, t->font_mono, t->font_sm, 1, cur, &tw, &th);
                        int tx = (tw < bw - 12) ? (bx + (bw - tw) / 2) : (bx + 6);
                        as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->fg_primary,
                                     tx, by + (bh - th) * 0.5, bw - 12, cur, NULL, NULL);
                    } else {
                        int editing = (edit_active && edit_dyn_kind == dkind && edit_slot_idx == si);
                        const char* val = editing ? edit_buf : as_cfg_get(&cfg, key, "");
                        char disp[280];
                        if (editing)
                            snprintf(disp, sizeof(disp), "%s_", val);
                        else if (val[0])
                            snprintf(disp, sizeof(disp), "%s", val);
                        else
                            snprintf(disp, sizeof(disp), "%s", splace[f]);

                        as_rgb brd = editing ? (edit_err ? t->urgent : t->accent) : t->border_strong;
                        as_rgb bg = editing ? t->bg_canvas : t->bg_surface;
                        as_rgb fg = (editing || val[0]) ? t->fg_primary : t->fg_muted;
                        as_fill_inner_shape(cr, bx, by, bw, bh, t->inner_radius, t->inner_shape,
                                            bg, brd, 1.0);

                        int th = 0;
                        as_measure_text(lo, t->font_mono, t->font_xs, 0, "A", NULL, &th);
                        as_draw_text_tail(cr, lo, t->font_mono, t->font_xs, 0,
                                          (editing && edit_err) ? t->urgent : fg,
                                          bx + 6, by + (bh - th) * 0.5, bw - 12, disp, NULL, NULL);
                        if (editing && edit_can_complete && edit_path.has_list && edit_path.n > 0) {
                            hint_x = rx;
                            hint_y = ry + 42;
                            hint_w = rw;
                        }
                    }
                    if (nbtns < 512)
                        btns[nbtns++] = (BtnRect){bx, by, bw, bh, -1, 0, dkind, si, 0};
                }
                ry += 48;
            }
        }
    }

    /* Group 3: Keybindings grouped by action with live capture & conflict warning */
    if (active_group == GRP_KEYS) {
        int ky = ry + 6;
        if (kb_rec_active) {
            int has_conf = kb_rec_conflict[0] != '\0';
            if (ky + 34 >= CONTENT_Y && ky <= content_bottom) {
                as_fill_round_rect(cr, rx, ky, rw, 34, 0,
                                   has_conf ? t->bg_elevated : t->accent_soft,
                                   has_conf ? t->urgent : t->accent, 1.0);
                char msg[320];
                if (has_conf)
                    snprintf(msg, sizeof(msg), "%s  (Esc to cancel)", kb_rec_conflict);
                else
                    snprintf(msg, sizeof(msg), "Press key combo for \"%s\"  (Esc to cancel)", kb_rec_action);
                int mth = 0;
                as_measure_text(lo, t->font_ui, t->font_xs, 1, msg, NULL, &mth);
                as_draw_text(cr, lo, t->font_ui, t->font_xs, 1,
                             has_conf ? t->urgent : t->fg_primary,
                             rx + 12, ky + (34 - mth) * 0.5, rw - 24, msg, NULL, NULL);
            }
            ky += 42;
        }
        for (int g = 0; g < nkb_groups; g++) {
            KbGroup* kg = &kb_groups[g];
            if (ky + 56 >= CONTENT_Y && ky <= content_bottom) {
                as_fill_round_rect(cr, rx, ky, rw, 56, 0, t->bg_elevated, t->border_subtle, 1.0);
                as_draw_text(cr, lo, t->font_mono, t->font_xs, 1, t->fg_primary,
                             rx + 12, ky + 8, rw - 110, kg->action, NULL, NULL);

                int abw = 72, abh = 22;
                int abx = rx + rw - abw - 10, aby = ky + 5;
                as_fill_round_rect(cr, abx, aby, abw, abh, 0, t->accent_soft, t->accent, 1.0);
                int ath = 0, atw = 0;
                as_measure_text(lo, t->font_ui, t->font_xs, 0, "+ Bind", &atw, &ath);
                as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_primary,
                             abx + (abw - atw) * 0.5, aby + (abh - ath) * 0.5, 0, "+ Bind", NULL, NULL);
                if (nbtns < 512)
                    btns[nbtns++] = (BtnRect){abx, aby, abw, abh, -1, 0, 10, g, 0};

                int cx = rx + 12;
                int cy = ky + 30;
                for (int k = 0; k < kg->nkeys; k++) {
                    char chip[80];
                    snprintf(chip, sizeof(chip), "%s  x", kg->keys[k]);
                    int cw = 0, ch = 0;
                    as_measure_text(lo, t->font_mono, t->font_xs, 0, chip, &cw, &ch);
                    int chip_w = cw + 14;
                    if (cx + chip_w > rx + rw - 10)
                        break;
                    as_fill_round_rect(cr, cx, cy, chip_w, 20, 0, t->bg_surface, t->border_strong, 1.0);
                    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->accent,
                                 cx + 7, cy + (20 - ch) * 0.5, 0, chip, NULL, NULL);
                    if (nbtns < 512)
                        btns[nbtns++] = (BtnRect){cx, cy, chip_w, 20, -1, 0, 11, g, k};
                    cx += chip_w + 6;
                }
            }
            ky += 62;
        }
    }

    /* Group 5: Native fcitx5 D-Bus controls */
    if (active_group == GRP_IME) {
        int iy = ry + 6;
        if (!fcitx_st.connected) {
            if (iy + 40 >= CONTENT_Y && iy <= content_bottom) {
                as_fill_round_rect(cr, rx, iy, rw, 40, 0, t->bg_elevated, t->border_subtle, 1.0);
                int th = 0;
                as_measure_text(lo, t->font_ui, t->font_xs, 0, "A", NULL, &th);
                as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_muted,
                             rx + 12, iy + (40 - th) * 0.5, rw - 24,
                             "fcitx5 D-Bus: offline (start fcitx5 to configure IMs and paging hotkeys)",
                             NULL, NULL);
            }
        } else {
            /* Paging hotkeys row */
            if (iy + 42 >= CONTENT_Y && iy <= content_bottom) {
                as_fill_round_rect(cr, rx, iy, rw, 42, 0, t->bg_elevated, t->border_subtle, 1.0);
                int th = 0;
                as_measure_text(lo, t->font_ui, t->font_md, 0, "A", NULL, &th);
                as_draw_text(cr, lo, t->font_ui, t->font_md, 0, t->fg_primary,
                             rx + 14, iy + (42 - th) * 0.5, rw - 230, "Paging Hotkeys", NULL, NULL);
                char ptxt[80];
                snprintf(ptxt, sizeof(ptxt), "%s / %s",
                         fcitx_st.prev_page[0] ? fcitx_st.prev_page : "Up",
                         fcitx_st.next_page[0] ? fcitx_st.next_page : "Down");
                int bx = rx + rw - 190, by = iy + 7, bw = 176, bh = 28;
                as_fill_round_rect(cr, bx, by, bw, bh, 0, t->bg_surface, t->border_strong, 1.0);
                int vtw = 0, vth = 0;
                as_measure_text(lo, t->font_mono, t->font_xs, 0, ptxt, &vtw, &vth);
                as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, t->accent,
                             bx + (bw - vtw) * 0.5, by + (bh - vth) * 0.5, bw - 8, ptxt, NULL, NULL);
                if (nbtns < 512)
                    btns[nbtns++] = (BtnRect){bx, by, bw, bh, -1, 0, 20, 0, 0};
            }
            iy += 52;

            /* Enabled IMs header */
            if (iy + 22 >= CONTENT_Y && iy <= content_bottom) {
                as_draw_text(cr, lo, t->font_ui, t->font_xs, 1, t->accent,
                             rx + 4, iy + 4, rw, "ENABLED INPUT METHODS (ORDER)", NULL, NULL);
            }
            iy += 24;

            for (int i = 0; i < fcitx_st.nenabled; i++) {
                if (iy + 36 >= CONTENT_Y && iy <= content_bottom) {
                    as_fill_round_rect(cr, rx, iy, rw, 36, 0, t->bg_elevated, t->border_subtle, 1.0);
                    char lbl[160];
                    snprintf(lbl, sizeof(lbl), "%d. %s  (%s)", i + 1,
                             fcitx_im_label(fcitx_st.enabled[i].name), fcitx_st.enabled[i].name);
                    int th = 0;
                    as_measure_text(lo, t->font_ui, t->font_sm, 0, lbl, NULL, &th);
                    as_draw_text(cr, lo, t->font_ui, t->font_sm, 0, t->fg_primary,
                                 rx + 12, iy + (36 - th) * 0.5, rw - 140, lbl, NULL, NULL);

                    int by = iy + 6, bh = 24;
                    int x_del = rx + rw - 38;
                    int x_dn = x_del - 40;
                    int x_up = x_dn - 40;
                    as_fill_round_rect(cr, x_up, by, 34, bh, 0, t->bg_surface, t->border_strong, 1.0);
                    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0, i > 0 ? t->fg_primary : t->fg_muted,
                                 x_up + 9, by + 5, 0, "Up", NULL, NULL);
                    if (i > 0 && nbtns < 512)
                        btns[nbtns++] = (BtnRect){x_up, by, 34, bh, -1, 0, 21, i, 0};

                    as_fill_round_rect(cr, x_dn, by, 34, bh, 0, t->bg_surface, t->border_strong, 1.0);
                    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0,
                                 i + 1 < fcitx_st.nenabled ? t->fg_primary : t->fg_muted,
                                 x_dn + 9, by + 5, 0, "Dn", NULL, NULL);
                    if (i + 1 < fcitx_st.nenabled && nbtns < 512)
                        btns[nbtns++] = (BtnRect){x_dn, by, 34, bh, -1, 0, 22, i, 0};

                    as_fill_round_rect(cr, x_del, by, 28, bh, 0, t->bg_surface,
                                       fcitx_st.nenabled > 1 ? t->urgent : t->border_subtle, 1.0);
                    as_draw_text(cr, lo, t->font_mono, t->font_xs, 0,
                                 fcitx_st.nenabled > 1 ? t->urgent : t->fg_muted,
                                 x_del + 10, by + 5, 0, "x", NULL, NULL);
                    if (fcitx_st.nenabled > 1 && nbtns < 512)
                        btns[nbtns++] = (BtnRect){x_del, by, 28, bh, -1, 0, 23, i, 0};
                }
                iy += 40;
            }

            if (iy + 24 >= CONTENT_Y && iy <= content_bottom) {
                as_draw_text(cr, lo, t->font_ui, t->font_xs, 1, t->accent,
                             rx + 4, iy + 6, rw, "ADD INPUT METHOD", NULL, NULL);
            }
            iy += 28;

            int shown = 0;
            int col_w = (rw - 16) / 3;
            for (int i = 0; i < fcitx_st.navail; i++) {
                if (fcitx_im_is_enabled(fcitx_st.avail[i].name))
                    continue;
                int col = shown % 3;
                int cx = rx + col * (col_w + 8);
                int cy = iy + (shown / 3) * 34;
                if (cy + 28 >= CONTENT_Y && cy <= content_bottom) {
                    as_fill_round_rect(cr, cx, cy, col_w, 28, 0, t->bg_elevated, t->border_subtle, 1.0);
                    char albl[80];
                    snprintf(albl, sizeof(albl), "+ %s", fcitx_st.avail[i].label);
                    int th = 0;
                    as_measure_text(lo, t->font_ui, t->font_xs, 0, albl, NULL, &th);
                    as_draw_text(cr, lo, t->font_ui, t->font_xs, 0, t->fg_secondary,
                                 cx + 8, cy + (28 - th) * 0.5, col_w - 14, albl, NULL, NULL);
                    if (nbtns < 512)
                        btns[nbtns++] = (BtnRect){cx, cy, col_w, 28, -1, 0, 24, i, 0};
                }
                shown++;
            }
        }
    }
    cairo_restore(cr);

    /* Thin 2px scrollbar for right content panel when overflowing */
    if (max_scroll > 0) {
        int thumb_h = (view_h * view_h) / content_h;
        if (thumb_h < 24) thumb_h = 24;
        if (thumb_h > view_h) thumb_h = view_h;
        int track = view_h - thumb_h;
        int thumb_y = CONTENT_Y + (max_scroll > 0 ? (track * scroll_y) / max_scroll : 0);
        as_cairo_set_rgb(cr, t->accent);
        cairo_rectangle(cr, s->w - 6, thumb_y, 2, thumb_h);
        cairo_fill(cr);
    }

    /* Floating horizontal path candidates bar under active path input */
    if (hint_w > 0 && edit_path.has_list && edit_path.n > 0) {
        as_fill_round_rect(cr, hint_x, hint_y, hint_w, 26, 0, t->bg_canvas, t->accent, 1.0);
        int widths[AS_PATH_MAX_CAND];
        char lbl[288];
        int tw = 0;
        for (int i = 0; i < edit_path.n; i++) {
            snprintf(lbl, sizeof(lbl), "%s%s", edit_path.entries[i].name,
                     edit_path.entries[i].is_dir ? "/" : "");
            as_measure_text(lo, t->font_mono, t->font_xs, 0, lbl, &tw, NULL);
            widths[i] = tw;
        }
        int avail = hint_w - 16;
        int start = as_path_window_start(&edit_path, widths, avail, 10);
        int th = 0;
        as_measure_text(lo, t->font_mono, t->font_xs, 0, "A", NULL, &th);
        double x = hint_x + 8;
        double limit = hint_x + hint_w - 8;
        for (int i = start; i < edit_path.n; i++) {
            snprintf(lbl, sizeof(lbl), "%s%s", edit_path.entries[i].name,
                     edit_path.entries[i].is_dir ? "/" : "");
            int w = widths[i];
            if (x + w > limit)
                break;
            int is_sel = (i == edit_path.sel);
            if (is_sel)
                as_fill_round_rect(cr, x - 3, hint_y + 3, w + 6, 20, 0,
                                   t->accent_soft, t->accent, 1.0);
            as_draw_text(cr, lo, t->font_mono, t->font_xs, 0,
                         is_sel ? t->fg_primary : t->brand,
                         x, hint_y + (26 - th) * 0.5, 0, lbl, NULL, NULL);
            x += w + 10;
        }
    }

    as_surface_present(s);
}

static void
swap_script_slots(int a, int b) {
    static const char* fields[6] = {"cmd", "cwd", "interval_ms", "click", "click_interval_ms", "min_w"};
    for (int i = 0; i < 6; i++) {
        char ka[64], kb[64];
        char va[256], vb[256];
        snprintf(ka, sizeof(ka), "bar.script.%d.%s", a, fields[i]);
        snprintf(kb, sizeof(kb), "bar.script.%d.%s", b, fields[i]);
        snprintf(va, sizeof(va), "%s", as_cfg_get(&cfg, ka, ""));
        snprintf(vb, sizeof(vb), "%s", as_cfg_get(&cfg, kb, ""));
        if (strcmp(va, vb) == 0)
            continue;
        apply_setting(ka, vb);
        apply_setting(kb, va);
    }
}

static void
handle_click(Display* dpy, Window win, int x, int y) {
    if (first_run_mode) {
        for (int i = 0; i < nbtns; i++) {
            BtnRect* b = &btns[i];
            if (x < b->x || x > b->x + b->w || y < b->y || y > b->y + b->h)
                continue;
            if (b->dyn_kind == 30) {
                ensure_user_config_initialized();
                first_run_mode = 0;
                return;
            }
            if (b->dyn_kind == 31) {
                ensure_user_config_initialized();
                app_running = 0;
                return;
            }
        }
        return;
    }
    if (edit_active && edit_path.has_list && edit_path.n > 0 &&
        x >= hint_x && x < hint_x + hint_w && y >= hint_y && y < hint_y + 26)
        return;
    if (x < SIDEBAR_W) {
        if (y < SIDEBAR_Y || y > side_bottom)
            return;
        for (int g = 0; g < NUM_GROUPS; g++) {
            int gy = SIDEBAR_Y + g * 44 - side_scroll_y;
            if (y >= gy && y <= gy + 36) {
                kb_cancel_record(dpy);
                active_group = g;
                scroll_y = 0;
                edit_active = 0;
                edit_err = 0;
                clear_edit_cands();
                if (g == GRP_IME)
                    fcitx_dbus_load(&fcitx_st);
                else if (g == GRP_SERVICES)
                    refresh_svc_status();
                return;
            }
        }
        return;
    }

    if (y < CONTENT_Y || y > content_bottom)
        return;

    for (int i = 0; i < nbtns; i++) {
        BtnRect* b = &btns[i];
        if (x < b->x || x > b->x + b->w || y < b->y || y > b->y + b->h)
            continue;
        if (b->dyn_kind == 10) {
            if (b->slot_idx >= 0 && b->slot_idx < nkb_groups) {
                kb_cancel_record(dpy);
                if (XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess) {
                    kb_rec_active = 1;
                    snprintf(kb_rec_action, sizeof(kb_rec_action), "%s", kb_groups[b->slot_idx].action);
                }
            }
            return;
        }
        if (b->dyn_kind == 11) {
            if (b->slot_idx >= 0 && b->slot_idx < nkb_groups &&
                b->sub_idx >= 0 && b->sub_idx < kb_groups[b->slot_idx].nkeys) {
                char kkey[128];
                snprintf(kkey, sizeof(kkey), "key.%s", kb_groups[b->slot_idx].keys[b->sub_idx]);
                apply_setting(kkey, "none");
                rebuild_kb_groups();
            }
            return;
        }
        if (b->dyn_kind == 20 && fcitx_st.connected) {
            int next = 0;
            for (int k = 0; k < 4; k++) {
                if (strcmp(fcitx_st.prev_page, ime_page_presets[k][0]) == 0 &&
                    strcmp(fcitx_st.next_page, ime_page_presets[k][1]) == 0) {
                    next = (k + 1) % 4;
                    break;
                }
            }
            fcitx_dbus_set_global(0, ime_page_presets[next][0], ime_page_presets[next][1]);
            fcitx_dbus_load(&fcitx_st);
            return;
        }
        if (b->dyn_kind == 21 && fcitx_st.connected && b->slot_idx > 0 && b->slot_idx < fcitx_st.nenabled) {
            FcitxImItem tmp = fcitx_st.enabled[b->slot_idx - 1];
            fcitx_st.enabled[b->slot_idx - 1] = fcitx_st.enabled[b->slot_idx];
            fcitx_st.enabled[b->slot_idx] = tmp;
            fcitx_dbus_set_group_ims(&fcitx_st);
            fcitx_dbus_load(&fcitx_st);
            return;
        }
        if (b->dyn_kind == 22 && fcitx_st.connected && b->slot_idx >= 0 && b->slot_idx + 1 < fcitx_st.nenabled) {
            FcitxImItem tmp = fcitx_st.enabled[b->slot_idx + 1];
            fcitx_st.enabled[b->slot_idx + 1] = fcitx_st.enabled[b->slot_idx];
            fcitx_st.enabled[b->slot_idx] = tmp;
            fcitx_dbus_set_group_ims(&fcitx_st);
            fcitx_dbus_load(&fcitx_st);
            return;
        }
        if (b->dyn_kind == 23 && fcitx_st.connected && fcitx_st.nenabled > 1 &&
            b->slot_idx >= 0 && b->slot_idx < fcitx_st.nenabled) {
            for (int k = b->slot_idx; k + 1 < fcitx_st.nenabled; k++)
                fcitx_st.enabled[k] = fcitx_st.enabled[k + 1];
            fcitx_st.nenabled--;
            fcitx_dbus_set_group_ims(&fcitx_st);
            fcitx_dbus_load(&fcitx_st);
            return;
        }
        if (b->dyn_kind == 24 && fcitx_st.connected && fcitx_st.nenabled < FCITX_MAX_ENABLED &&
            b->slot_idx >= 0 && b->slot_idx < fcitx_st.navail) {
            memcpy(fcitx_st.enabled[fcitx_st.nenabled].name,
                   fcitx_st.avail[b->slot_idx].name,
                   sizeof(fcitx_st.enabled[0].name));
            fcitx_st.enabled[fcitx_st.nenabled].name[sizeof(fcitx_st.enabled[0].name) - 1] = '\0';
            fcitx_st.enabled[fcitx_st.nenabled].layout[0] = '\0';
            fcitx_st.nenabled++;
            fcitx_dbus_set_group_ims(&fcitx_st);
            fcitx_dbus_load(&fcitx_st);
            return;
        }
        if (b->dyn_kind >= 45 && b->dyn_kind <= 47) {
            static const char* verbs[3] = {"start", "stop", "restart"};
            char defname[32], nkey[64], cmd[160];
            snprintf(defname, sizeof(defname), "svc%d", b->slot_idx);
            snprintf(nkey, sizeof(nkey), "svc.attached.%d.name", b->slot_idx);
            const char* sname = as_cfg_get(&cfg, nkey, defname);
            if (!sname[0])
                sname = defname;
            snprintf(cmd, sizeof(cmd), "svc %s %s", verbs[b->dyn_kind - 45], sname);
            send_sock_cmd(AS_SOCK_CORE, cmd);
            refresh_svc_status();
            return;
        }
        if (b->dyn_kind >= 41 && b->dyn_kind <= 44) {
            static const char* ssuffix[4] = {"name", "cmd", "stop_cmd", "delay_ms"};
            char key[64];
            snprintf(key, sizeof(key), "svc.attached.%d.%s", b->slot_idx, ssuffix[b->dyn_kind - 41]);
            if (b->dyn_kind == 44) {
                static const char* tiers[6] = {"0", "500", "1000", "2000", "5000", "10000"};
                const char* cur = as_cfg_get(&cfg, key, "0");
                int next = 0;
                for (int k = 0; k < 6; k++) {
                    if (strcmp(cur, tiers[k]) == 0) {
                        next = (k + 1) % 6;
                        break;
                    }
                }
                edit_active = 0;
                edit_err = 0;
                clear_edit_cands();
                apply_setting(key, tiers[next]);
                refresh_svc_status();
                return;
            }
            edit_active = 1;
            edit_dyn_kind = b->dyn_kind;
            edit_slot_idx = b->slot_idx;
            edit_can_complete = (b->dyn_kind != 41);
            edit_validate_path = 0;
            edit_token_mode = (b->dyn_kind != 41);
            edit_err = 0;
            clear_edit_cands();
            snprintf(edit_key, sizeof(edit_key), "%s", key);
            snprintf(edit_buf, sizeof(edit_buf), "%s", as_cfg_get(&cfg, key, ""));
            return;
        }
        if (b->dyn_kind == 9 && b->slot_idx >= 0 && b->slot_idx < 10) {
            edit_active = 0;
            edit_err = 0;
            clear_edit_cands();
            toggle_bar_mod(bar_mod_keys[b->slot_idx]);
            return;
        }
        if (b->dyn_kind == 6 || b->dyn_kind == 7) {
            int nscripts = clamp_int(as_cfg_get_int(&cfg, "bar.scripts.count", 0), 0, 8);
            int target = (b->dyn_kind == 6) ? (b->slot_idx - 1) : (b->slot_idx + 1);
            if (b->slot_idx >= 0 && b->slot_idx < nscripts && target >= 0 && target < nscripts) {
                edit_active = 0;
                edit_err = 0;
                clear_edit_cands();
                swap_script_slots(b->slot_idx, target);
            }
            return;
        }
        if (b->dyn_kind == 8) {
            char key[64], vbuf[32];
            snprintf(key, sizeof(key), "bar.script.%d.min_w", b->slot_idx);
            int cur = clamp_int(as_cfg_get_int(&cfg, key, 0), 0, 240);
            int next = clamp_int(cur + b->dir * 8, 0, 240);
            edit_active = 0;
            edit_err = 0;
            clear_edit_cands();
            snprintf(vbuf, sizeof(vbuf), "%d", next);
            apply_setting(key, vbuf);
            return;
        }
        if (b->dyn_kind >= 1 && b->dyn_kind <= 5) {
            static const char* fsuffix[5] = {"cmd", "cwd", "interval_ms", "click", "click_interval_ms"};
            char key[64];
            snprintf(key, sizeof(key), "bar.script.%d.%s", b->slot_idx, fsuffix[b->dyn_kind - 1]);
            if (b->dyn_kind == 3 || b->dyn_kind == 5) {
                static const char* tiers_cmd[6] = {"500", "1000", "2000", "3000", "4000", "5000"};
                static const char* tiers_clk[6] = {"0", "1000", "2000", "5000", "10000", "30000"};
                const char* const* tiers = (b->dyn_kind == 3) ? tiers_cmd : tiers_clk;
                const char* cur = as_cfg_get(&cfg, key, b->dyn_kind == 3 ? "2000" : "0");
                int next = 0;
                for (int k = 0; k < 6; k++) {
                    if (strcmp(cur, tiers[k]) == 0) {
                        next = (k + 1) % 6;
                        break;
                    }
                }
                edit_active = 0;
                edit_err = 0;
                clear_edit_cands();
                apply_setting(key, tiers[next]);
                return;
            }
            edit_active = 1;
            edit_dyn_kind = b->dyn_kind;
            edit_slot_idx = b->slot_idx;
            edit_can_complete = 1;
            edit_validate_path = (b->dyn_kind == 2);
            edit_token_mode = (b->dyn_kind != 2);
            edit_err = 0;
            clear_edit_cands();
            snprintf(edit_key, sizeof(edit_key), "%s", key);
            snprintf(edit_buf, sizeof(edit_buf), "%s", as_cfg_get(&cfg, key, ""));
            return;
        }
        const SettingItem* it = &setting_items[b->item_idx];
        if (it->kind == CtrlPathInput) {
            edit_active = 1;
            edit_dyn_kind = 0;
            edit_slot_idx = -1;
            edit_can_complete = 1;
            edit_validate_path = 1;
            edit_token_mode = 0;
            edit_err = 0;
            clear_edit_cands();
            snprintf(edit_key, sizeof(edit_key), "%s", it->cfg_key);
            snprintf(edit_buf, sizeof(edit_buf), "%s", as_cfg_get(&cfg, it->cfg_key, ""));
            return;
        }
        edit_active = 0;
        edit_err = 0;
        clear_edit_cands();
        if (it->kind == CtrlWallpaperCur) {
            const char* wmode = as_cfg_get(&cfg, "wallpaper.mode", "solid");
            if (strcmp(wmode, "builtin_svg") == 0) {
                const char* brot = as_cfg_get(&cfg, "wallpaper.builtin_rotate", "off");
                if (strcmp(brot, "off") == 0) {
                    int idx = as_wp_preset_from_name(as_cfg_get(&cfg, "wallpaper.builtin", "peaks"));
                    if (idx < 0)
                        idx = 0;
                    idx = (idx + 1) % AS_WP_COUNT;
                    apply_setting("wallpaper.builtin", as_wp_preset_name((as_wp_preset) idx));
                } else {
                    send_sock_cmd(AS_SOCK_CORE, "cfg reload");
                }
            } else {
                send_sock_cmd(AS_SOCK_CORE, "cfg reload");
            }
            return;
        }
        if (it->kind == CtrlAction) {
            if (strcmp(it->cfg_key, "__reload__") == 0)
                send_sock_cmd(AS_SOCK_CORE, "cfg reload");
            else if (strcmp(it->cfg_key, "__clear_clip__") == 0)
                send_sock_cmd(AS_SOCK_CLIP, "CLEAR");
            else if (strcmp(it->cfg_key, "__svc_refresh__") == 0)
                refresh_svc_status();
            return;
        }
        if (it->kind == CtrlCursorTheme && ncursor_themes > 0) {
            const char* cur = as_cfg_get(&cfg, it->cfg_key, cursor_themes[0]);
            int next = 0;
            for (int k = 0; k < ncursor_themes; k++) {
                if (strcmp(cur, cursor_themes[k]) == 0) {
                    next = (k + 1) % ncursor_themes;
                    break;
                }
            }
            apply_setting(it->cfg_key, cursor_themes[next]);
            return;
        }
        if (it->kind == CtrlCycle) {
            const char* cur = as_cfg_get(&cfg, it->cfg_key, it->options[0]);
            int next = 0;
            for (int k = 0; k < it->noptions; k++) {
                if (strcmp(cur, it->options[k]) == 0) {
                    next = (k + 1) % it->noptions;
                    break;
                }
            }
            apply_setting(it->cfg_key, it->options[next]);
            return;
        }
        if (it->kind == CtrlStepInt) {
            int v = as_cfg_get_int(&cfg, it->cfg_key, it->imin) + b->dir * it->istep;
            if (v < it->imin) v = it->imin;
            if (v > it->imax) v = it->imax;
            char buf[32];
            snprintf(buf, sizeof(buf), "%d", v);
            apply_setting(it->cfg_key, buf);
            if (strcmp(it->cfg_key, "ime.page_size") == 0 && fcitx_st.connected) {
                fcitx_dbus_set_global(v, NULL, NULL);
                fcitx_dbus_load(&fcitx_st);
            } else if (strcmp(it->cfg_key, "svc.attached.count") == 0) {
                refresh_svc_status();
            }
            return;
        }
        if (it->kind == CtrlStepFloat) {
            double v = as_cfg_get_double(&cfg, it->cfg_key, 0.42) + b->dir * it->fstep;
            if (v < it->fmin) v = it->fmin;
            if (v > it->fmax) v = it->fmax;
            char buf[32];
            snprintf(buf, sizeof(buf), "%.2f", v);
            apply_setting(it->cfg_key, buf);
            return;
        }
    }
}

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) {
            puts("dwm-settings-0.2.0");
            return EXIT_SUCCESS;
        } else if (strcmp(argv[i], "--first-run") == 0) {
            first_run_mode = 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            puts("usage: dwm-settings [--first-run] [-v]");
            return EXIT_SUCCESS;
        } else {
            fprintf(stderr, "usage: dwm-settings [--first-run] [-v]\n");
            return EXIT_FAILURE;
        }
    }

    Display* dpy = XOpenDisplay(NULL);
    if (!dpy)
        as_die("dwm-settings", "cannot open X display");
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);

    as_cfg_init(&cfg);
    as_theme_load_user(&theme, &cfg);
    init_cursor_themes();
    fcitx_dbus_load(&fcitx_st);

    XSetWindowAttributes swa;
    swa.background_pixel = theme.bg_surface.pixel;
    swa.event_mask = ExposureMask | ButtonPressMask | KeyPressMask | KeyReleaseMask |
                     FocusChangeMask | StructureNotifyMask;
    Window win = XCreateWindow(dpy, root, 100, 100, WIN_W, WIN_H, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWBackPixel | CWEventMask, &swa);

    XClassHint ch = {"dwm-settings", "dwm-settings"};
    XSetClassHint(dpy, win, &ch);
    XStoreName(dpy, win, "dwm-modern Settings");

    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);

    atom_wp_name = XInternAtom(dpy, "_DWM_MODERN_WALLPAPER", False);
    XSelectInput(dpy, root, PropertyChangeMask);
    refresh_wp_name(dpy, root);

    as_surface surf;
    as_surface_init(&surf, dpy, screen, win, WIN_W, WIN_H);
    XMapRaised(dpy, win);

    app_running = 1;
    int dirty = 1;
    while (app_running) {
        if (dirty) {
            render(&surf);
            XFlush(dpy);
            dirty = 0;
        }
        XEvent ev;
        XNextEvent(dpy, &ev);
        switch (ev.type) {
        case PropertyNotify:
            if (ev.xproperty.window == root && ev.xproperty.atom == atom_wp_name) {
                refresh_wp_name(dpy, root);
                dirty = 1;
            }
            break;
        case Expose:
            if (ev.xexpose.count == 0)
                dirty = 1;
            break;
        case ConfigureNotify:
            if (ev.xconfigure.width != surf.w || ev.xconfigure.height != surf.h) {
                as_surface_resize(&surf, ev.xconfigure.width, ev.xconfigure.height);
                dirty = 1;
            }
            break;
        case FocusOut:
            if (kb_rec_active) {
                kb_cancel_record(dpy);
                dirty = 1;
            }
            break;
        case ButtonPress:
            if (ev.xbutton.button == Button1) {
                handle_click(dpy, win, ev.xbutton.x, ev.xbutton.y);
                dirty = 1;
            } else if (ev.xbutton.button == Button4 || ev.xbutton.button == Button5) {
                int dir = (ev.xbutton.button == Button4) ? -1 : 1;
                if (ev.xbutton.x < SIDEBAR_W)
                    side_scroll_y = clamp_int(side_scroll_y + dir * 36, 0, side_max_scroll);
                else
                    scroll_y = clamp_int(scroll_y + dir * 48, 0, max_scroll);
                dirty = 1;
            }
            break;
        case KeyRelease: {
            if (kb_rec_active && kb_pending_super_ks != NoSymbol) {
                KeySym ks = XkbKeycodeToKeysym(dpy, (KeyCode) ev.xkey.keycode, 0, 0);
                if (ks == kb_pending_super_ks) {
                    const char* sname = XKeysymToString(ks);
                    if (sname && sname[0])
                        kb_try_bind(dpy, sname);
                    dirty = 1;
                }
            }
            break;
        }
        case KeyPress: {
            if (kb_rec_active) {
                KeySym ks = XkbKeycodeToKeysym(dpy, (KeyCode) ev.xkey.keycode, 0, 0);
                unsigned int st = ev.xkey.state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask);
                if ((ks == XK_Super_L || ks == XK_Super_R) && st == 0) {
                    kb_pending_super_ks = ks;
                    break;
                }
                kb_pending_super_ks = NoSymbol;
                if (ks == XK_Escape && st == 0) {
                    kb_cancel_record(dpy);
                    dirty = 1;
                    break;
                }
                if (ks == XK_Shift_L || ks == XK_Shift_R ||
                    ks == XK_Control_L || ks == XK_Control_R ||
                    ks == XK_Alt_L || ks == XK_Alt_R ||
                    ks == XK_Super_L || ks == XK_Super_R ||
                    ks == XK_Meta_L || ks == XK_Meta_R ||
                    ks == XK_ISO_Level3_Shift || ks == NoSymbol)
                    break;
                const char* sname = XKeysymToString(ks);
                if (!sname || !sname[0])
                    break;
                char spec[128];
                size_t pos = 0;
                spec[0] = '\0';
                if (st & Mod4Mask) pos += (size_t) snprintf(spec + pos, sizeof(spec) - pos, "Mod4+");
                if (st & Mod1Mask) pos += (size_t) snprintf(spec + pos, sizeof(spec) - pos, "Mod1+");
                if (st & ControlMask) pos += (size_t) snprintf(spec + pos, sizeof(spec) - pos, "Control+");
                if (st & ShiftMask) pos += (size_t) snprintf(spec + pos, sizeof(spec) - pos, "Shift+");
                snprintf(spec + pos, sizeof(spec) - pos, "%s", sname);
                kb_try_bind(dpy, spec);
                dirty = 1;
                break;
            }
            char kbuf[32] = "";
            KeySym ks = NoSymbol;
            int n = XLookupString(&ev.xkey, kbuf, sizeof(kbuf) - 1, &ks, NULL);
            kbuf[n] = '\0';

            if (edit_active) {
                size_t len = strlen(edit_buf);
                if (ks == XK_Escape) {
                    edit_active = 0;
                    edit_err = 0;
                    clear_edit_cands();
                } else if (ks == XK_Return || ks == XK_KP_Enter) {
                    if (!edit_validate_path || path_exists_expanded(edit_buf)) {
                        apply_setting(edit_key, edit_buf);
                        if (strncmp(edit_key, "svc.attached.", 13) == 0)
                            refresh_svc_status();
                        edit_active = 0;
                        edit_err = 0;
                        clear_edit_cands();
                    } else {
                        edit_err = 1;
                    }
                } else if (ks == XK_Tab && edit_can_complete) {
                    if (edit_token_mode) {
                        const char* sp = strrchr(edit_buf, ' ');
                        size_t prefix_len = sp ? (size_t) (sp - edit_buf + 1) : 0;
                        char out_tok[256];
                        as_path_tab(edit_buf + prefix_len, out_tok, sizeof(out_tok), &edit_path);
                        if (prefix_len < sizeof(edit_buf) - 1) {
                            size_t rem = sizeof(edit_buf) - 1 - prefix_len;
                            size_t tlen = strlen(out_tok);
                            if (tlen > rem) tlen = rem;
                            memcpy(edit_buf + prefix_len, out_tok, tlen);
                            edit_buf[prefix_len + tlen] = '\0';
                        }
                    } else {
                        char out_path[256];
                        as_path_tab(edit_buf, out_path, sizeof(out_path), &edit_path);
                        snprintf(edit_buf, sizeof(edit_buf), "%s", out_path);
                    }
                    edit_err = 0;
                } else if ((ks == XK_Left || ks == XK_Right) && edit_can_complete &&
                           edit_path.has_list && edit_path.n > 0) {
                    as_path_select(&edit_path, ks == XK_Right ? 1 : -1);
                    edit_err = 0;
                } else if (ks == XK_BackSpace) {
                    if (len > 0)
                        edit_buf[len - 1] = '\0';
                    edit_err = 0;
                    clear_edit_cands();
                } else if (ks == XK_u && (ev.xkey.state & ControlMask)) {
                    edit_buf[0] = '\0';
                    edit_err = 0;
                    clear_edit_cands();
                } else if (n > 0 && (unsigned char) kbuf[0] >= 0x20 &&
                           (unsigned char) kbuf[0] < 0x7f &&
                           !(edit_dyn_kind == 41 && kbuf[0] == ' ') &&
                           len + (size_t) n < sizeof(edit_buf) - 1) {
                    memcpy(edit_buf + len, kbuf, (size_t) n);
                    edit_buf[len + (size_t) n] = '\0';
                    edit_err = 0;
                    clear_edit_cands();
                }
                dirty = 1;
                break;
            }

            if (first_run_mode) {
                if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_Escape || ks == XK_q) {
                    ensure_user_config_initialized();
                    app_running = 0;
                }
                break;
            }

            if (ks == XK_Escape || ks == XK_q) {
                app_running = 0;
            } else if (ks == XK_Down || ks == XK_j) {
                scroll_y = clamp_int(scroll_y + 48, 0, max_scroll);
                dirty = 1;
            } else if (ks == XK_Up || ks == XK_k) {
                scroll_y = clamp_int(scroll_y - 48, 0, max_scroll);
                dirty = 1;
            } else if (ks == XK_Page_Down) {
                int step = surf.h - 100;
                if (step < 48) step = 48;
                scroll_y = clamp_int(scroll_y + step, 0, max_scroll);
                dirty = 1;
            } else if (ks == XK_Page_Up) {
                int step = surf.h - 100;
                if (step < 48) step = 48;
                scroll_y = clamp_int(scroll_y - step, 0, max_scroll);
                dirty = 1;
            } else if (ks == XK_Home) {
                scroll_y = 0;
                dirty = 1;
            } else if (ks == XK_End) {
                scroll_y = max_scroll;
                dirty = 1;
            }
            break;
        }
        case ClientMessage:
            if ((Atom) ev.xclient.data.l[0] == wm_delete) {
                if (first_run_mode)
                    ensure_user_config_initialized();
                app_running = 0;
            }
            break;
        }
    }

    kb_cancel_record(dpy);
    as_surface_destroy(&surf);
    XDestroyWindow(dpy, win);
    as_cfg_free(&cfg);
    XCloseDisplay(dpy);
    return EXIT_SUCCESS;
}
