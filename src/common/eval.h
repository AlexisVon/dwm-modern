#ifndef ASUCKLESS_COMMON_EVAL_H
#define ASUCKLESS_COMMON_EVAL_H

#include <stddef.h>

typedef struct {
    char sym[8];
    char name[32];
} AsSymHit;

int as_eval_expr(const char* expr, double* out_val);
int as_eval_v_mode(const char* input, char* out_disp, size_t disp_cap,
                   char* out_copy, size_t copy_cap);
int as_sym_lookup(const char* query, AsSymHit* out, int cap);

#endif
