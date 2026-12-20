#include "common/ipc.h"
#include "common/util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

int as_runtime_dir(char* buf, size_t cap) {
    const char* xdg = getenv("XDG_RUNTIME_DIR");
    int n;
    if (xdg && xdg[0] == '/')
        n = snprintf(buf, cap, "%s/%s", xdg, AS_RUNTIME_SUBDIR);
    else
        n = snprintf(buf, cap, "/tmp/%s-%u", AS_RUNTIME_SUBDIR, (unsigned) getuid());

    if (n < 0 || (size_t) n >= cap)
        return -1;

    if (mkdir(buf, 0700) != 0 && errno != EEXIST)
        return -1;

    struct stat st;
    if (lstat(buf, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid())
        return -1;
    if ((st.st_mode & 0777) != 0700 && chmod(buf, 0700) != 0)
        return -1;

    return 0;
}

int as_sock_path(const char* sock_name, char* buf, size_t cap) {
    char dir[256];
    if (as_runtime_dir(dir, sizeof(dir)) != 0)
        return -1;

    int n = snprintf(buf, cap, "%s/%s", dir, sock_name);
    if (n < 0 || (size_t) n >= cap)
        return -1;

    struct sockaddr_un dummy;
    if ((size_t) n >= sizeof(dummy.sun_path))
        return -1;

    return 0;
}

int as_ipc_listen(const char* sock_name, char* out_path, size_t out_cap) {
    char path[sizeof(((struct sockaddr_un*) 0)->sun_path)];
    if (as_sock_path(sock_name, path, sizeof(path)) != 0)
        return -1;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (as_set_cloexec(fd) != 0 || as_set_nonblock(fd) != 0) {
        close(fd);
        return -1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);

    unlink(path);
    if (bind(fd, (struct sockaddr*) &addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    chmod(path, 0600);
    if (listen(fd, 16) != 0) {
        unlink(path);
        close(fd);
        return -1;
    }

    if (out_path && out_cap > 0) {
        size_t plen = strlen(path);
        if (plen >= out_cap) {
            unlink(path);
            close(fd);
            return -1;
        }
        memcpy(out_path, path, plen + 1);
    }
    return fd;
}

int as_ipc_connect(const char* sock_name, int nonblock) {
    char path[sizeof(((struct sockaddr_un*) 0)->sun_path)];
    if (as_sock_path(sock_name, path, sizeof(path)) != 0)
        return -1;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (as_set_cloexec(fd) != 0 || (nonblock && as_set_nonblock(fd) != 0)) {
        close(fd);
        return -1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);

    if (connect(fd, (struct sockaddr*) &addr, sizeof(addr)) != 0) {
        if (!(nonblock && errno == EINPROGRESS)) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

void as_ipc_linebuf_init(as_ipc_linebuf* lb) {
    lb->len = 0;
    lb->overflow = 0;
}

int as_ipc_linebuf_read(as_ipc_linebuf* lb, int fd) {
    if (lb->len >= sizeof(lb->buf)) {
        /* Discard bytes until newline when overflowing. */
        char tmp[256];
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n < 0)
            return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? -1 : -2;
        if (n == 0)
            return 0;
        char* nl = memchr(tmp, '\n', (size_t) n);
        if (nl) {
            lb->overflow = 1;
            size_t rem = (size_t) (tmp + n - (nl + 1));
            memcpy(lb->buf, nl + 1, rem);
            lb->len = rem;
        }
        return (int) n;
    }

    ssize_t n = read(fd, lb->buf + lb->len, sizeof(lb->buf) - lb->len);
    if (n < 0)
        return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? -1 : -2;
    if (n == 0)
        return 0;
    lb->len += (size_t) n;
    return (int) n;
}

int as_ipc_linebuf_next(as_ipc_linebuf* lb, char* out, size_t cap) {
    if (lb->overflow) {
        lb->overflow = 0;
        return -1;
    }
    char* nl = memchr(lb->buf, '\n', lb->len);
    if (!nl)
        return 0;

    size_t line_len = (size_t) (nl - lb->buf);
    size_t copy_len = line_len;
    if (copy_len > 0 && lb->buf[copy_len - 1] == '\r')
        copy_len--;

    size_t rem = lb->len - (line_len + 1);
    if (copy_len >= cap) {
        memmove(lb->buf, nl + 1, rem);
        lb->len = rem;
        return -1;
    }

    memcpy(out, lb->buf, copy_len);
    out[copy_len] = '\0';
    memmove(lb->buf, nl + 1, rem);
    lb->len = rem;
    return 1;
}
