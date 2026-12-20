/* dwm-clip daemon - Pure RAM clipboard ring buffer + XFixes CLIPBOARD owner & INCR handler. */
#include "clip/clip.h"
#include "common/ipc.h"
#include "common/util.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>

#define MAX_CLIP_CLIENTS 16

typedef struct ClipEntry {
    uint64_t id;
    uint64_t hash;
    char mime[64];
    uint8_t* data;
    size_t len;
    int img_w;
    int img_h;
    time_t created_at;
    struct ClipEntry* prev;
    struct ClipEntry* next;
} ClipEntry;

typedef enum {
    CliCmd = 0,
    CliPutPayload = 1
} CliState;

typedef struct {
    int fd;
    CliState state;
    as_ipc_linebuf lb;
    char put_mime[64];
    uint8_t* put_buf;
    size_t put_len;
    size_t put_got;
} ClipClient;

typedef struct {
    int active;
    Window src_win;
    Atom target;
    char mime[64];
    uint8_t* buf;
    size_t len;
    size_t cap;
    uint64_t last_activity_ms;
} IncrState;

static Display* dpy = NULL;
static Window clip_win = None;
static int xfixes_event_base = 0;

static Atom atom_clipboard, atom_targets, atom_utf8, atom_png, atom_incr, atom_prop;

static volatile sig_atomic_t running = 1;
static int listen_fd = -1;
static char clip_sock_path[256];
static ClipClient clients[MAX_CLIP_CLIENTS];

static ClipEntry* head = NULL; /* newest */
static ClipEntry* tail = NULL; /* oldest */
static size_t entry_count = 0;
static size_t total_bytes = 0;
static size_t max_items = ACLIP_DEFAULT_MAX_ITEMS;
static size_t max_bytes = ACLIP_DEFAULT_MAX_BYTES;
static uint64_t next_id = 1;

static IncrState incr_st;

static void
sighandler(int sig) {
    (void) sig;
    running = 0;
}

static uint64_t
fnv1a_64(const char* mime, const uint8_t* data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char* p = (const unsigned char*) mime; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    h ^= 0xff;
    h *= 1099511628211ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void
entry_unlink(ClipEntry* e) {
    if (e->prev)
        e->prev->next = e->next;
    else
        head = e->next;
    if (e->next)
        e->next->prev = e->prev;
    else
        tail = e->prev;
    e->prev = e->next = NULL;
}

static void
entry_push_front(ClipEntry* e) {
    e->prev = NULL;
    e->next = head;
    if (head)
        head->prev = e;
    else
        tail = e;
    head = e;
}

static void
entry_free(ClipEntry* e) {
    free(e->data);
    free(e);
}

static void
enforce_limits(void) {
    while (tail && (entry_count > max_items || total_bytes > max_bytes)) {
        if (tail == head && entry_count == 1 && total_bytes <= ACLIP_MAX_ITEM_BYTES)
            break;
        ClipEntry* old = tail;
        entry_unlink(old);
        entry_count--;
        total_bytes -= old->len;
        entry_free(old);
    }
}

static void
claim_clipboard(void) {
    if (dpy && clip_win != None) {
        XSetSelectionOwner(dpy, atom_clipboard, clip_win, CurrentTime);
        XFlush(dpy);
    }
}

static ClipEntry*
history_find(uint64_t id) {
    if (id == 0)
        return head;
    for (ClipEntry* e = head; e; e = e->next)
        if (e->id == id)
            return e;
    return NULL;
}

static void
parse_png_dims(const uint8_t* data, size_t len, int* out_w, int* out_h) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (len >= 24 && memcmp(data, sig, 8) == 0 && memcmp(data + 12, "IHDR", 4) == 0) {
        uint32_t w = ((uint32_t) data[16] << 24) | ((uint32_t) data[17] << 16) |
                     ((uint32_t) data[18] << 8) | (uint32_t) data[19];
        uint32_t h = ((uint32_t) data[20] << 24) | ((uint32_t) data[21] << 16) |
                     ((uint32_t) data[22] << 8) | (uint32_t) data[23];
        *out_w = (int) w;
        *out_h = (int) h;
    }
}

static uint64_t
history_store(const char* mime, const uint8_t* data, size_t len, int take_ownership) {
    if (len == 0 || len > ACLIP_MAX_ITEM_BYTES)
        return 0;

    uint64_t h = fnv1a_64(mime, data, len);
    for (ClipEntry* e = head; e; e = e->next) {
        if (e->hash == h && e->len == len && strcmp(e->mime, mime) == 0 &&
            memcmp(e->data, data, len) == 0) {
            e->created_at = time(NULL);
            if (e != head) {
                entry_unlink(e);
                entry_push_front(e);
            }
            if (take_ownership)
                claim_clipboard();
            return e->id;
        }
    }

    ClipEntry* e = as_xcalloc(1, sizeof(ClipEntry));
    e->id = next_id++;
    e->hash = h;
    snprintf(e->mime, sizeof(e->mime), "%s", mime);
    e->data = as_xmalloc(len);
    memcpy(e->data, data, len);
    e->len = len;
    e->created_at = time(NULL);
    if (strcmp(mime, "image/png") == 0)
        parse_png_dims(data, len, &e->img_w, &e->img_h);

    entry_push_front(e);
    entry_count++;
    total_bytes += len;
    enforce_limits();

    if (take_ownership)
        claim_clipboard();
    return e->id;
}

static void
history_clear(void) {
    while (head) {
        ClipEntry* e = head;
        head = e->next;
        entry_free(e);
    }
    tail = NULL;
    entry_count = 0;
    total_bytes = 0;
}

/* ---------- X11 Selection & INCR state machine ---------- */

static int
clip_xerr_handler(Display* disp, XErrorEvent* ee) {
    (void) disp;
    if (ee->error_code != BadWindow && ee->error_code != BadDrawable)
        as_log("dwm-clip", "ignored X error code=%d req=%d", ee->error_code, ee->request_code);
    return 0;
}

static void
incr_reset(void) {
    if (incr_st.active && incr_st.src_win != None && dpy)
        XSelectInput(dpy, incr_st.src_win, NoEventMask);
    free(incr_st.buf);
    memset(&incr_st, 0, sizeof(incr_st));
}

static void
request_clipboard_targets(void) {
    incr_reset();
    XDeleteProperty(dpy, clip_win, atom_prop);
    XConvertSelection(dpy, atom_clipboard, atom_targets, atom_prop, clip_win, CurrentTime);
    XFlush(dpy);
}

static void
handle_selection_notify(XSelectionEvent* sev) {
    if (sev->property == None)
        return;

    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char* prop = NULL;

    if (XGetWindowProperty(dpy, clip_win, atom_prop, 0, ACLIP_MAX_ITEM_BYTES / 4, True,
                           AnyPropertyType, &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) != Success)
        return;
    if (!prop)
        return;

    if (sev->target == atom_targets && actual_type == XA_ATOM && actual_fmt == 32) {
        Atom* atoms = (Atom*) prop;
        Atom chosen = None;
        for (unsigned long i = 0; i < nitems; i++) {
            if (atoms[i] == atom_png) {
                chosen = atom_png;
                break;
            }
        }
        if (chosen == None) {
            for (unsigned long i = 0; i < nitems; i++) {
                if (atoms[i] == atom_utf8) {
                    chosen = atom_utf8;
                    break;
                }
            }
        }
        if (chosen == None) {
            for (unsigned long i = 0; i < nitems; i++) {
                if (atoms[i] == XA_STRING) {
                    chosen = XA_STRING;
                    break;
                }
            }
        }
        XFree(prop);
        if (chosen != None) {
            XConvertSelection(dpy, atom_clipboard, chosen, atom_prop, clip_win, CurrentTime);
            XFlush(dpy);
        }
        return;
    }

    const char* mime = (sev->target == atom_png) ? "image/png" : "text/plain";
    if (actual_type == atom_incr) {
        incr_reset();
        incr_st.active = 1;
        incr_st.src_win = XGetSelectionOwner(dpy, atom_clipboard);
        incr_st.target = sev->target;
        snprintf(incr_st.mime, sizeof(incr_st.mime), "%s", mime);
        incr_st.last_activity_ms = as_now_ms();
        if (incr_st.src_win != None)
            XSelectInput(dpy, incr_st.src_win, StructureNotifyMask);
        XFree(prop);
        return;
    }

    if (actual_fmt == 8 && nitems > 0)
        history_store(mime, prop, nitems, 1);

    XFree(prop);
}

static void
handle_incr_property(XPropertyEvent* pev) {
    if (!incr_st.active || pev->window != clip_win ||
        pev->atom != atom_prop || pev->state != PropertyNewValue)
        return;

    Atom actual_type = None;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char* prop = NULL;

    if (XGetWindowProperty(dpy, clip_win, atom_prop, 0, ACLIP_MAX_ITEM_BYTES / 4, True,
                           AnyPropertyType, &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) != Success) {
        incr_reset();
        return;
    }

    incr_st.last_activity_ms = as_now_ms();
    if (nitems == 0) {
        if (prop)
            XFree(prop);
        if (incr_st.len > 0)
            history_store(incr_st.mime, incr_st.buf, incr_st.len, 1);
        incr_reset();
        return;
    }

    if (actual_fmt == 8 && prop) {
        if (incr_st.len + nitems > ACLIP_MAX_ITEM_BYTES) {
            XFree(prop);
            incr_reset();
            return;
        }
        if (incr_st.len + nitems > incr_st.cap) {
            size_t ncap = incr_st.cap ? incr_st.cap * 2 : 65536;
            while (ncap < incr_st.len + nitems)
                ncap *= 2;
            incr_st.buf = as_xrealloc(incr_st.buf, ncap);
            incr_st.cap = ncap;
        }
        memcpy(incr_st.buf + incr_st.len, prop, nitems);
        incr_st.len += nitems;
    }
    if (prop)
        XFree(prop);
}

#define OUT_INCR_CHUNK (128 * 1024)
#define MAX_OUT_INCR 4

typedef struct {
    int active;
    Window req_win;
    Atom prop;
    Atom target;
    uint8_t* data;
    size_t len;
    size_t offset;
    uint64_t last_activity_ms;
} OutIncrState;

static OutIncrState out_incrs[MAX_OUT_INCR];

static void
out_incr_reset(OutIncrState* s) {
    free(s->data);
    memset(s, 0, sizeof(*s));
}

static int
out_incr_start(Window req_win, Atom prop, Atom target, const uint8_t* data, size_t len) {
    int slot = -1;
    uint64_t now = as_now_ms();
    for (int i = 0; i < MAX_OUT_INCR; i++) {
        if (!out_incrs[i].active) {
            slot = i;
            break;
        }
        if (now - out_incrs[i].last_activity_ms > ACLIP_INCR_TIMEOUT_MS) {
            out_incr_reset(&out_incrs[i]);
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -1;
    OutIncrState* s = &out_incrs[slot];
    s->data = as_xmalloc(len);
    memcpy(s->data, data, len);
    s->active = 1;
    s->req_win = req_win;
    s->prop = prop;
    s->target = target;
    s->len = len;
    s->offset = 0;
    s->last_activity_ms = now;
    XSelectInput(dpy, req_win, PropertyChangeMask | StructureNotifyMask);
    unsigned long sz = (unsigned long) len;
    XChangeProperty(dpy, req_win, prop, atom_incr, 32, PropModeReplace,
                    (unsigned char*) &sz, 1);
    return 0;
}

static void
handle_out_incr_property(XPropertyEvent* ev) {
    if (ev->state != PropertyDelete)
        return;
    for (int i = 0; i < MAX_OUT_INCR; i++) {
        OutIncrState* s = &out_incrs[i];
        if (!s->active || ev->window != s->req_win || ev->atom != s->prop)
            continue;
        s->last_activity_ms = as_now_ms();
        if (s->offset >= s->len) {
            XChangeProperty(dpy, s->req_win, s->prop, s->target, 8,
                            PropModeReplace, (const unsigned char*) "", 0);
            out_incr_reset(s);
        } else {
            size_t chunk = s->len - s->offset;
            if (chunk > OUT_INCR_CHUNK)
                chunk = OUT_INCR_CHUNK;
            XChangeProperty(dpy, s->req_win, s->prop, s->target, 8,
                            PropModeReplace, s->data + s->offset, (int) chunk);
            s->offset += chunk;
        }
        XFlush(dpy);
        return;
    }
}

static void
handle_selection_request(XSelectionRequestEvent* req) {
    XSelectionEvent resp;
    memset(&resp, 0, sizeof(resp));
    resp.type = SelectionNotify;
    resp.display = req->display;
    resp.requestor = req->requestor;
    resp.selection = req->selection;
    resp.target = req->target;
    resp.property = None;
    resp.time = req->time;

    Atom prop = (req->property != None) ? req->property : req->target;

    if (head) {
        int is_png = (strcmp(head->mime, "image/png") == 0);
        if (req->target == atom_targets) {
            Atom supported[4];
            int n = 0;
            supported[n++] = atom_targets;
            if (is_png) {
                supported[n++] = atom_png;
            } else {
                supported[n++] = atom_utf8;
                supported[n++] = XA_STRING;
            }
            XChangeProperty(dpy, req->requestor, prop, XA_ATOM, 32,
                            PropModeReplace, (unsigned char*) supported, n);
            resp.property = prop;
        } else if (is_png && req->target == atom_png) {
            if (head->len > OUT_INCR_CHUNK) {
                if (out_incr_start(req->requestor, prop, atom_png, head->data, head->len) == 0)
                    resp.property = prop;
            } else {
                XChangeProperty(dpy, req->requestor, prop, atom_png, 8,
                                PropModeReplace, head->data, (int) head->len);
                resp.property = prop;
            }
        } else if (!is_png && (req->target == atom_utf8 || req->target == XA_STRING)) {
            if (head->len > OUT_INCR_CHUNK) {
                if (out_incr_start(req->requestor, prop, req->target, head->data, head->len) == 0)
                    resp.property = prop;
            } else {
                XChangeProperty(dpy, req->requestor, prop, req->target, 8,
                                PropModeReplace, head->data, (int) head->len);
                resp.property = prop;
            }
        }
    }

    XSendEvent(dpy, req->requestor, False, 0, (XEvent*) &resp);
    XFlush(dpy);
}

static void
handle_xevent(XEvent* ev) {
    if (ev->type == xfixes_event_base + XFixesSelectionNotify) {
        XFixesSelectionNotifyEvent* xev = (XFixesSelectionNotifyEvent*) ev;
        if (xev->selection == atom_clipboard &&
            xev->owner != None && xev->owner != clip_win)
            request_clipboard_targets();
    } else if (ev->type == SelectionNotify) {
        handle_selection_notify(&ev->xselection);
    } else if (ev->type == SelectionRequest) {
        handle_selection_request(&ev->xselectionrequest);
    } else if (ev->type == PropertyNotify) {
        handle_incr_property(&ev->xproperty);
        handle_out_incr_property(&ev->xproperty);
    } else if (ev->type == DestroyNotify) {
        if (incr_st.active && ev->xdestroywindow.window == incr_st.src_win) {
            as_log("dwm-clip", "INCR source window destroyed; freeing partial buffer");
            incr_st.src_win = None;
            incr_reset();
        }
        for (int i = 0; i < MAX_OUT_INCR; i++) {
            if (out_incrs[i].active && out_incrs[i].req_win == ev->xdestroywindow.window)
                out_incr_reset(&out_incrs[i]);
        }
    }
}

/* ---------- clip.sock IPC server ---------- */

static void
close_client(ClipClient* c) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    free(c->put_buf);
    c->put_buf = NULL;
    c->state = CliCmd;
    c->put_len = c->put_got = 0;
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
        for (int i = 0; i < MAX_CLIP_CLIENTS; i++) {
            if (clients[i].fd < 0) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            const char* e = "err too many clients\n";
            as_write_all(cfd, e, strlen(e));
            close(cfd);
            continue;
        }
        clients[slot].fd = cfd;
        clients[slot].state = CliCmd;
        clients[slot].put_buf = NULL;
        clients[slot].put_len = clients[slot].put_got = 0;
        as_ipc_linebuf_init(&clients[slot].lb);
    }
}

static void
reply_str(int fd, const char* s) {
    as_write_all(fd, s, strlen(s));
}

static void
handle_cmd_line(ClipClient* c, const char* line) {
    if (strncmp(line, "PUT ", 4) == 0) {
        char mime[64];
        unsigned long long len = 0;
        if (sscanf(line + 4, "%63s %llu", mime, &len) != 2 || len > ACLIP_MAX_ITEM_BYTES) {
            reply_str(c->fd, "err invalid PUT\n");
            return;
        }
        if (len == 0) {
            reply_str(c->fd, "err empty payload\n");
            return;
        }
        snprintf(c->put_mime, sizeof(c->put_mime), "%s", mime);
        c->put_len = (size_t) len;
        c->put_got = 0;
        c->put_buf = as_xmalloc(c->put_len);
        c->state = CliPutPayload;

        /* Consume any payload bytes already buffered in linebuf */
        if (c->lb.len > 0) {
            size_t take = (c->lb.len < c->put_len) ? c->lb.len : c->put_len;
            memcpy(c->put_buf, c->lb.buf, take);
            c->put_got = take;
            memmove(c->lb.buf, c->lb.buf + take, c->lb.len - take);
            c->lb.len -= take;
        }
        if (c->put_got == c->put_len) {
            uint64_t id = history_store(c->put_mime, c->put_buf, c->put_len, 1);
            free(c->put_buf);
            c->put_buf = NULL;
            c->state = CliCmd;
            char resp[64];
            snprintf(resp, sizeof(resp), "ok %llu\n", (unsigned long long) id);
            reply_str(c->fd, resp);
        }
        return;
    }

    if (strcmp(line, "LIST") == 0) {
        as_strbuf sb;
        as_sb_init(&sb, 1024);
        as_sb_appendf(&sb, "ok %zu\n", entry_count);
        for (ClipEntry* e = head; e; e = e->next) {
            as_sb_appendf(&sb, "%llu\t%s\t%zu\t",
                          (unsigned long long) e->id, e->mime, e->len);
            if (strncmp(e->mime, "text/", 5) == 0) {
                size_t pmax = e->len < 64 ? e->len : 64;
                for (size_t i = 0; i < pmax; i++) {
                    unsigned char ch = e->data[i];
                    char out = (ch == '\n' || ch == '\r' || ch == '\t') ? ' '
                                                                        : (ch < 0x20 ? ' ' : (char) ch);
                    as_sb_append(&sb, &out, 1);
                }
            } else if (strcmp(e->mime, "image/png") == 0 && e->img_w > 0 && e->img_h > 0) {
                struct tm tm;
                localtime_r(&e->created_at, &tm);
                char ts[16];
                strftime(ts, sizeof(ts), "%H:%M:%S", &tm);
                as_sb_appendf(&sb, "[PNG %dx%d  %s]", e->img_w, e->img_h, ts);
            } else {
                as_sb_appendf(&sb, "[%s]", e->mime);
            }
            as_sb_append(&sb, "\n", 1);
        }
        if (as_write_all_timeout(c->fd, sb.data, sb.len, 2000) != 0)
            close_client(c);
        as_sb_free(&sb);
        return;
    }

    if (strncmp(line, "GET ", 4) == 0) {
        uint64_t id = strtoull(line + 4, NULL, 10);
        ClipEntry* e = history_find(id);
        if (!e) {
            reply_str(c->fd, "err not found\n");
            return;
        }
        char hdr[128];
        snprintf(hdr, sizeof(hdr), "ok %s %zu\n", e->mime, e->len);
        if (as_write_all_timeout(c->fd, hdr, strlen(hdr), 2000) != 0 ||
            as_write_all_timeout(c->fd, e->data, e->len, 2000) != 0) {
            close_client(c);
        }
        return;
    }

    if (strncmp(line, "SELECT ", 7) == 0) {
        uint64_t id = strtoull(line + 7, NULL, 10);
        ClipEntry* e = history_find(id);
        if (!e) {
            reply_str(c->fd, "err not found\n");
            return;
        }
        if (e != head) {
            entry_unlink(e);
            entry_push_front(e);
        }
        claim_clipboard();
        reply_str(c->fd, "ok\n");
        return;
    }

    if (strncmp(line, "SAVE ", 5) == 0) {
        char* p = (char*) line + 5;
        char* sp = strchr(p, ' ');
        if (!sp) {
            reply_str(c->fd, "err usage: SAVE <id> <path>\n");
            return;
        }
        uint64_t id = strtoull(p, NULL, 10);
        const char* path = sp + 1;
        ClipEntry* e = history_find(id);
        if (!e) {
            reply_str(c->fd, "err not found\n");
            return;
        }
        FILE* fp = fopen(path, "wb");
        if (!fp) {
            reply_str(c->fd, "err cannot open file\n");
            return;
        }
        int ok = (fwrite(e->data, 1, e->len, fp) == e->len);
        if (fclose(fp) != 0)
            ok = 0;
        reply_str(c->fd, ok ? "ok\n" : "err write failed\n");
        return;
    }

    if (strcmp(line, "CLEAR") == 0) {
        history_clear();
        reply_str(c->fd, "ok\n");
        return;
    }

    reply_str(c->fd, "err unknown command\n");
}

static void
read_client(ClipClient* c) {
    for (;;) {
        if (c->state == CliPutPayload) {
            ssize_t r = read(c->fd, c->put_buf + c->put_got, c->put_len - c->put_got);
            if (r < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                    return;
                close_client(c);
                return;
            }
            if (r == 0) {
                close_client(c);
                return;
            }
            c->put_got += (size_t) r;
            if (c->put_got == c->put_len) {
                uint64_t id = history_store(c->put_mime, c->put_buf, c->put_len, 1);
                free(c->put_buf);
                c->put_buf = NULL;
                c->state = CliCmd;
                char resp[64];
                snprintf(resp, sizeof(resp), "ok %llu\n", (unsigned long long) id);
                reply_str(c->fd, resp);
            }
            continue;
        }

        int r = as_ipc_linebuf_read(&c->lb, c->fd);
        if (r == -1)
            return;
        if (r <= 0) {
            close_client(c);
            return;
        }
        char line[AS_IPC_LINE_MAX];
        while (c->state == CliCmd) {
            int got = as_ipc_linebuf_next(&c->lb, line, sizeof(line));
            if (got == 0)
                break;
            if (got < 0) {
                reply_str(c->fd, "err line too long\n");
                continue;
            }
            handle_cmd_line(c, line);
            if (c->fd < 0)
                return;
        }
    }
}

int clip_daemon_run(int argc, char** argv) {
    (void) argc;
    (void) argv;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sighandler;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    for (int i = 0; i < MAX_CLIP_CLIENTS; i++)
        clients[i].fd = -1;

    dpy = XOpenDisplay(NULL);
    if (!dpy)
        as_die("dwm-clip", "cannot open X display");
    XSetErrorHandler(clip_xerr_handler);

    int xfixes_err_base = 0;
    if (!XFixesQueryExtension(dpy, &xfixes_event_base, &xfixes_err_base))
        as_die("dwm-clip", "XFixes extension not available");

    atom_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    atom_targets = XInternAtom(dpy, "TARGETS", False);
    atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    atom_png = XInternAtom(dpy, "image/png", False);
    atom_incr = XInternAtom(dpy, "INCR", False);
    atom_prop = XInternAtom(dpy, "_ACLIP_SEL", False);

    clip_win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), -10, -10, 1, 1, 0, 0, 0);
    XSelectInput(dpy, clip_win, PropertyChangeMask);
    XFixesSelectSelectionInput(dpy, clip_win, atom_clipboard,
                               XFixesSetSelectionOwnerNotifyMask);

    listen_fd = as_ipc_listen(AS_SOCK_CLIP, clip_sock_path, sizeof(clip_sock_path));
    if (listen_fd < 0)
        as_die("dwm-clip", "failed to listen on %s: %s", AS_SOCK_CLIP, strerror(errno));

    int xfd = ConnectionNumber(dpy);
    while (running) {
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            handle_xevent(&ev);
        }
        XFlush(dpy);

        if (incr_st.active && as_now_ms() - incr_st.last_activity_ms >= ACLIP_INCR_TIMEOUT_MS) {
            as_log("dwm-clip", "INCR transfer timed out after %dms; aborting", ACLIP_INCR_TIMEOUT_MS);
            incr_reset();
        }

        struct pollfd pfds[2 + MAX_CLIP_CLIENTS];
        int cmap[MAX_CLIP_CLIENTS];
        nfds_t nfds = 0;

        pfds[nfds].fd = xfd;
        pfds[nfds].events = POLLIN;
        nfds++;

        pfds[nfds].fd = listen_fd;
        pfds[nfds].events = POLLIN;
        nfds++;

        int nc = 0;
        for (int i = 0; i < MAX_CLIP_CLIENTS; i++) {
            if (clients[i].fd >= 0) {
                pfds[nfds].fd = clients[i].fd;
                pfds[nfds].events = POLLIN;
                cmap[nc++] = i;
                nfds++;
            }
        }

        int timeout_ms = incr_st.active ? 500 : 2000;
        int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0 && errno != EINTR)
            break;

        if (pr > 0) {
            if (pfds[1].revents & POLLIN)
                accept_clients();
            for (int k = 0; k < nc; k++) {
                if (pfds[2 + k].revents & (POLLIN | POLLHUP | POLLERR))
                    read_client(&clients[cmap[k]]);
            }
        }
    }

    incr_reset();
    history_clear();
    for (int i = 0; i < MAX_CLIP_CLIENTS; i++)
        close_client(&clients[i]);
    if (listen_fd >= 0)
        close(listen_fd);
    if (clip_sock_path[0] != '\0')
        unlink(clip_sock_path);
    if (clip_win != None)
        XDestroyWindow(dpy, clip_win);
    XCloseDisplay(dpy);
    return EXIT_SUCCESS;
}
