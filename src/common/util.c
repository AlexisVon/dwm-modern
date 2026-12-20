#include "common/util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

uint64_t as_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t) ts.tv_sec * 1000ULL + (uint64_t) (ts.tv_nsec / 1000000L);
}

void* as_xmalloc(size_t size) {
    void* p = malloc(size ? size : 1);
    if (!p)
        as_die("common", "malloc(%zu) failed", size);
    return p;
}

void* as_xcalloc(size_t nmemb, size_t size) {
    void* p = calloc(nmemb ? nmemb : 1, size ? size : 1);
    if (!p)
        as_die("common", "calloc(%zu, %zu) failed", nmemb, size);
    return p;
}

void* as_xrealloc(void* ptr, size_t size) {
    void* p = realloc(ptr, size ? size : 1);
    if (!p)
        as_die("common", "realloc(%zu) failed", size);
    return p;
}

char* as_xstrdup(const char* s) {
    size_t len = strlen(s) + 1;
    char* p = as_xmalloc(len);
    memcpy(p, s, len);
    return p;
}

void as_log(const char* tag, const char* fmt, ...) {
    va_list ap;
    fprintf(stderr, "[%s] ", tag ? tag : "dwm-modern");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void as_die(const char* tag, const char* fmt, ...) {
    va_list ap;
    fprintf(stderr, "[%s] fatal: ", tag ? tag : "dwm-modern");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(EXIT_FAILURE);
}

int as_set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int as_set_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD, 0);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

int as_write_all(int fd, const void* buf, size_t len) {
    const uint8_t* p = (const uint8_t*) buf;
    size_t left = len;
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += (size_t) n;
        left -= (size_t) n;
    }
    return 0;
}

int as_write_all_timeout(int fd, const void* buf, size_t len, int timeout_ms) {
    const uint8_t* p = (const uint8_t*) buf;
    size_t left = len;
    uint64_t deadline = as_now_ms() + (uint64_t) (timeout_ms > 0 ? timeout_ms : 0);
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                uint64_t now = as_now_ms();
                if (now >= deadline)
                    return -1;
                struct pollfd pfd = {.fd = fd, .events = POLLOUT};
                int pr = poll(&pfd, 1, (int) (deadline - now));
                if (pr <= 0) {
                    if (pr < 0 && errno == EINTR)
                        continue;
                    return -1;
                }
                if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
                    return -1;
                continue;
            }
            return -1;
        }
        if (n == 0)
            return -1;
        p += (size_t) n;
        left -= (size_t) n;
    }
    return 0;
}

void as_user_config_dir(char* buf, size_t cap) {
    const char* xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        snprintf(buf, cap, "%s/dwm-modern", xdg);
        return;
    }
    const char* home = getenv("HOME");
    snprintf(buf, cap, "%s/.config/dwm-modern", home ? home : "/tmp");
}

int as_ensure_dir(const char* path, mode_t mode) {
    if (!path || !path[0])
        return -1;
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n < 0 || (size_t) n >= sizeof(tmp))
        return -1;
    while (n > 1 && tmp[n - 1] == '/')
        tmp[--n] = '\0';
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

int as_find_template_file(const char* rel_path, char* out, size_t cap) {
    if (!rel_path || !rel_path[0] || !out || cap == 0)
        return -1;
    const char* dirs[] = {
        getenv("DWM_MODERN_CONFIG_DIR"),
        "./config",
        "/usr/local/share/dwm-modern",
        "/usr/share/dwm-modern"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (!dirs[i] || !dirs[i][0])
            continue;
        int n = snprintf(out, cap, "%s/%s", dirs[i], rel_path);
        if (n > 0 && (size_t) n < cap && access(out, R_OK) == 0)
            return 0;
    }
    out[0] = '\0';
    return -1;
}

static void sb_reserve(as_strbuf* sb, size_t extra) {
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap)
        return;
    size_t ncap = sb->cap ? sb->cap * 2 : 256;
    while (ncap < need)
        ncap *= 2;
    sb->data = as_xrealloc(sb->data, ncap);
    sb->cap = ncap;
}

void as_sb_init(as_strbuf* sb, size_t init_cap) {
    sb->cap = init_cap ? init_cap : 256;
    sb->data = as_xmalloc(sb->cap);
    sb->data[0] = '\0';
    sb->len = 0;
}

void as_sb_free(as_strbuf* sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void as_sb_append(as_strbuf* sb, const char* s, size_t len) {
    sb_reserve(sb, len);
    memcpy(sb->data + sb->len, s, len);
    sb->len += len;
    sb->data[sb->len] = '\0';
}

void as_sb_append_cstr(as_strbuf* sb, const char* s) {
    as_sb_append(sb, s, strlen(s));
}

void as_sb_appendf(as_strbuf* sb, const char* fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        sb_reserve(sb, (size_t) n);
        vsnprintf(sb->data + sb->len, (size_t) n + 1, fmt, ap2);
        sb->len += (size_t) n;
    }
    va_end(ap2);
}

void as_sb_append_json_str(as_strbuf* sb, const char* s) {
    as_sb_append(sb, "\"", 1);
    if (s) {
        for (const unsigned char* p = (const unsigned char*) s; *p; p++) {
            switch (*p) {
            case '"': as_sb_append(sb, "\\\"", 2); break;
            case '\\': as_sb_append(sb, "\\\\", 2); break;
            case '\b': as_sb_append(sb, "\\b", 2); break;
            case '\f': as_sb_append(sb, "\\f", 2); break;
            case '\n': as_sb_append(sb, "\\n", 2); break;
            case '\r': as_sb_append(sb, "\\r", 2); break;
            case '\t': as_sb_append(sb, "\\t", 2); break;
            default:
                if (*p < 0x20)
                    as_sb_appendf(sb, "\\u%04x", *p);
                else
                    as_sb_append(sb, (const char*) p, 1);
                break;
            }
        }
    }
    as_sb_append(sb, "\"", 1);
}

static int
cmp_cand(const void* a, const void* b) {
    return strcmp(((const AsPathCand*) a)->name, ((const AsPathCand*) b)->name);
}

static void
path_expand(const char* token, char* expanded, size_t cap) {
    const char* home = getenv("HOME");
    if (token[0] == '~' && (token[1] == '/' || token[1] == '\0') && home && home[0]) {
        if (token[1] == '\0')
            snprintf(expanded, cap, "%s/", home);
        else
            snprintf(expanded, cap, "%s%s", home, token + 1);
        return;
    }
    snprintf(expanded, cap, "%s", token);
}

static void
path_segment_prefix(const char* token, char* prefix, size_t cap) {
    if (token[0] == '~' && token[1] == '\0') {
        snprintf(prefix, cap, "~/");
        return;
    }
    const char* slash = strrchr(token, '/');
    if (!slash) {
        if (cap > 0) prefix[0] = '\0';
        return;
    }
    size_t len = (size_t) (slash - token + 1);
    if (len >= cap) len = cap - 1;
    memcpy(prefix, token, len);
    prefix[len] = '\0';
}

static void
path_build_token(const char* token, const char* seg, int is_dir, char* out, size_t cap) {
    char prefix[512];
    path_segment_prefix(token, prefix, sizeof(prefix));
    snprintf(out, cap, "%s%s%s", prefix, seg, is_dir ? "/" : "");
}

int as_path_scan(const char* token, AsPathCands* out) {
    memset(out, 0, sizeof(*out));
    out->sel = -1;
    if (!token)
        return 0;

    char expanded[512];
    path_expand(token, expanded, sizeof(expanded));
    char dir_path[512] = ".";
    const char* slash = strrchr(expanded, '/');
    if (slash) {
        size_t dlen = (size_t) (slash - expanded);
        if (dlen == 0) {
            snprintf(dir_path, sizeof(dir_path), "/");
        } else {
            if (dlen >= sizeof(dir_path)) dlen = sizeof(dir_path) - 1;
            memcpy(dir_path, expanded, dlen);
            dir_path[dlen] = '\0';
        }
        snprintf(out->base, sizeof(out->base), "%.255s", slash + 1);
    } else {
        snprintf(out->base, sizeof(out->base), "%.255s", expanded);
    }

    DIR* d = opendir(dir_path);
    if (!d)
        return 0;

    size_t blen = strlen(out->base);
    int n = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) && n < AS_PATH_MAX_CAND) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (ent->d_name[0] == '.' && out->base[0] != '.')
            continue;
        if (strncmp(ent->d_name, out->base, blen) != 0)
            continue;
        char full[1024];
        if (strcmp(dir_path, "/") == 0)
            snprintf(full, sizeof(full), "/%s", ent->d_name);
        else
            snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        struct stat st;
        int is_dir = (stat(full, &st) == 0 && S_ISDIR(st.st_mode));
        snprintf(out->entries[n].name, sizeof(out->entries[n].name), "%s", ent->d_name);
        out->entries[n].is_dir = (unsigned char) is_dir;
        n++;
    }
    closedir(d);
    if (n == 0)
        return 0;

    qsort(out->entries, (size_t) n, sizeof(AsPathCand), cmp_cand);
    size_t lcp = strlen(out->entries[0].name);
    for (int i = 1; i < n; i++) {
        size_t k = 0;
        while (k < lcp && out->entries[0].name[k] == out->entries[i].name[k])
            k++;
        lcp = k;
    }
    if (lcp >= sizeof(out->lcp)) lcp = sizeof(out->lcp) - 1;
    memcpy(out->lcp, out->entries[0].name, lcp);
    out->lcp[lcp] = '\0';
    out->n = n;
    out->sel = -1;
    out->has_list = 1;
    return n;
}

void as_path_clear(AsPathCands* c) {
    c->n = 0;
    c->sel = -1;
    c->has_list = 0;
}

void as_path_select(AsPathCands* c, int delta) {
    if (!c->has_list || c->n <= 0)
        return;
    if (c->sel < 0)
        c->sel = (delta > 0) ? 0 : (c->n - 1);
    else
        c->sel = ((c->sel + delta) % c->n + c->n) % c->n;
}

int as_path_tab(const char* token, char* out_token, size_t cap, AsPathCands* c) {
    snprintf(out_token, cap, "%s", token ? token : "");
    if (!token)
        return 0;

    if (c->has_list && c->sel >= 0 && c->sel < c->n) {
        AsPathCand chosen = c->entries[c->sel];
        path_build_token(token, chosen.name, chosen.is_dir, out_token, cap);
        if (chosen.is_dir)
            as_path_scan(out_token, c);
        else
            as_path_clear(c);
        return 1;
    }

    int n = as_path_scan(token, c);
    if (n == 0) {
        as_path_clear(c);
        return 0;
    }
    if (n == 1) {
        AsPathCand chosen = c->entries[0];
        path_build_token(token, chosen.name, chosen.is_dir, out_token, cap);
        if (chosen.is_dir)
            as_path_scan(out_token, c);
        else
            as_path_clear(c);
        return 1;
    }
    if (strlen(c->lcp) > strlen(c->base))
        path_build_token(token, c->lcp, 0, out_token, cap);
    c->has_list = 1;
    c->sel = -1;
    return 1;
}

int as_path_window_start(const AsPathCands* c, const int* widths, int avail, int gap) {
    if (!c->has_list || c->n <= 0 || c->sel < 0)
        return 0;
    int start = 0;
    for (;;) {
        int total = 0;
        for (int i = start; i <= c->sel && i < c->n; i++)
            total += widths[i] + (i > start ? gap : 0);
        if (total <= avail || start >= c->sel)
            break;
        start++;
    }
    return start;
}
