#ifndef ASUCKLESS_COMMON_IPC_H
#define ASUCKLESS_COMMON_IPC_H

#include <stddef.h>
#include <stdint.h>

#define AS_RUNTIME_SUBDIR "dwm-modern"
#define AS_SOCK_DWM "dwm.sock"
#define AS_SOCK_CORE "core.sock"
#define AS_SOCK_CLIP "clip.sock"
#define AS_ATOM_STATE "_DWM_MODERN_STATE"

#define AS_MAX_TAGS 31
#define AS_WATCHDOG_INTERVAL_MS 2000
#define AS_WATCHDOG_MAX_MISS 3
#define AS_CIRCUIT_WINDOW_MS 10000
#define AS_CIRCUIT_MAX_FAILS 3
#define AS_IPC_LINE_MAX 4096

_Static_assert(AS_MAX_TAGS >= 1 && AS_MAX_TAGS <= 31, "tag mask must fit in uint32_t");
_Static_assert(AS_WATCHDOG_MAX_MISS >= 1, "watchdog miss threshold must be positive");
_Static_assert(AS_CIRCUIT_MAX_FAILS >= 1, "circuit breaker threshold must be positive");
_Static_assert(AS_IPC_LINE_MAX >= 256, "IPC line buffer too small");

typedef struct {
    char buf[AS_IPC_LINE_MAX];
    size_t len;
    int overflow;
} as_ipc_linebuf;

int as_runtime_dir(char* buf, size_t cap);
int as_sock_path(const char* sock_name, char* buf, size_t cap);
int as_ipc_listen(const char* sock_name, char* out_path, size_t out_cap);
int as_ipc_connect(const char* sock_name, int nonblock);

void as_ipc_linebuf_init(as_ipc_linebuf* lb);
/* Returns >0 bytes read, 0 on EOF, -1 on EAGAIN, -2 on error. */
int as_ipc_linebuf_read(as_ipc_linebuf* lb, int fd);
/* Extracts next '\n'-terminated line into out (without CR/LF). Returns 1 if a line was extracted, 0 if none ready, -1 if an overlong line was discarded. */
int as_ipc_linebuf_next(as_ipc_linebuf* lb, char* out, size_t cap);

#endif
