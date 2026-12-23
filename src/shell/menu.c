/* dwm-shell/menu.c - Sharp 0-Alpha Win7-style dual-pane whitelist launcher (top-left anchored),
 * compact clipboard popup, full PATH run mode, and pipe mode with reliable keyboard/pointer grabs. */
#include "shell/shell.h"
#include "shell/page.h"
#include "common/eval.h"
#include "common/ipc.h"
#include "common/util.h"
#include "ui/surface.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <X11/Xutil.h>
#include <X11/keysym.h>

#define MAX_MENU_ITEMS 2048
#define MAX_WHITELIST 256
#define MAX_PIPE_MEM_BYTES (4 * 1024 * 1024)
#define ROW_H 26
#define INPUT_H 30
#define RIGHT_PANE_W 156
#define MAX_MATCH_SPANS 64
#define MAX_INLINE_HITS 8

typedef struct {
    char tag[8];
    char label[192];
    char copy[192];
} InlineHit;

typedef enum {
    MenuApps = 0, /* Win7-style dual-pane whitelist */
    MenuRun = 1, /* Full $PATH command launcher */
    MenuClip = 2, /* Compact clipboard popup */
    MenuPipe = 3 /* dwm-ctl menu pipe mode */
} MenuMode;

typedef enum {
    ZoneLeft = 0,
    ZoneRTop = 1,
    ZoneRBot = 2,
    ZoneCount = 3
} MenuZone;

typedef as_span MenuSpan;

typedef struct {
    int tier; /* 0 exact, 1 prefix, 2 substring, 3 fuzzy */
    int boundary;
    int gaps;
    int start_pos;
    int label_len;
} MenuMatchInfo;

typedef struct {
    int idx;
    int tier;
    int boundary;
    int gaps;
    int start_pos;
    int label_len;
    int orig;
} FilterEntry;

typedef struct {
    char label[192];
    char payload[256];
} MenuItem;

typedef struct {
    int x, y, w, h;
    int kind; /* 0 = item row, 1 = sidebar action */
    int idx;
} MenuHit;

enum {
    SideTerm = 0,
    SideFiles,
    SideShot,
    SideClip,
    SideRunAll,
    SideSettings,
    SideLock,
    SideQuit,
    SideCount
};

static const struct {
    const char* label;
    as_icon_kind icon;
    int bottom_group;
} side_defs[SideCount] = {
    {"Terminal", AS_ICON_TERMINAL, 0},
    {"Files", AS_ICON_FOLDER, 0},
    {"Screenshot", AS_ICON_SHOT, 0},
    {"Clipboard", AS_ICON_CLIP, 0},
    {"Run All...", AS_ICON_SEARCH, 0},
    {"Settings", AS_ICON_SETTINGS, 1},
    {"Lock", AS_ICON_LOCK, 1},
    {"Quit WM", AS_ICON_POWER, 1},
};

static Window menu_win = None;
static Window menu_prev_focus = None;
static as_surface menu_surf;
static int menu_mapped = 0;
static int menu_w = 420;
static int menu_h = 340;
static int menu_max_rows = 10;

static MenuMode cur_mode = MenuApps;
static char query[256] = "";
static size_t query_len = 0;
static int sel_idx = 0;
static int hover_side = -1;
static MenuZone focus_zone = ZoneLeft;
static int side_sel[ZoneCount];

/* Preloaded whitelist cache (zero disk I/O on menu_open) */
static MenuItem wl_items[MAX_WHITELIST];
static int nwl_items = 0;

static MenuItem* items = NULL;
static int nitems = 0;
static int filtered[MAX_MENU_ITEMS];
static int nfiltered = 0;
static FilterEntry filter_tmp[MAX_MENU_ITEMS];
static InlineHit inline_hits[MAX_INLINE_HITS];
static int ninline_hits = 0;

static MenuHit hits[64];
static int nhits = 0;

/* Pipe IPC (menu.sock) for `dwm-ctl menu` */
static int m_listen_fd = -1;
static char menu_sock_path[256];
static int pipe_client_fd = -1;

/* Async path completion worker thread + eventfd */
static int worker_efd = -1;
static pthread_mutex_t comp_mtx = PTHREAD_MUTEX_INITIALIZER;
static char comp_result[512] = "";
static AsPathCands comp_cands;
static uint64_t comp_gen = 0;
static int comp_changed = 0;
static int comp_ready = 0;
static int comp_busy = 0;
static uint64_t query_gen = 0;
static AsPathCands path_cands;

static void
spawn_detached(const char* cmd) {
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
        execl("/bin/sh", "sh", "-c", cmd, (char*) NULL);
        _exit(127);
    }
}

static void
menu_clear_items(void) {
    nitems = 0;
    nfiltered = 0;
    sel_idx = 0;
}

static void
menu_add_item(const char* label, const char* payload) {
    if (nitems >= MAX_MENU_ITEMS)
        return;
    snprintf(items[nitems].label, sizeof(items[0].label), "%s", label);
    snprintf(items[nitems].payload, sizeof(items[0].payload), "%s", payload ? payload : label);
    nitems++;
}

static int
ascii_lower(int c) {
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

static int
ascii_case_eq(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (ascii_lower((unsigned char) a[i]) != ascii_lower((unsigned char) b[i]))
            return 0;
    }
    return 1;
}

static size_t
ascii_common_prefix(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && b[i] &&
           ascii_lower((unsigned char) a[i]) == ascii_lower((unsigned char) b[i]))
        i++;
    return i;
}

static int
is_word_boundary(const char* s, int pos) {
    if (pos == 0)
        return 1;
    return !isalnum((unsigned char) s[pos - 1]);
}

static void
utf8_snap_span(const char* s, int len, int* a, int* b) {
    if (*a < 0) *a = 0;
    if (*b > len) *b = len;
    while (*a > 0 && *a < len && ((unsigned char) s[*a] & 0xC0) == 0x80)
        (*a)--;
    while (*b < len && ((unsigned char) s[*b] & 0xC0) == 0x80)
        (*b)++;
}

static void
append_span(MenuSpan* spans, int* nspans, int start, int end) {
    if (!spans || *nspans >= MAX_MATCH_SPANS || end <= start)
        return;
    spans[*nspans] = (MenuSpan){start, end};
    (*nspans)++;
}

static int
menu_match_label(const char* label, const char* q, MenuMatchInfo* info,
                 MenuSpan* spans, int* nspans) {
    int ll = (int) strlen(label);
    int ql = (int) strlen(q);
    if (nspans) *nspans = 0;
    memset(info, 0, sizeof(*info));
    info->label_len = ll;
    if (ql == 0)
        return 0;

    if (ll == ql && ascii_case_eq(label, q, (size_t) ql)) {
        info->tier = 0;
        append_span(spans, nspans, 0, ll);
        return 1;
    }
    if (ll > ql && ascii_case_eq(label, q, (size_t) ql)) {
        info->tier = 1;
        append_span(spans, nspans, 0, ql);
        return 1;
    }
    for (int pos = 0; pos + ql <= ll; pos++) {
        if (ascii_case_eq(label + pos, q, (size_t) ql)) {
            info->tier = 2;
            info->start_pos = pos;
            append_span(spans, nspans, pos, pos + ql);
            return 1;
        }
    }

    int best_boundary = 2, best_gaps = INT_MAX, best_start = -1;
    MenuSpan best_spans[MAX_MATCH_SPANS];
    int best_n = 0;
    for (int start = 0; start < ll; start++) {
        if (ascii_lower((unsigned char) label[start]) != ascii_lower((unsigned char) q[0]))
            continue;
        MenuSpan tmp[MAX_MATCH_SPANS];
        int tn = 0;
        int qi = 0, pos = start, last = start;
        while (qi < ql) {
            while (pos < ll &&
                   ascii_lower((unsigned char) label[pos]) != ascii_lower((unsigned char) q[qi]))
                pos++;
            if (pos >= ll)
                break;
            if (tn < MAX_MATCH_SPANS)
                tmp[tn++] = (MenuSpan){pos, pos + 1};
            last = pos;
            pos++;
            qi++;
        }
        if (qi < ql)
            continue;
        int gaps = (last - start + 1) - ql;
        int boundary = is_word_boundary(label, start) ? 0 : 1;
        if (boundary < best_boundary ||
            (boundary == best_boundary && gaps < best_gaps) ||
            (boundary == best_boundary && gaps == best_gaps && start < best_start)) {
            best_boundary = boundary;
            best_gaps = gaps;
            best_start = start;
            best_n = tn;
            memcpy(best_spans, tmp, sizeof(MenuSpan) * (size_t) tn);
        }
    }
    if (best_start < 0)
        return 0;
    info->tier = 3;
    info->boundary = best_boundary;
    info->gaps = best_gaps;
    info->start_pos = best_start;
    if (spans) {
        int n = best_n < MAX_MATCH_SPANS ? best_n : MAX_MATCH_SPANS;
        memcpy(spans, best_spans, sizeof(MenuSpan) * (size_t) n);
        *nspans = n;
    }
    return 1;
}

static void
snap_spans_utf8(const char* label, MenuSpan* spans, int nspans) {
    int len = (int) strlen(label);
    for (int i = 0; i < nspans; i++)
        utf8_snap_span(label, len, &spans[i].start, &spans[i].end);
}

static int
filter_entry_cmp(const void* pa, const void* pb) {
    const FilterEntry* a = (const FilterEntry*) pa;
    const FilterEntry* b = (const FilterEntry*) pb;
    if (a->tier != b->tier)
        return a->tier - b->tier;
    if (a->tier == 3) {
        if (a->boundary != b->boundary) return a->boundary - b->boundary;
        if (a->gaps != b->gaps) return a->gaps - b->gaps;
        if (a->start_pos != b->start_pos) return a->start_pos - b->start_pos;
        if (a->label_len != b->label_len) return a->label_len - b->label_len;
    } else if (a->tier == 2) {
        if (a->start_pos != b->start_pos) return a->start_pos - b->start_pos;
    } else if (a->tier == 1) {
        if (a->label_len != b->label_len) return a->label_len - b->label_len;
    }
    return a->orig - b->orig;
}

static int
looks_like_math(const char* s) {
    if (!s || !s[0])
        return 0;
    unsigned char c0 = (unsigned char) s[0];
    if (!(isdigit(c0) || c0 == '(' || c0 == '.' || c0 == '-'))
        return 0;
    if (strstr(s, "0x") || strstr(s, "0X") || strstr(s, "0b") || strstr(s, "0B") ||
        strstr(s, "0o") || strstr(s, "0O"))
        return 1;
    for (const char* p = s + 1; *p; p++) {
        if (*p == '+' || *p == '-' || *p == '*' || *p == '/' || *p == '%' || *p == '^')
            return 1;
    }
    return 0;
}

static void
menu_refilter(void) {
    nfiltered = 0;
    ninline_hits = 0;
    sel_idx = 0;
    query_gen++;
    as_path_clear(&path_cands);
    if (query_len == 0) {
        for (int i = 0; i < nitems; i++)
            filtered[nfiltered++] = i;
        return;
    }
    if (cur_mode == MenuApps || cur_mode == MenuRun) {
        char disp[192], copy[192];
        if (query[0] == '=') {
            if (as_eval_v_mode(query + 1, disp, sizeof(disp), copy, sizeof(copy)) == 0) {
                snprintf(inline_hits[0].tag, sizeof(inline_hits[0].tag), "=");
                snprintf(inline_hits[0].label, sizeof(inline_hits[0].label), "%s", disp);
                snprintf(inline_hits[0].copy, sizeof(inline_hits[0].copy), "%s", copy);
                ninline_hits = 1;
            }
        } else if ((strncmp(query, "sym", 3) == 0 && (query[3] == '\0' || query[3] == ' ')) ||
                   ((query[0] == 'U' || query[0] == 'u') && query[1] == '+')) {
            const char* sq = (strncmp(query, "sym", 3) == 0) ? (query + 3) : query;
            AsSymHit syms[MAX_INLINE_HITS];
            int ns = as_sym_lookup(sq, syms, MAX_INLINE_HITS);
            for (int i = 0; i < ns; i++) {
                snprintf(inline_hits[i].tag, sizeof(inline_hits[i].tag), "u");
                snprintf(inline_hits[i].label, sizeof(inline_hits[i].label),
                         "%.7s   %.31s", syms[i].sym, syms[i].name);
                snprintf(inline_hits[i].copy, sizeof(inline_hits[i].copy), "%.7s", syms[i].sym);
            }
            ninline_hits = ns;
        } else if (looks_like_math(query) &&
                   as_eval_v_mode(query, disp, sizeof(disp), copy, sizeof(copy)) == 0) {
            snprintf(inline_hits[0].tag, sizeof(inline_hits[0].tag), "=");
            snprintf(inline_hits[0].label, sizeof(inline_hits[0].label), "%s", disp);
            snprintf(inline_hits[0].copy, sizeof(inline_hits[0].copy), "%s", copy);
            ninline_hits = 1;
        }
    }
    for (int i = 0; i < nitems; i++) {
        MenuMatchInfo mi;
        if (!menu_match_label(items[i].label, query, &mi, NULL, NULL))
            continue;
        filter_tmp[nfiltered++] = (FilterEntry){i, mi.tier, mi.boundary, mi.gaps,
                                                mi.start_pos, mi.label_len, i};
    }
    if (nfiltered > 1)
        qsort(filter_tmp, (size_t) nfiltered, sizeof(FilterEntry), filter_entry_cmp);
    for (int i = 0; i < nfiltered; i++)
        filtered[i] = filter_tmp[i].idx;
}

static void
side_group_counts(int* top_n, int* bot_n) {
    *top_n = 0;
    *bot_n = 0;
    for (int i = 0; i < SideCount; i++) {
        if (side_defs[i].bottom_group)
            (*bot_n)++;
        else
            (*top_n)++;
    }
}

static int
side_group_bounds(MenuZone z, int* lo, int* hi) {
    int first = -1, last = -1;
    for (int i = 0; i < SideCount; i++) {
        if ((side_defs[i].bottom_group ? ZoneRBot : ZoneRTop) == z) {
            if (first < 0) first = i;
            last = i;
        }
    }
    if (first < 0)
        return 0;
    *lo = first;
    *hi = last + 1;
    return 1;
}

static void
move_zone_side(MenuZone z, int delta) {
    int lo, hi;
    if (z == ZoneLeft || !side_group_bounds(z, &lo, &hi))
        return;
    int n = hi - lo;
    int cur = side_sel[z];
    if (cur < lo || cur >= hi)
        cur = lo;
    cur = lo + ((cur - lo + delta) % n + n) % n;
    side_sel[z] = cur;
}

static void
cycle_zone(int dir) {
    if (cur_mode != MenuApps)
        return;
    focus_zone = (MenuZone) (((int) focus_zone + dir + ZoneCount) % ZoneCount);
    if (focus_zone != ZoneLeft) {
        int lo, hi;
        if (side_group_bounds(focus_zone, &lo, &hi) &&
            (side_sel[focus_zone] < lo || side_sel[focus_zone] >= hi))
            side_sel[focus_zone] = lo;
    }
}

static char*
trim_ws(char* s) {
    while (*s && isspace((unsigned char) *s)) s++;
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char) s[l - 1])) s[--l] = '\0';
    return s;
}

/* Preload whitelist file (~/.config/dwm-modern/apps.list) supporting [label]cmd and plain cmd lines */
static void
preload_whitelist(void) {
    nwl_items = 0;
    char paths[5][320];
    int np = 0;
    const char* xdg = getenv("XDG_CONFIG_HOME");
    const char* home = getenv("HOME");
    if (xdg && xdg[0] == '/')
        snprintf(paths[np++], sizeof(paths[0]), "%s/dwm-modern/apps.list", xdg);
    else if (home && home[0] == '/')
        snprintf(paths[np++], sizeof(paths[0]), "%s/.config/dwm-modern/apps.list", home);
    const char* sys_dir = getenv("DWM_MODERN_CONFIG_DIR");
    if (sys_dir && sys_dir[0])
        snprintf(paths[np++], sizeof(paths[0]), "%s/apps.list", sys_dir);
    snprintf(paths[np++], sizeof(paths[0]), "./config/apps.list");
    snprintf(paths[np++], sizeof(paths[0]), "/usr/local/share/dwm-modern/apps.list");
    snprintf(paths[np++], sizeof(paths[0]), "/usr/share/dwm-modern/apps.list");

    FILE* fp = NULL;
    for (int i = 0; i < np; i++) {
        fp = fopen(paths[i], "r");
        if (fp)
            break;
    }
    if (!fp)
        return;

    char line[512];
    while (fgets(line, sizeof(line), fp) && nwl_items < MAX_WHITELIST) {
        char* s = trim_ws(line);
        if (!s[0] || s[0] == '#')
            continue;
        if (s[0] == '[') {
            char* rb = strchr(s + 1, ']');
            if (!rb || rb == s + 1)
                continue;
            *rb = '\0';
            char* lbl = trim_ws(s + 1);
            char* cmd = trim_ws(rb + 1);
            if (lbl[0] && cmd[0]) {
                snprintf(wl_items[nwl_items].label, sizeof(wl_items[0].label), "%s", lbl);
                snprintf(wl_items[nwl_items].payload, sizeof(wl_items[0].payload), "%s", cmd);
                nwl_items++;
            }
        } else {
            snprintf(wl_items[nwl_items].label, sizeof(wl_items[0].label), "%s", s);
            snprintf(wl_items[nwl_items].payload, sizeof(wl_items[0].payload), "%s", s);
            nwl_items++;
        }
    }
    fclose(fp);
}

static void
load_whitelist_items(void) {
    menu_clear_items();
    for (int i = 0; i < nwl_items; i++)
        menu_add_item(wl_items[i].label, wl_items[i].payload);
}

static int
cmp_menu_item(const void* a, const void* b) {
    return strcmp(((const MenuItem*) a)->label, ((const MenuItem*) b)->label);
}

static void
load_path_items(void) {
    menu_clear_items();
    const char* path_env = getenv("PATH");
    if (!path_env)
        return;
    char* dup = as_xstrdup(path_env);
    char* save = NULL;
    for (char* dir = strtok_r(dup, ":", &save); dir && nitems < MAX_MENU_ITEMS;
         dir = strtok_r(NULL, ":", &save)) {
        DIR* d = opendir(dir);
        if (!d) continue;
        struct dirent* ent;
        while ((ent = readdir(d)) && nitems < MAX_MENU_ITEMS) {
            if (ent->d_name[0] == '.')
                continue;
            char full[512];
            snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
            struct stat st;
            if (stat(full, &st) == 0 && S_ISREG(st.st_mode) && access(full, X_OK) == 0)
                menu_add_item(ent->d_name, ent->d_name);
        }
        closedir(d);
    }
    free(dup);

    /* Sort & deduplicate (avoids duplicate entries from /bin -> /usr/bin symlinks) */
    if (nitems > 1) {
        qsort(items, (size_t) nitems, sizeof(MenuItem), cmp_menu_item);
        int w = 1;
        for (int r = 1; r < nitems; r++) {
            if (strcmp(items[r].label, items[w - 1].label) != 0)
                items[w++] = items[r];
        }
        nitems = w;
    }
}

static void
load_clip_items(void) {
    menu_clear_items();
    int fd = as_ipc_connect(AS_SOCK_CLIP, 0);
    if (fd < 0)
        return;
    const char* cmd = "LIST\n";
    if (as_write_all(fd, cmd, strlen(cmd)) != 0) {
        close(fd);
        return;
    }
    FILE* fp = fdopen(fd, "r");
    if (!fp) {
        close(fd);
        return;
    }
    char line[512];
    if (fgets(line, sizeof(line), fp) && strncmp(line, "ok ", 3) == 0) {
        int cnt = atoi(line + 3);
        for (int i = 0; i < cnt && fgets(line, sizeof(line), fp); i++) {
            size_t l = strlen(line);
            while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r'))
                line[--l] = '\0';
            char* t1 = strchr(line, '\t');
            if (!t1) continue;
            *t1 = '\0';
            const char* id = line;
            char* t2 = strchr(t1 + 1, '\t');
            char* t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
            const char* preview = t3 ? (t3 + 1) : (t1 + 1);
            char lbl[192];
            snprintf(lbl, sizeof(lbl), "#%s  %s", id, preview);
            menu_add_item(lbl, id);
        }
    }
    fclose(fp);
}

/* ---------- Async path Tab-completion worker thread ---------- */

static int
token_is_path(const char* tok) {
    return strchr(tok, '/') != NULL || tok[0] == '~';
}

typedef struct {
    char token[256];
    uint64_t gen;
    AsPathCands cands;
} PathWorkerArg;

static void*
path_complete_thread(void* arg) {
    PathWorkerArg* wa = (PathWorkerArg*) arg;
    char out[512];
    as_path_tab(wa->token, out, sizeof(out), &wa->cands);
    int changed = (strcmp(out, wa->token) != 0);

    pthread_mutex_lock(&comp_mtx);
    snprintf(comp_result, sizeof(comp_result), "%s", out);
    comp_cands = wa->cands;
    comp_changed = changed;
    comp_gen = wa->gen;
    comp_ready = 1;
    comp_busy = 0;
    int efd = worker_efd;
    pthread_mutex_unlock(&comp_mtx);
    free(wa);

    if (efd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(efd, &one, sizeof(one));
        (void) r;
    }
    return NULL;
}

static void
trigger_tab_complete(void) {
    char* sp = strrchr(query, ' ');
    const char* tok = sp ? (sp + 1) : query;
    if (!token_is_path(tok))
        return;

    pthread_mutex_lock(&comp_mtx);
    if (comp_busy) {
        pthread_mutex_unlock(&comp_mtx);
        return;
    }
    comp_busy = 1;
    pthread_mutex_unlock(&comp_mtx);

    PathWorkerArg* wa = (PathWorkerArg*) as_xcalloc(1, sizeof(PathWorkerArg));
    snprintf(wa->token, sizeof(wa->token), "%.255s", tok);
    wa->gen = query_gen;
    wa->cands = path_cands;

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, path_complete_thread, wa) != 0) {
        free(wa);
        pthread_mutex_lock(&comp_mtx);
        comp_busy = 0;
        pthread_mutex_unlock(&comp_mtx);
    }
    pthread_attr_destroy(&attr);
}

void menu_on_worker_ready(AshellCtx* ctx) {
    uint64_t val = 0;
    while (read(worker_efd, &val, sizeof(val)) > 0);

    pthread_mutex_lock(&comp_mtx);
    if (!comp_ready) {
        pthread_mutex_unlock(&comp_mtx);
        return;
    }
    comp_ready = 0;
    char result[512];
    snprintf(result, sizeof(result), "%s", comp_result);
    int changed = comp_changed;
    uint64_t gen = comp_gen;

    if (gen != query_gen) {
        pthread_mutex_unlock(&comp_mtx);
        return;
    }
    if (changed) {
        char* sp = strrchr(query, ' ');
        if (sp) {
            size_t head_len = (size_t) (sp - query + 1);
            snprintf(query + head_len, sizeof(query) - head_len, "%.*s",
                     (int) (sizeof(query) - head_len - 1), result);
        } else {
            snprintf(query, sizeof(query), "%.255s", result);
        }
        query_len = strlen(query);
        menu_refilter();
    } else {
        as_path_clear(&path_cands);
    }
    path_cands = comp_cands;
    query_gen = gen + (changed ? 1 : 0);
    pthread_mutex_unlock(&comp_mtx);
    ctx->dirty_menu = 1;
}

static const char*
menu_last_token(void) {
    const char* sp = strrchr(query, ' ');
    return sp ? sp + 1 : query;
}

static int
menu_query_pathlike(void) {
    if (cur_mode != MenuApps && cur_mode != MenuRun)
        return 0;
    return query_len > 0 && token_is_path(menu_last_token());
}

static size_t
utf8_floor_prefix(const char* s, size_t len) {
    while (len > 0 && ((unsigned char) s[len] & 0xC0) == 0x80)
        len--;
    return len;
}

static void
tab_complete_query(AshellCtx* ctx) {
    if (menu_query_pathlike()) {
        trigger_tab_complete();
        return;
    }
    if (cur_mode != MenuApps || nfiltered == 0)
        return;

    const char* first = items[filtered[0]].label;
    size_t lcp = strlen(first);
    for (int i = 1; i < nfiltered; i++) {
        size_t l = ascii_common_prefix(first, items[filtered[i]].label);
        if (l < lcp)
            lcp = l;
    }
    lcp = utf8_floor_prefix(first, lcp);
    if (lcp > query_len && lcp < sizeof(query)) {
        memcpy(query, first, lcp);
        query[lcp] = '\0';
        query_len = lcp;
        menu_refilter();
        ctx->dirty_menu = 1;
        return;
    }

    int chosen_item = filtered[sel_idx];
    const char* lbl = items[chosen_item].label;
    if (strcasecmp(lbl, query) == 0)
        return;
    snprintf(query, sizeof(query), "%s", lbl);
    query_len = strlen(query);
    menu_refilter();
    for (int i = 0; i < nfiltered; i++) {
        if (filtered[i] == chosen_item) {
            sel_idx = i;
            break;
        }
    }
    ctx->dirty_menu = 1;
}

/* ---------- Lifecycle & reliable grabs ---------- */

static void
grab_menu_inputs(Display* dpy, Window win) {
    for (int i = 0; i < 50; i++) {
        if (XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess)
            break;
        usleep(10000);
    }
    XSetInputFocus(dpy, win, RevertToPointerRoot, CurrentTime);
    for (int i = 0; i < 20; i++) {
        if (XGrabPointer(dpy, win, False, ButtonPressMask | PointerMotionMask,
                         GrabModeAsync, GrabModeAsync, None, None, CurrentTime) == GrabSuccess)
            break;
        usleep(5000);
    }
}

void menu_init(AshellCtx* ctx) {
    items = as_xcalloc(MAX_MENU_ITEMS, sizeof(MenuItem));
    menu_reload(ctx);

    XSetWindowAttributes swa;
    swa.override_redirect = True;
    swa.background_pixel = ctx->theme.bg_elevated.pixel;
    swa.event_mask = ExposureMask | KeyPressMask | ButtonPressMask | PointerMotionMask;
    menu_win = XCreateWindow(ctx->dpy, ctx->root, 0, bar_height(),
                             (unsigned int) menu_w, (unsigned int) menu_h, 0,
                             CopyFromParent, InputOutput, CopyFromParent,
                             CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    as_surface_init(&menu_surf, ctx->dpy, ctx->screen, menu_win, menu_w, menu_h);

    worker_efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    m_listen_fd = as_ipc_listen(AS_SOCK_MENU, menu_sock_path, sizeof(menu_sock_path));
}

void menu_reload(AshellCtx* ctx) {
    menu_w = as_cfg_get_int(&ctx->cfg, "menu.width", 420);
    if (menu_w < 340) menu_w = 340;
    if (menu_w > 640) menu_w = 640;
    menu_max_rows = as_cfg_get_int(&ctx->cfg, "menu.max_rows", 10);
    if (menu_max_rows < 5) menu_max_rows = 5;
    if (menu_max_rows > 16) menu_max_rows = 16;
    preload_whitelist();
    ctx->dirty_menu = 1;
}

void menu_open(AshellCtx* ctx, const char* mode) {
    if (ctx->locked)
        return;

    /* Dismiss other floating overlays before opening menu */
    page_close(ctx);
    switcher_close(ctx);

    /* Clicking logo while already open toggles menu closed */
    if (menu_mapped && mode && strcmp(mode, "apps") == 0 && cur_mode == MenuApps) {
        menu_close(ctx);
        return;
    }

    query[0] = '\0';
    query_len = 0;
    sel_idx = 0;
    hover_side = -1;
    focus_zone = ZoneLeft;
    for (int z = ZoneRTop; z <= ZoneRBot; z++) {
        int lo, hi;
        if (side_group_bounds((MenuZone) z, &lo, &hi))
            side_sel[z] = lo;
    }

    if (mode && strcmp(mode, "clip") == 0) {
        cur_mode = MenuClip;
        load_clip_items();
    } else if (mode && strcmp(mode, "run") == 0) {
        cur_mode = MenuRun;
        load_path_items();
    } else if (mode && strcmp(mode, "pipe") == 0) {
        cur_mode = MenuPipe;
    } else {
        cur_mode = MenuApps;
        load_whitelist_items();
    }
    menu_refilter();

    int w = (cur_mode == MenuClip) ? 380 : menu_w;
    int rows = (cur_mode == MenuApps && menu_max_rows < 10) ? 10 : menu_max_rows;
    int h = INPUT_H + rows * ROW_H + 14;
    if (cur_mode == MenuApps) {
        int top_n, bot_n;
        side_group_counts(&top_n, &bot_n);
        int min_h = 8 + top_n * 28 + 8 + bot_n * 28 + 8;
        if (h < min_h)
            h = min_h;
    }
    menu_h = h;

    ShellMonRect mr = shell_get_active_monitor_rect(ctx);
    int bar_bot = (strcmp(as_cfg_get(&ctx->cfg, "bar.position", "top"), "bottom") == 0);
    int x = mr.x;
    int y = bar_bot ? (mr.y + mr.h - bar_height() - h) : (mr.y + bar_height());
    if (cur_mode == MenuClip)
        x = mr.x + mr.w - w - 4;
    if (x < mr.x) x = mr.x;
    if (y < mr.y) y = mr.y;

    XMoveResizeWindow(ctx->dpy, menu_win, x, y, (unsigned int) w, (unsigned int) h);
    as_surface_resize(&menu_surf, w, h);

    if (!menu_mapped)
        menu_prev_focus = shell_save_focus(ctx->dpy);
    XMapRaised(ctx->dpy, menu_win);
    XSync(ctx->dpy, False);
    grab_menu_inputs(ctx->dpy, menu_win);

    menu_mapped = 1;
    ctx->dirty_menu = 1;
}

void menu_close(AshellCtx* ctx) {
    if (pipe_client_fd >= 0) {
        close(pipe_client_fd);
        pipe_client_fd = -1;
    }
    if (!menu_mapped)
        return;
    XUngrabPointer(ctx->dpy, CurrentTime);
    XUngrabKeyboard(ctx->dpy, CurrentTime);
    XUnmapWindow(ctx->dpy, menu_win);
    shell_restore_focus(ctx->dpy, menu_prev_focus);
    menu_prev_focus = None;
    XFlush(ctx->dpy);
    menu_mapped = 0;
    ninline_hits = 0;
}

static void
run_side_action(AshellCtx* ctx, int idx) {
    if (idx == SideRunAll) {
        menu_open(ctx, "run");
        return;
    }
    if (idx == SideClip) {
        menu_open(ctx, "clip");
        return;
    }
    menu_close(ctx);
    switch (idx) {
    case SideTerm:
        spawn_detached(as_cfg_get(&ctx->cfg, "app.terminal", "dwm-st"));
        break;
    case SideFiles:
        spawn_detached(as_cfg_get(&ctx->cfg, "app.files", "pcmanfm"));
        break;
    case SideShot:
        shell_send_core("action shot");
        break;
    case SideSettings:
        shell_send_core("action settings");
        break;
    case SideLock:
        shell_send_core("action lock");
        break;
    case SideQuit:
        shell_send_wm("quit");
        break;
    }
}

static void
clip_put_text(const char* text) {
    if (!text || !text[0])
        return;
    int pfd[2];
    if (pipe(pfd) != 0)
        return;
    pid_t pid = fork();
    if (pid == 0) {
        shell_reset_child_signals();
        dup2(pfd[0], STDIN_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        execlp("dwm-clip", "dwm-clip", "put", (char*) NULL);
        _exit(127);
    }
    close(pfd[0]);
    if (pid > 0)
        as_write_all(pfd[1], text, strlen(text));
    close(pfd[1]);
}

static void
menu_confirm(AshellCtx* ctx, int pin_clip) {
    if (ninline_hits > 0 && sel_idx >= 0 && sel_idx < ninline_hits) {
        clip_put_text(inline_hits[sel_idx].copy);
        menu_close(ctx);
        return;
    }
    const char* chosen = NULL;
    int fi = sel_idx - ninline_hits;
    if (menu_query_pathlike())
        chosen = query;
    else if (nfiltered > 0 && fi >= 0 && fi < nfiltered)
        chosen = items[filtered[fi]].payload;
    else if (query_len > 0)
        chosen = query;

    if (cur_mode == MenuPipe) {
        if (pipe_client_fd >= 0 && chosen) {
            char out[300];
            snprintf(out, sizeof(out), "%s\n", chosen);
            as_write_all(pipe_client_fd, out, strlen(out));
        }
        menu_close(ctx);
        return;
    }

    if (!chosen) {
        menu_close(ctx);
        return;
    }

    if (cur_mode == MenuClip) {
        pid_t pid = fork();
        if (pid == 0) {
            shell_reset_child_signals();
            if (pin_clip)
                execlp("dwm-clip", "dwm-clip", "pin", chosen, (char*) NULL);
            else
                execlp("dwm-clip", "dwm-clip", "select", chosen, (char*) NULL);
            _exit(127);
        }
    } else {
        spawn_detached(chosen);
    }
    menu_close(ctx);
}

void menu_handle_xevent(AshellCtx* ctx, XEvent* ev) {
    if (!menu_mapped)
        return;
    if (ev->type == Expose && ev->xexpose.window == menu_win) {
        if (ev->xexpose.count == 0)
            ctx->dirty_menu = 1;
        return;
    }
    if (ev->type == MotionNotify) {
        if (ev->xmotion.window != menu_win)
            return;
        int mx = ev->xmotion.x;
        int my = ev->xmotion.y;
        int new_side = -1;
        for (int i = 0; i < nhits; i++) {
            if (mx >= hits[i].x && mx < hits[i].x + hits[i].w &&
                my >= hits[i].y && my < hits[i].y + hits[i].h) {
                if (hits[i].kind == 0) {
                    if (sel_idx != hits[i].idx) {
                        sel_idx = hits[i].idx;
                        ctx->dirty_menu = 1;
                    }
                } else {
                    new_side = hits[i].idx;
                }
                break;
            }
        }
        if (new_side != hover_side) {
            hover_side = new_side;
            ctx->dirty_menu = 1;
        }
        return;
    }
    if (ev->type == ButtonPress) {
        if (ev->xbutton.window != menu_win) {
            menu_close(ctx);
            return;
        }
        int mx = ev->xbutton.x;
        int my = ev->xbutton.y;
        unsigned int btn = ev->xbutton.button;

        /* Click outside menu bounds closes menu immediately */
        if (mx < 0 || my < 0 || mx >= menu_surf.w || my >= menu_surf.h) {
            menu_close(ctx);
            return;
        }
        if (btn == Button4) {
            if (ninline_hits + nfiltered > 0 && sel_idx > 0) {
                sel_idx--;
                ctx->dirty_menu = 1;
            }
            return;
        }
        if (btn == Button5) {
            if (ninline_hits + nfiltered > 0 && sel_idx + 1 < ninline_hits + nfiltered) {
                sel_idx++;
                ctx->dirty_menu = 1;
            }
            return;
        }
        if (btn == Button3) {
            menu_close(ctx);
            return;
        }
        if (btn == Button1) {
            for (int i = 0; i < nhits; i++) {
                if (mx >= hits[i].x && mx < hits[i].x + hits[i].w &&
                    my >= hits[i].y && my < hits[i].y + hits[i].h) {
                    if (hits[i].kind == 0) {
                        sel_idx = hits[i].idx;
                        menu_confirm(ctx, 0);
                    } else {
                        run_side_action(ctx, hits[i].idx);
                    }
                    return;
                }
            }
        }
        return;
    }
    if (ev->type != KeyPress)
        return;

    char buf[32] = "";
    KeySym ks = NoSymbol;
    int n = XLookupString(&ev->xkey, buf, sizeof(buf) - 1, &ks, NULL);
    buf[n] = '\0';

    if (ks == XK_Escape) {
        menu_close(ctx);
        return;
    }
    if (ks == XK_r && (ev->xkey.state & Mod4Mask)) {
        if (cur_mode != MenuRun)
            menu_open(ctx, "run");
        return;
    }
    if (ks == XK_Super_L || ks == XK_Super_R) {
        menu_close(ctx);
        return;
    }
    if (ks == XK_Return || ks == XK_KP_Enter) {
        if (query_len == 0 && cur_mode == MenuApps && focus_zone != ZoneLeft)
            run_side_action(ctx, side_sel[focus_zone]);
        else if (ninline_hits + nfiltered > 0 || query_len > 0)
            menu_confirm(ctx, 0);
        return;
    }
    if (ks == XK_p && (ev->xkey.state & ControlMask) && cur_mode == MenuClip) {
        menu_confirm(ctx, 1);
        return;
    }
    if (ks == XK_Tab || ks == XK_ISO_Left_Tab) {
        int backward = (ks == XK_ISO_Left_Tab) || (ev->xkey.state & ShiftMask);
        if (query_len > 0) {
            if (!backward)
                tab_complete_query(ctx);
        } else {
            cycle_zone(backward ? -1 : 1);
            ctx->dirty_menu = 1;
        }
        return;
    }
    if (ks == XK_space && query_len == 0) {
        if (cur_mode == MenuApps && focus_zone != ZoneLeft)
            run_side_action(ctx, side_sel[focus_zone]);
        else if (nfiltered > 0)
            menu_confirm(ctx, 0);
        return;
    }
    if (ks == XK_Down || (ks == XK_n && (ev->xkey.state & ControlMask))) {
        if (query_len > 0 && menu_query_pathlike()) {
            as_path_select(&path_cands, 1);
            ctx->dirty_menu = 1;
            return;
        }
        if (query_len == 0 && cur_mode == MenuApps && focus_zone != ZoneLeft)
            move_zone_side(focus_zone, 1);
        else if (ninline_hits + nfiltered > 0)
            sel_idx = (sel_idx + 1) % (ninline_hits + nfiltered);
        ctx->dirty_menu = 1;
        return;
    }
    if (ks == XK_Up || (ks == XK_p && (ev->xkey.state & ControlMask))) {
        if (query_len > 0 && menu_query_pathlike()) {
            as_path_select(&path_cands, -1);
            ctx->dirty_menu = 1;
            return;
        }
        if (query_len == 0 && cur_mode == MenuApps && focus_zone != ZoneLeft)
            move_zone_side(focus_zone, -1);
        else if (ninline_hits + nfiltered > 0)
            sel_idx = (sel_idx + ninline_hits + nfiltered - 1) % (ninline_hits + nfiltered);
        ctx->dirty_menu = 1;
        return;
    }
    if (ks == XK_BackSpace) {
        if (query_len > 0) {
            query[--query_len] = '\0';
            menu_refilter();
            ctx->dirty_menu = 1;
        }
        return;
    }
    if (n > 0 && (unsigned char) buf[0] >= 0x20 && query_len + (size_t) n < sizeof(query) - 1) {
        memcpy(query + query_len, buf, (size_t) n);
        query_len += (size_t) n;
        query[query_len] = '\0';
        menu_refilter();
        ctx->dirty_menu = 1;
    }
}

void menu_on_ipc_accept(AshellCtx* ctx) {
    int cfd = accept(m_listen_fd, NULL, NULL);
    if (cfd < 0)
        return;
    as_set_cloexec(cfd);
    as_set_nonblock(cfd);
    if (ctx->locked) {
        close(cfd);
        return;
    }
    if (pipe_client_fd >= 0)
        close(pipe_client_fd);
    pipe_client_fd = cfd;

    menu_clear_items();
    size_t mem_used = 0;
    char rbuf[4096];
    char line[256];
    size_t llen = 0;

    uint64_t deadline = as_now_ms() + 250;
    struct pollfd pfd = {.fd = cfd, .events = POLLIN};
    while (mem_used < MAX_PIPE_MEM_BYTES && nitems < MAX_MENU_ITEMS) {
        uint64_t now = as_now_ms();
        if (now >= deadline)
            break;
        int pr = poll(&pfd, 1, (int) (deadline - now));
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR)
                continue;
            break;
        }
        ssize_t r = read(cfd, rbuf, sizeof(rbuf));
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        for (ssize_t i = 0; i < r; i++) {
            if (rbuf[i] == '\n') {
                line[llen] = '\0';
                if (llen == 0)
                    goto done_read;
                menu_add_item(line, line);
                mem_used += llen;
                llen = 0;
            } else if (rbuf[i] != '\r' && llen + 1 < sizeof(line)) {
                line[llen++] = rbuf[i];
            }
        }
    }
done_read:
    menu_open(ctx, "pipe");
}

void menu_render(AshellCtx* ctx) {
    ctx->dirty_menu = 0;
    if (!menu_mapped)
        return;

    cairo_t* cr = menu_surf.cr;
    PangoLayout* lo = menu_surf.layout;
    const as_theme* t = &ctx->theme;
    int w = menu_surf.w;
    int h = menu_surf.h;
    nhits = 0;

    as_fill_panel(cr, 0, 0, w, h, t->bg_elevated, t->border_strong, 1.0, t->surface_style);

    int dual = (cur_mode == MenuApps);
    int left_w = dual ? (w - RIGHT_PANE_W) : w;

    if (dual) {
        /* Right pane (Win7-style system actions & Settings) */
        as_cairo_set_rgb(cr, t->bg_surface);
        cairo_rectangle(cr, left_w, 1, RIGHT_PANE_W - 1, h - 2);
        cairo_fill(cr);
        as_cairo_set_rgb(cr, t->border_subtle);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, left_w + 0.5, 1.0);
        cairo_line_to(cr, left_w + 0.5, h - 1.0);
        cairo_stroke(cr);

        int top_n, bot_n;
        side_group_counts(&top_n, &bot_n);
        int top_y = 8;
        int bot_y = h - 8 - bot_n * 28;
        for (int i = 0; i < SideCount; i++) {
            int ry = side_defs[i].bottom_group ? bot_y : top_y;
            if (side_defs[i].bottom_group)
                bot_y += 28;
            else
                top_y += 28;

            int bx = left_w + 6;
            int bw = RIGHT_PANE_W - 12;
            int bh = 24;
            MenuZone side_zone = side_defs[i].bottom_group ? ZoneRBot : ZoneRTop;
            int is_focus_sel = (query_len == 0 && cur_mode == MenuApps &&
                                focus_zone == side_zone && side_sel[side_zone] == i);
            int is_weak_sel = (query_len == 0 && cur_mode == MenuApps &&
                               focus_zone != ZoneLeft && focus_zone != side_zone &&
                               side_sel[side_zone] == i);
            int is_hov = (hover_side == i) && !is_focus_sel;
            as_rgb bg = is_focus_sel ? t->accent : t->bg_surface;
            as_rgb fg = is_focus_sel ? t->bg_canvas : (is_hov ? t->fg_primary : t->fg_secondary);
            as_rgb ic = is_focus_sel ? t->bg_canvas : (is_hov ? t->fg_primary : t->fg_secondary);
            as_rgb stroke = is_focus_sel ? t->accent : (is_hov ? t->accent : t->border_subtle);
            if (is_focus_sel || is_weak_sel || is_hov) {
                as_fill_inner_shape(cr, bx, ry, bw, bh, t->inner_radius, t->inner_shape,
                                    bg, stroke, 1.0);
            }
            as_draw_icon(cr, side_defs[i].icon, bx + 6, ry + 5, 14, ic);
            int th = 0;
            as_measure_text(lo, t->font_ui, t->font_sm, is_focus_sel, "A", NULL, &th);
            as_draw_text(cr, lo, t->font_ui, t->font_sm, is_focus_sel, fg,
                         bx + 26, ry + (bh - th) * 0.5, bw - 30, side_defs[i].label, NULL, NULL);
            if (nhits < 64)
                hits[nhits++] = (MenuHit){bx, ry, bw, bh, 1, i};
        }

        /* Separator above bottom group */
        as_cairo_set_rgb(cr, t->border_subtle);
        cairo_move_to(cr, left_w + 8, h - 8 - bot_n * 28 - 4.5);
        cairo_line_to(cr, w - 8, h - 8 - bot_n * 28 - 4.5);
        cairo_stroke(cr);
    }

    /* Left pane: item list on top, search bar at bottom (Win7 style) for MenuApps;
     * top search bar for Run / Clip / Pipe. */
    int list_y = dual ? 6 : (INPUT_H + 6);
    int input_y = dual ? (h - INPUT_H - 4) : 4;
    int list_h = h - INPUT_H - 12;
    int visible_rows = list_h / ROW_H;
    if (visible_rows < 1) visible_rows = 1;

    /* Search / Filter box */
    if (query_len > 0)
        as_fill_inner_shape(cr, 6, input_y, left_w - 12, INPUT_H - 4,
                            t->inner_radius, t->inner_shape, t->bg_canvas, t->brand, 2.0);
    else
        as_fill_inner_shape(cr, 6, input_y, left_w - 12, INPUT_H - 4,
                            t->inner_radius, t->inner_shape, t->bg_canvas, t->border_subtle, 1.0);
    as_draw_icon(cr, AS_ICON_SEARCH, 12, input_y + 6, 14, t->brand);
    const char* placeholder = (cur_mode == MenuClip)   ? "Filter clipboard (Ctrl+P pin)..."
                              : (cur_mode == MenuRun)  ? "Run command..."
                              : (cur_mode == MenuPipe) ? "Filter..."
                                                       : "Search apps...";
    const char* disp = (query_len > 0) ? query : placeholder;
    as_rgb qcol = (query_len > 0) ? t->fg_primary : t->fg_muted;
    int qth = 0;
    as_measure_text(lo, t->font_mono, t->font_sm, 0, "A", NULL, &qth);
    as_draw_text_tail(cr, lo, t->font_mono, t->font_sm, 0, qcol,
                      30, input_y + (INPUT_H - 4 - qth) * 0.5, left_w - 42, disp, NULL, NULL);

    /* Candidate rows */
    int editing = (query_len > 0);
    int left_focus = !editing && (cur_mode != MenuApps || focus_zone == ZoneLeft);
    if (editing && menu_query_pathlike()) {
        int start = 0;
        if (path_cands.has_list && path_cands.sel >= visible_rows)
            start = path_cands.sel - visible_rows + 1;
        int n = path_cands.has_list ? path_cands.n : 0;
        for (int r = 0; r < visible_rows && start + r < n; r++) {
            int pi = start + r;
            int ry = list_y + r * ROW_H;
            int is_sel = (pi == path_cands.sel);
            if (is_sel) {
                as_fill_inner_shape(cr, 6, ry, left_w - 12, ROW_H - 2,
                                    t->inner_radius, t->inner_shape, t->accent_soft, t->accent, 1.0);
                as_draw_led_accent(cr, 6.0, (double) ry, 4.0, ROW_H - 2.0,
                                   t->accent, t->accent_soft, 1);
            }
            char lbl[270];
            snprintf(lbl, sizeof(lbl), "%s%s", path_cands.entries[pi].name,
                     path_cands.entries[pi].is_dir ? "/" : "");
            int th = 0;
            as_measure_text(lo, t->font_ui, t->font_sm, is_sel, "A", NULL, &th);
            as_draw_text(cr, lo, t->font_ui, t->font_sm, is_sel,
                         is_sel ? t->fg_primary : t->fg_secondary,
                         12, ry + (ROW_H - 2 - th) * 0.5, left_w - 24, lbl, NULL, NULL);
        }
        as_surface_present(&menu_surf);
        return;
    }
    int total_rows = ninline_hits + nfiltered;
    int start = (sel_idx >= visible_rows) ? (sel_idx - visible_rows + 1) : 0;
    for (int r = 0; r < visible_rows && start + r < total_rows; r++) {
        int ri = start + r;
        int ry = list_y + r * ROW_H;
        int is_sel = (ri == sel_idx);
        if (is_sel) {
            if (left_focus)
                as_fill_inner_shape(cr, 6, ry, left_w - 12, ROW_H - 2,
                                    t->inner_radius, t->inner_shape, t->accent_soft, t->accent, 1.0);
            else
                as_fill_inner_shape(cr, 6, ry, left_w - 12, ROW_H - 2,
                                    t->inner_radius, t->inner_shape, t->bg_elevated, t->border_subtle, 1.0);
        }
        if (is_sel && left_focus) {
            as_draw_led_accent(cr, 6.0, (double) ry, 4.0, ROW_H - 2.0,
                               t->accent, t->accent_soft, 1);
        }
        int th = 0;
        as_measure_text(lo, t->font_ui, t->font_sm, is_sel, "A", NULL, &th);
        if (ri < ninline_hits) {
            char badge[12];
            snprintf(badge, sizeof(badge), "[%s]", inline_hits[ri].tag);
            as_draw_text(cr, lo, t->font_mono, t->font_sm, 1, t->brand,
                         12, ry + (ROW_H - 2 - th) * 0.5, 28, badge, NULL, NULL);
            as_draw_text(cr, lo, t->font_mono, t->font_sm, is_sel,
                         is_sel ? t->fg_primary : t->accent,
                         42, ry + (ROW_H - 2 - th) * 0.5, left_w - 54,
                         inline_hits[ri].label, NULL, NULL);
        } else {
            const char* lbl = items[filtered[ri - ninline_hits]].label;
            MenuSpan spans[MAX_MATCH_SPANS];
            int nspans = 0;
            if (query_len > 0) {
                MenuMatchInfo mi;
                menu_match_label(lbl, query, &mi, spans, &nspans);
                snap_spans_utf8(lbl, spans, nspans);
            }
            as_draw_text_spans(cr, lo, t->font_ui, t->font_sm, is_sel,
                               is_sel ? t->fg_primary : t->fg_secondary,
                               is_sel ? t->accent : t->brand, 1,
                               12, ry + (ROW_H - 2 - th) * 0.5, left_w - 24,
                               lbl, spans, nspans, NULL, NULL);
        }
        if (nhits < 64)
            hits[nhits++] = (MenuHit){6, ry, left_w - 12, ROW_H - 2, 0, ri};
    }

    as_surface_present(&menu_surf);
}

void menu_destroy(AshellCtx* ctx) {
    menu_close(ctx);
    as_surface_destroy(&menu_surf);
    if (menu_win != None) {
        XDestroyWindow(ctx->dpy, menu_win);
        menu_win = None;
    }
    if (m_listen_fd >= 0) {
        close(m_listen_fd);
        m_listen_fd = -1;
    }
    if (menu_sock_path[0] != '\0')
        unlink(menu_sock_path);
    /* Detached completion thread may still write to worker_efd during shutdown. */
    pthread_mutex_lock(&comp_mtx);
    worker_efd = -1;
    pthread_mutex_unlock(&comp_mtx);
    free(items);
    items = NULL;
}

int menu_listen_fd(void) { return m_listen_fd; }
int menu_event_fd(void) { return worker_efd; }
