/* dwm-ctl - dwm-modern command-line control client for dwm.sock and core.sock. */
#include "common/ipc.h"
#include "common/util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
usage(void) {
    fprintf(stderr,
            "usage:\n"
            "  dwm-ctl wm <cmd...>\n"
            "  dwm-ctl cfg <get <key> | set <key> <val> | reload>\n"
            "  dwm-ctl svc <status | start <name> | stop <name> | restart <name>>\n"
            "  dwm-ctl action <target> [args...]\n"
            "  dwm-ctl lock-enter | lock-exit\n"
            "  dwm-ctl menu\n");
}

static int
send_ipc_line(const char* sock_name, const char* line) {
    int fd = as_ipc_connect(sock_name, 0);
    if (fd < 0) {
        fprintf(stderr, "dwm-ctl: cannot connect to %s: %s\n", sock_name, strerror(errno));
        return EXIT_FAILURE;
    }

    char buf[AS_IPC_LINE_MAX];
    int n = snprintf(buf, sizeof(buf), "%s\n", line);
    if (n <= 0 || (size_t) n >= sizeof(buf)) {
        fprintf(stderr, "dwm-ctl: command too long\n");
        close(fd);
        return EXIT_FAILURE;
    }

    if (as_write_all(fd, buf, (size_t) n) != 0) {
        fprintf(stderr, "dwm-ctl: write failed: %s\n", strerror(errno));
        close(fd);
        return EXIT_FAILURE;
    }

    char resp[AS_IPC_LINE_MAX];
    size_t rlen = 0;
    while (rlen + 1 < sizeof(resp)) {
        ssize_t r = read(fd, resp + rlen, sizeof(resp) - 1 - rlen);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        rlen += (size_t) r;
        resp[rlen] = '\0';
        if (strchr(resp, '\n'))
            break;
    }
    close(fd);

    if (rlen == 0) {
        fprintf(stderr, "dwm-ctl: empty reply\n");
        return EXIT_FAILURE;
    }
    fputs(resp, stdout);
    return strncmp(resp, "ok", 2) == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int
join_args(char* out, size_t cap, int argc, char** argv, int start) {
    size_t pos = 0;
    out[0] = '\0';
    for (int i = start; i < argc; i++) {
        int n = snprintf(out + pos, cap - pos, "%s%s", (i > start) ? " " : "", argv[i]);
        if (n < 0 || (size_t) n >= cap - pos)
            return -1;
        pos += (size_t) n;
    }
    return 0;
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        usage();
        return EXIT_FAILURE;
    }

    char line[AS_IPC_LINE_MAX];
    if (strcmp(argv[1], "wm") == 0) {
        if (argc < 3 || join_args(line, sizeof(line), argc, argv, 2) != 0) {
            usage();
            return EXIT_FAILURE;
        }
        return send_ipc_line(AS_SOCK_DWM, line);
    }

    if (strcmp(argv[1], "cfg") == 0 ||
        strcmp(argv[1], "svc") == 0 ||
        strcmp(argv[1], "action") == 0) {
        if (argc < 3 || join_args(line, sizeof(line), argc, argv, 1) != 0) {
            usage();
            return EXIT_FAILURE;
        }
        return send_ipc_line(AS_SOCK_CORE, line);
    }

    if (strcmp(argv[1], "lock-enter") == 0)
        return send_ipc_line(AS_SOCK_CORE, "lock_enter");
    if (strcmp(argv[1], "lock-exit") == 0)
        return send_ipc_line(AS_SOCK_CORE, "lock_exit");

    if (strcmp(argv[1], "menu") == 0) {
        int fd = as_ipc_connect("menu.sock", 0);
        if (fd < 0) {
            fprintf(stderr, "dwm-ctl menu: cannot connect to menu.sock: %s\n", strerror(errno));
            return EXIT_FAILURE;
        }
        char buf[4096];
        for (;;) {
            ssize_t r = read(STDIN_FILENO, buf, sizeof(buf));
            if (r < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (r == 0)
                break;
            if (as_write_all(fd, buf, (size_t) r) != 0)
                break;
        }
        as_write_all(fd, "\n", 1);
        char resp[512];
        size_t pos = 0;
        while (pos < sizeof(resp) - 1) {
            ssize_t n = read(fd, resp + pos, sizeof(resp) - 1 - pos);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (n == 0)
                break;
            pos += (size_t) n;
            if (memchr(resp, '\n', pos))
                break;
        }
        close(fd);
        if (pos == 0)
            return EXIT_FAILURE;
        resp[pos] = '\0';
        fputs(resp, stdout);
        return EXIT_SUCCESS;
    }

    usage();
    return EXIT_FAILURE;
}
