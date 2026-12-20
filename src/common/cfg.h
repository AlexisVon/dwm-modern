#ifndef ASUCKLESS_COMMON_CFG_H
#define ASUCKLESS_COMMON_CFG_H

#include <stddef.h>

typedef struct {
    char* key;
    char* val;
} as_cfg_entry;

typedef struct {
    as_cfg_entry* items;
    size_t count;
    size_t cap;
} as_cfg;

void as_cfg_init(as_cfg* cfg);
void as_cfg_free(as_cfg* cfg);
int as_cfg_load_file(as_cfg* cfg, const char* path);
int as_cfg_save_file(const as_cfg* cfg, const char* path);
void as_cfg_set(as_cfg* cfg, const char* key, const char* val);
const char* as_cfg_get(const as_cfg* cfg, const char* key, const char* fallback);
int as_cfg_get_int(const as_cfg* cfg, const char* key, int fallback);
int as_cfg_get_bool(const as_cfg* cfg, const char* key, int fallback);
double as_cfg_get_double(const as_cfg* cfg, const char* key, double fallback);

#endif
