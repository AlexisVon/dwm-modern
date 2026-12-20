#include "clip/clip.h"
#include "common/ipc.h"
#include "common/util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int
read_exact(int fd, uint8_t* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            return -1;
        got += (size_t) r;
    }
    return 0;
}

static int
read_line(int fd, char* buf, size_t cap) {
    size_t len = 0;
    while (len + 1 < cap) {
        char ch;
        ssize_t r = read(fd, &ch, 1);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            break;
        if (ch == '\n') {
            buf[len] = '\0';
            return (int) len;
        }
        if (ch != '\r')
            buf[len++] = ch;
    }
    buf[len] = '\0';
    return len > 0 ? (int) len : -1;
}

int clip_ipc_put(const char* mime, const uint8_t* data, size_t len, uint64_t* out_id) {
    int fd = as_ipc_connect(AS_SOCK_CLIP, 0);
    if (fd < 0)
        return -1;

    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr), "PUT %s %zu\n", mime ? mime : "text/plain", len);
    if (n <= 0 || (size_t) n >= sizeof(hdr) ||
        as_write_all(fd, hdr, (size_t) n) != 0 ||
        (len > 0 && as_write_all(fd, data, len) != 0)) {
        close(fd);
        return -1;
    }

    char resp[256];
    int rl = read_line(fd, resp, sizeof(resp));
    close(fd);
    if (rl < 0 || strncmp(resp, "ok", 2) != 0)
        return -1;
    if (out_id && resp[2] == ' ')
        *out_id = strtoull(resp + 3, NULL, 10);
    return 0;
}

int clip_ipc_get(uint64_t id, char* out_mime, size_t mime_cap, uint8_t** out_data, size_t* out_len) {
    int fd = as_ipc_connect(AS_SOCK_CLIP, 0);
    if (fd < 0)
        return -1;

    char cmd[64];
    int n = id ? snprintf(cmd, sizeof(cmd), "GET %llu\n", (unsigned long long) id)
               : snprintf(cmd, sizeof(cmd), "GET 0\n");
    if (as_write_all(fd, cmd, (size_t) n) != 0) {
        close(fd);
        return -1;
    }

    char hdr[256];
    if (read_line(fd, hdr, sizeof(hdr)) < 0 || strncmp(hdr, "ok ", 3) != 0) {
        close(fd);
        return -1;
    }

    char mime[128];
    unsigned long long dlen = 0;
    if (sscanf(hdr + 3, "%127s %llu", mime, &dlen) != 2 || dlen > ACLIP_MAX_ITEM_BYTES) {
        close(fd);
        return -1;
    }

    uint8_t* buf = as_xmalloc((size_t) dlen + 1);
    if (dlen > 0 && read_exact(fd, buf, (size_t) dlen) != 0) {
        free(buf);
        close(fd);
        return -1;
    }
    buf[dlen] = '\0';
    close(fd);

    if (out_mime && mime_cap > 0)
        snprintf(out_mime, mime_cap, "%s", mime);
    *out_data = buf;
    *out_len = (size_t) dlen;
    return 0;
}

static uint8_t*
read_stdin_all(size_t* out_len) {
    size_t cap = 4096, len = 0;
    uint8_t* buf = as_xmalloc(cap);
    for (;;) {
        if (len == cap) {
            if (cap >= ACLIP_MAX_ITEM_BYTES) {
                free(buf);
                return NULL;
            }
            cap *= 2;
            if (cap > ACLIP_MAX_ITEM_BYTES)
                cap = ACLIP_MAX_ITEM_BYTES;
            buf = as_xrealloc(buf, cap);
        }
        ssize_t r = read(STDIN_FILENO, buf + len, cap - len);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            return NULL;
        }
        if (r == 0)
            break;
        len += (size_t) r;
    }
    *out_len = len;
    return buf;
}

int clip_cli_run(int argc, char** argv) {
    const char* sub = argv[0];

    if (strcmp(sub, "put") == 0) {
        const char* mime = (argc >= 2) ? argv[1] : "text/plain";
        size_t len = 0;
        uint8_t* data = read_stdin_all(&len);
        if (!data) {
            fprintf(stderr, "dwm-clip put: failed reading stdin\n");
            return EXIT_FAILURE;
        }
        uint64_t id = 0;
        int rc = clip_ipc_put(mime, data, len, &id);
        free(data);
        if (rc != 0) {
            fprintf(stderr, "dwm-clip put: daemon unreachable or rejected\n");
            return EXIT_FAILURE;
        }
        printf("%llu\n", (unsigned long long) id);
        return EXIT_SUCCESS;
    }

    if (strcmp(sub, "get") == 0) {
        uint64_t id = (argc >= 2) ? strtoull(argv[1], NULL, 10) : 0;
        uint8_t* data = NULL;
        size_t len = 0;
        if (clip_ipc_get(id, NULL, 0, &data, &len) != 0) {
            fprintf(stderr, "dwm-clip get: not found\n");
            return EXIT_FAILURE;
        }
        int rc = (len == 0 || as_write_all(STDOUT_FILENO, data, len) == 0)
                     ? EXIT_SUCCESS
                     : EXIT_FAILURE;
        free(data);
        return rc;
    }

    int fd = as_ipc_connect(AS_SOCK_CLIP, 0);
    if (fd < 0) {
        fprintf(stderr, "dwm-clip: cannot connect to %s: %s\n", AS_SOCK_CLIP, strerror(errno));
        return EXIT_FAILURE;
    }

    char cmd[512];
    if (strcmp(sub, "list") == 0) {
        snprintf(cmd, sizeof(cmd), "LIST\n");
        if (as_write_all(fd, cmd, strlen(cmd)) != 0) {
            close(fd);
            return EXIT_FAILURE;
        }
        char hdr[128];
        if (read_line(fd, hdr, sizeof(hdr)) < 0 || strncmp(hdr, "ok ", 3) != 0) {
            close(fd);
            return EXIT_FAILURE;
        }
        int count = atoi(hdr + 3);
        char line[512];
        for (int i = 0; i < count; i++) {
            if (read_line(fd, line, sizeof(line)) < 0)
                break;
            puts(line);
        }
        close(fd);
        return EXIT_SUCCESS;
    }

    if (strcmp(sub, "select") == 0) {
        if (argc < 2) {
            close(fd);
            fprintf(stderr, "usage: dwm-clip select <id>\n");
            return EXIT_FAILURE;
        }
        snprintf(cmd, sizeof(cmd), "SELECT %s\n", argv[1]);
    } else if (strcmp(sub, "save") == 0) {
        if (argc < 3) {
            close(fd);
            fprintf(stderr, "usage: dwm-clip save <id> <path>\n");
            return EXIT_FAILURE;
        }
        snprintf(cmd, sizeof(cmd), "SAVE %s %s\n", argv[1], argv[2]);
    } else if (strcmp(sub, "clear") == 0) {
        snprintf(cmd, sizeof(cmd), "CLEAR\n");
    } else {
        close(fd);
        return EXIT_FAILURE;
    }

    if (as_write_all(fd, cmd, strlen(cmd)) != 0) {
        close(fd);
        return EXIT_FAILURE;
    }
    char resp[256];
    int rl = read_line(fd, resp, sizeof(resp));
    close(fd);
    if (rl < 0)
        return EXIT_FAILURE;
    puts(resp);
    return strncmp(resp, "ok", 2) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
