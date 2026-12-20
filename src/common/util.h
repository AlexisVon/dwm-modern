#ifndef ASUCKLESS_COMMON_UTIL_H
#define ASUCKLESS_COMMON_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} as_strbuf;

uint64_t as_now_ms(void);

void* as_xmalloc(size_t size);
void* as_xcalloc(size_t nmemb, size_t size);
void* as_xrealloc(void* ptr, size_t size);
char* as_xstrdup(const char* s);

void as_log(const char* tag, const char* fmt, ...);
void as_die(const char* tag, const char* fmt, ...);

int as_set_nonblock(int fd);
int as_set_cloexec(int fd);
int as_write_all(int fd, const void* buf, size_t len);
int as_write_all_timeout(int fd, const void* buf, size_t len, int timeout_ms);
void as_user_config_dir(char* buf, size_t cap);
int as_ensure_dir(const char* path, mode_t mode);
int as_find_template_file(const char* rel_path, char* out, size_t cap);

void as_sb_init(as_strbuf* sb, size_t init_cap);
void as_sb_free(as_strbuf* sb);
void as_sb_append(as_strbuf* sb, const char* s, size_t len);
void as_sb_append_cstr(as_strbuf* sb, const char* s);
void as_sb_appendf(as_strbuf* sb, const char* fmt, ...);
void as_sb_append_json_str(as_strbuf* sb, const char* s);

#define AS_PATH_MAX_CAND 256

typedef struct {
    char name[256];
    unsigned char is_dir;
} AsPathCand;

typedef struct {
    AsPathCand entries[AS_PATH_MAX_CAND];
    int n;
    int sel; /* -1 = no selection */
    int has_list; /* entries currently displayed */
    char base[256];
    char lcp[256];
} AsPathCands;

int as_path_scan(const char* token, AsPathCands* out);
void as_path_clear(AsPathCands* c);
void as_path_select(AsPathCands* c, int delta);
int as_path_tab(const char* token, char* out_token, size_t cap, AsPathCands* c);
int as_path_window_start(const AsPathCands* c, const int* widths, int avail, int gap);

#endif
