#include "common/cfg.h"
#include "common/util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char* trim_inplace(char* s) {
    while (*s && isspace((unsigned char) *s))
        s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char) s[len - 1]))
        s[--len] = '\0';
    return s;
}

void as_cfg_init(as_cfg* cfg) {
    cfg->items = NULL;
    cfg->count = 0;
    cfg->cap = 0;
}

void as_cfg_free(as_cfg* cfg) {
    for (size_t i = 0; i < cfg->count; i++) {
        free(cfg->items[i].key);
        free(cfg->items[i].val);
    }
    free(cfg->items);
    cfg->items = NULL;
    cfg->count = 0;
    cfg->cap = 0;
}

int as_cfg_load_file(as_cfg* cfg, const char* path) {
    FILE* fp = fopen(path, "r");
    if (!fp)
        return -1;

    char line[2048];
    char section[128] = "";
    while (fgets(line, sizeof(line), fp)) {
        char* s = trim_inplace(line);
        if (s[0] == '\0' || s[0] == '#' || s[0] == ';')
            continue;

        size_t slen = strlen(s);
        if (s[0] == '[' && slen >= 2 && s[slen - 1] == ']') {
            s[slen - 1] = '\0';
            char* sec = trim_inplace(s + 1);
            snprintf(section, sizeof(section), "%s", sec);
            continue;
        }

        char* eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char* k = trim_inplace(s);
        char* v = trim_inplace(eq + 1);
        if (k[0] == '\0')
            continue;

        size_t vlen = strlen(v);
        if (vlen >= 2 && ((v[0] == '"' && v[vlen - 1] == '"') ||
                          (v[0] == '\'' && v[vlen - 1] == '\''))) {
            v[vlen - 1] = '\0';
            v++;
        }

        if (section[0] != '\0') {
            char full_key[256];
            snprintf(full_key, sizeof(full_key), "%s.%s", section, k);
            as_cfg_set(cfg, full_key, v);
        } else {
            as_cfg_set(cfg, k, v);
        }
    }

    fclose(fp);
    return 0;
}

int as_cfg_save_file(const as_cfg* cfg, const char* path) {
    char tmp[1024];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long) getpid());
    if (n <= 0 || (size_t) n >= sizeof(tmp))
        return -1;
    FILE* fp = fopen(tmp, "w");
    if (!fp)
        return -1;
    for (size_t i = 0; i < cfg->count; i++) {
        if (fprintf(fp, "%s = %s\n", cfg->items[i].key, cfg->items[i].val) < 0) {
            fclose(fp);
            unlink(tmp);
            return -1;
        }
    }
    if (fclose(fp) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

void as_cfg_set(as_cfg* cfg, const char* key, const char* val) {
    for (size_t i = 0; i < cfg->count; i++) {
        if (strcmp(cfg->items[i].key, key) == 0) {
            free(cfg->items[i].val);
            cfg->items[i].val = as_xstrdup(val ? val : "");
            return;
        }
    }
    if (cfg->count == cfg->cap) {
        size_t ncap = cfg->cap ? cfg->cap * 2 : 32;
        cfg->items = as_xrealloc(cfg->items, ncap * sizeof(*cfg->items));
        cfg->cap = ncap;
    }
    cfg->items[cfg->count].key = as_xstrdup(key);
    cfg->items[cfg->count].val = as_xstrdup(val ? val : "");
    cfg->count++;
}

const char* as_cfg_get(const as_cfg* cfg, const char* key, const char* fallback) {
    for (size_t i = 0; i < cfg->count; i++) {
        if (strcmp(cfg->items[i].key, key) == 0)
            return cfg->items[i].val;
    }
    return fallback;
}

int as_cfg_get_int(const as_cfg* cfg, const char* key, int fallback) {
    const char* v = as_cfg_get(cfg, key, NULL);
    if (!v || v[0] == '\0')
        return fallback;
    char* end = NULL;
    long n = strtol(v, &end, 0);
    if (end == v || *end != '\0')
        return fallback;
    return (int) n;
}

int as_cfg_get_bool(const as_cfg* cfg, const char* key, int fallback) {
    const char* v = as_cfg_get(cfg, key, NULL);
    if (!v || v[0] == '\0')
        return fallback;
    if (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0 ||
        strcmp(v, "on") == 0)
        return 1;
    if (strcmp(v, "0") == 0 || strcmp(v, "false") == 0 || strcmp(v, "no") == 0 ||
        strcmp(v, "off") == 0)
        return 0;
    return fallback;
}

double as_cfg_get_double(const as_cfg* cfg, const char* key, double fallback) {
    const char* v = as_cfg_get(cfg, key, NULL);
    if (!v || v[0] == '\0')
        return fallback;
    char* end = NULL;
    double d = strtod(v, &end);
    if (end == v || *end != '\0')
        return fallback;
    return d;
}
