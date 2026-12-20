/* libdwmcommon: zero-heap dual-stack operator-precedence evaluator & read-only symbol table. */
#include "common/eval.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define EVAL_STACK_MAX 64

enum {
    OP_NONE = 0,
    OP_LPAREN,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_MOD,
    OP_POW,
    OP_NEG,
    OP_POS,
    OP_FUNC_BASE = 100
};

static const char* const func_names[] = {
    "sin", "cos", "tan", "asin", "acos", "atan",
    "sqrt", "abs", "log", "ln", "exp", "floor", "ceil", "round"};
static const int nfuncs = (int) (sizeof(func_names) / sizeof(func_names[0]));

static int
op_prec(int op) {
    if (op >= OP_FUNC_BASE) return 5;
    switch (op) {
    case OP_POW: return 4;
    case OP_NEG:
    case OP_POS: return 3;
    case OP_MUL:
    case OP_DIV:
    case OP_MOD: return 2;
    case OP_ADD:
    case OP_SUB: return 1;
    default: return 0;
    }
}

static int
op_is_right_assoc(int op) {
    return op == OP_POW || op == OP_NEG || op == OP_POS || op >= OP_FUNC_BASE;
}

static int
op_is_unary(int op) {
    return op == OP_NEG || op == OP_POS || op >= OP_FUNC_BASE;
}

static int
apply_func(int id, double a, double* out) {
    double r = 0.0;
    switch (id) {
    case 0: r = sin(a); break;
    case 1: r = cos(a); break;
    case 2: r = tan(a); break;
    case 3: r = asin(a); break;
    case 4: r = acos(a); break;
    case 5: r = atan(a); break;
    case 6: r = sqrt(a); break;
    case 7: r = fabs(a); break;
    case 8: r = log10(a); break;
    case 9: r = log(a); break;
    case 10: r = exp(a); break;
    case 11: r = floor(a); break;
    case 12: r = ceil(a); break;
    case 13: r = round(a); break;
    default: return -1;
    }
    if (!isfinite(r))
        return -1;
    *out = r;
    return 0;
}

static int
apply_top_op(double* vals, int* nv, int* ops, int* no) {
    if (*no <= 0)
        return -1;
    int op = ops[--(*no)];
    if (op_is_unary(op)) {
        if (*nv < 1)
            return -1;
        double a = vals[--(*nv)];
        double r = 0.0;
        if (op == OP_NEG) {
            r = -a;
        } else if (op == OP_POS) {
            r = a;
        } else if (apply_func(op - OP_FUNC_BASE, a, &r) != 0) {
            return -1;
        }
        if (!isfinite(r))
            return -1;
        vals[(*nv)++] = r;
        return 0;
    }
    if (*nv < 2)
        return -1;
    double b = vals[--(*nv)];
    double a = vals[--(*nv)];
    double r = 0.0;
    switch (op) {
    case OP_ADD: r = a + b; break;
    case OP_SUB: r = a - b; break;
    case OP_MUL: r = a * b; break;
    case OP_DIV:
        if (b == 0.0) return -1;
        r = a / b;
        break;
    case OP_MOD:
        if (b == 0.0) return -1;
        r = fmod(a, b);
        break;
    case OP_POW: r = pow(a, b); break;
    default: return -1;
    }
    if (!isfinite(r))
        return -1;
    vals[(*nv)++] = r;
    return 0;
}

static int
parse_number(const char** pp, double* out) {
    const char* p = *pp;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!isxdigit((unsigned char) *p)) return -1;
        uint64_t v = 0;
        while (isxdigit((unsigned char) *p)) {
            if (v > (UINT64_MAX >> 4)) return -1;
            unsigned char c = (unsigned char) *p++;
            int d = (c >= '0' && c <= '9')   ? (c - '0')
                    : (c >= 'a' && c <= 'f') ? (10 + c - 'a')
                                             : (10 + c - 'A');
            v = (v << 4) | (uint64_t) d;
        }
        *out = (double) v;
        *pp = p;
        return 0;
    }
    if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
        p += 2;
        if (*p != '0' && *p != '1') return -1;
        uint64_t v = 0;
        while (*p == '0' || *p == '1') {
            if (v > (UINT64_MAX >> 1)) return -1;
            v = (v << 1) | (uint64_t) (*p++ - '0');
        }
        *out = (double) v;
        *pp = p;
        return 0;
    }
    if (p[0] == '0' && (p[1] == 'o' || p[1] == 'O')) {
        p += 2;
        if (*p < '0' || *p > '7') return -1;
        uint64_t v = 0;
        while (*p >= '0' && *p <= '7') {
            if (v > (UINT64_MAX >> 3)) return -1;
            v = (v << 3) | (uint64_t) (*p++ - '0');
        }
        *out = (double) v;
        *pp = p;
        return 0;
    }
    char* end = NULL;
    double v = strtod(p, &end);
    if (end == p || !isfinite(v))
        return -1;
    *out = v;
    *pp = end;
    return 0;
}

int as_eval_expr(const char* expr, double* out_val) {
    if (!expr || !out_val)
        return -1;

    double vals[EVAL_STACK_MAX];
    int ops[EVAL_STACK_MAX];
    int nv = 0, no = 0;
    int expect_operand = 1;
    const char* p = expr;

    while (*p) {
        while (isspace((unsigned char) *p))
            p++;
        if (!*p)
            break;

        if (*p == '(') {
            if (!expect_operand || no >= EVAL_STACK_MAX)
                return -1;
            ops[no++] = OP_LPAREN;
            p++;
            expect_operand = 1;
            continue;
        }
        if (*p == ')') {
            if (expect_operand)
                return -1;
            while (no > 0 && ops[no - 1] != OP_LPAREN) {
                if (apply_top_op(vals, &nv, ops, &no) != 0)
                    return -1;
            }
            if (no <= 0 || ops[no - 1] != OP_LPAREN)
                return -1;
            no--;
            if (no > 0 && ops[no - 1] >= OP_FUNC_BASE) {
                if (apply_top_op(vals, &nv, ops, &no) != 0)
                    return -1;
            }
            p++;
            expect_operand = 0;
            continue;
        }
        if (expect_operand && (*p == '-' || *p == '+')) {
            int op = (*p == '-') ? OP_NEG : OP_POS;
            if (no >= EVAL_STACK_MAX)
                return -1;
            ops[no++] = op;
            p++;
            continue;
        }
        if (expect_operand && (isdigit((unsigned char) *p) || *p == '.')) {
            double v = 0.0;
            if (parse_number(&p, &v) != 0 || nv >= EVAL_STACK_MAX)
                return -1;
            vals[nv++] = v;
            expect_operand = 0;
            continue;
        }
        if (expect_operand && isalpha((unsigned char) *p)) {
            char ident[16];
            size_t il = 0;
            while (isalpha((unsigned char) *p) && il + 1 < sizeof(ident))
                ident[il++] = (char) tolower((unsigned char) *p++);
            ident[il] = '\0';
            if (isalpha((unsigned char) *p))
                return -1;

            if (strcmp(ident, "pi") == 0) {
                if (nv >= EVAL_STACK_MAX) return -1;
                vals[nv++] = 3.14159265358979323846;
                expect_operand = 0;
                continue;
            }
            if (strcmp(ident, "e") == 0) {
                if (nv >= EVAL_STACK_MAX) return -1;
                vals[nv++] = 2.71828182845904523536;
                expect_operand = 0;
                continue;
            }
            int fid = -1;
            for (int i = 0; i < nfuncs; i++) {
                if (strcmp(ident, func_names[i]) == 0) {
                    fid = i;
                    break;
                }
            }
            if (fid < 0 || no >= EVAL_STACK_MAX)
                return -1;
            ops[no++] = OP_FUNC_BASE + fid;
            continue;
        }
        if (!expect_operand) {
            int op = OP_NONE;
            switch (*p) {
            case '+': op = OP_ADD; break;
            case '-': op = OP_SUB; break;
            case '*': op = OP_MUL; break;
            case '/': op = OP_DIV; break;
            case '%': op = OP_MOD; break;
            case '^': op = OP_POW; break;
            default: return -1;
            }
            while (no > 0 && ops[no - 1] != OP_LPAREN) {
                int top = ops[no - 1];
                int tp = op_prec(top);
                int cp = op_prec(op);
                if (tp > cp || (tp == cp && !op_is_right_assoc(op))) {
                    if (apply_top_op(vals, &nv, ops, &no) != 0)
                        return -1;
                } else {
                    break;
                }
            }
            if (no >= EVAL_STACK_MAX)
                return -1;
            ops[no++] = op;
            p++;
            expect_operand = 1;
            continue;
        }
        return -1;
    }

    if (expect_operand)
        return -1;
    while (no > 0) {
        if (ops[no - 1] == OP_LPAREN)
            return -1;
        if (apply_top_op(vals, &nv, ops, &no) != 0)
            return -1;
    }
    if (nv != 1 || !isfinite(vals[0]))
        return -1;
    *out_val = vals[0];
    return 0;
}

static void
fmt_bin(unsigned long long v, char* out, size_t cap) {
    char tmp[32];
    int n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    } else {
        while (v > 0 && n < 20) {
            tmp[n++] = (char) ('0' + (v & 1ULL));
            v >>= 1;
        }
    }
    size_t pos = 0;
    if (cap > 2) {
        out[pos++] = '0';
        out[pos++] = 'b';
    }
    while (n > 0 && pos + 1 < cap)
        out[pos++] = tmp[--n];
    if (cap > 0)
        out[pos] = '\0';
}

int as_eval_v_mode(const char* input, char* out_disp, size_t disp_cap,
                   char* out_copy, size_t copy_cap) {
    if (!input || !out_disp || !out_copy || disp_cap == 0 || copy_cap == 0)
        return -1;
    while (isspace((unsigned char) *input))
        input++;
    char buf[128];
    size_t l = strlen(input);
    while (l > 0 && isspace((unsigned char) input[l - 1]))
        l--;
    if (l == 0 || l >= sizeof(buf))
        return -1;
    memcpy(buf, input, l);
    buf[l] = '\0';

    if (strcasecmp(buf, "date") == 0 || strcasecmp(buf, "time") == 0 ||
        strcasecmp(buf, "now") == 0 || strcasecmp(buf, "ts") == 0) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        if (strcasecmp(buf, "date") == 0)
            strftime(out_copy, copy_cap, "%Y-%m-%d", &tm);
        else if (strcasecmp(buf, "time") == 0)
            strftime(out_copy, copy_cap, "%H:%M:%S", &tm);
        else if (strcasecmp(buf, "now") == 0)
            strftime(out_copy, copy_cap, "%Y-%m-%d %H:%M:%S", &tm);
        else
            snprintf(out_copy, copy_cap, "%lld", (long long) now);
        snprintf(out_disp, disp_cap, "%s", out_copy);
        return 0;
    }

    double v = 0.0;
    if (as_eval_expr(buf, &v) != 0)
        return -1;

    if (fabs(v) <= 9.0e15 && floor(v) == v) {
        long long iv = (long long) v;
        snprintf(out_copy, copy_cap, "%lld", iv);
        if (iv >= 0 && (unsigned long long) iv <= 0xFFFFULL) {
            char bstr[32];
            fmt_bin((unsigned long long) iv, bstr, sizeof(bstr));
            snprintf(out_disp, disp_cap, "%lld  (0x%llX  %s)",
                     iv, (unsigned long long) iv, bstr);
        } else if (iv >= 0 && (unsigned long long) iv <= 0xFFFFFFFFULL) {
            snprintf(out_disp, disp_cap, "%lld  (0x%llX)", iv, (unsigned long long) iv);
        } else {
            snprintf(out_disp, disp_cap, "%lld", iv);
        }
    } else {
        snprintf(out_copy, copy_cap, "%.10g", v);
        snprintf(out_disp, disp_cap, "%.10g", v);
    }
    return 0;
}

static int
encode_utf8(uint32_t cp, char out[8]) {
    if (cp == 0 || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU))
        return 0;
    if (cp <= 0x7FU) {
        out[0] = (char) cp;
        out[1] = '\0';
        return 1;
    }
    if (cp <= 0x7FFU) {
        out[0] = (char) (0xC0U | (cp >> 6));
        out[1] = (char) (0x80U | (cp & 0x3FU));
        out[2] = '\0';
        return 2;
    }
    if (cp <= 0xFFFFU) {
        out[0] = (char) (0xE0U | (cp >> 12));
        out[1] = (char) (0x80U | ((cp >> 6) & 0x3FU));
        out[2] = (char) (0x80U | (cp & 0x3FU));
        out[3] = '\0';
        return 3;
    }
    out[0] = (char) (0xF0U | (cp >> 18));
    out[1] = (char) (0x80U | ((cp >> 12) & 0x3FU));
    out[2] = (char) (0x80U | ((cp >> 6) & 0x3FU));
    out[3] = (char) (0x80U | (cp & 0x3FU));
    out[4] = '\0';
    return 4;
}

static int
str_contains_ci(const char* hay, const char* needle) {
    size_t nl = strlen(needle);
    if (nl == 0) return 1;
    for (const char* p = hay; *p; p++) {
        if (strncasecmp(p, needle, nl) == 0)
            return 1;
    }
    return 0;
}

static const struct {
    const char* sym;
    const char* keys;
} sym_table[] = {
    /* Math */
    {"±", "pm plusminus"},
    {"×", "mul times cross"},
    {"÷", "div divide"},
    {"≠", "ne neq notequal"},
    {"≈", "approx"},
    {"≤", "le leq"},
    {"≥", "ge geq"},
    {"∞", "inf infinity"},
    {"√", "sqrt root"},
    {"∑", "sum sigma"},
    {"∏", "prod product"},
    {"∫", "int integral"},
    {"∂", "partial"},
    {"∆", "delta"},
    {"∈", "in member"},
    {"∉", "notin"},
    {"∅", "empty nullset"},
    {"°", "deg degree"},
    /* Arrows */
    {"→", "right arrow ->"},
    {"←", "left arrow <-"},
    {"↑", "up arrow"},
    {"↓", "down arrow"},
    {"↔", "lr leftright <->"},
    {"⇒", "rarrow => implies"},
    {"⇐", "larrow <= implied"},
    {"⇔", "iff <=>"},
    /* Greek */
    {"α", "alpha"},
    {"β", "beta"},
    {"γ", "gamma"},
    {"δ", "delta"},
    {"ε", "epsilon"},
    {"θ", "theta"},
    {"λ", "lambda"},
    {"μ", "mu micro"},
    {"π", "pi"},
    {"σ", "sigma"},
    {"φ", "phi"},
    {"ω", "omega"},
    /* Punctuation & Box */
    {"…", "ellipsis dots"},
    {"—", "emdash dash"},
    {"·", "middot dot"},
    {"•", "bullet"},
    {"✓", "check ok yes"},
    {"✗", "cross no x"},
    {"│", "vline box"},
    {"─", "hline box"},
    {"┌", "tl box corner"},
    {"┐", "tr box corner"},
    {"└", "bl box corner"},
    {"┘", "br box corner"},
    {"├", "tee box"},
    {"┤", "rtee box"},
};

int as_sym_lookup(const char* query, AsSymHit* out, int cap) {
    if (!out || cap <= 0)
        return 0;
    const char* q = query ? query : "";
    while (isspace((unsigned char) *q))
        q++;
    char buf[64];
    size_t l = strlen(q);
    while (l > 0 && isspace((unsigned char) q[l - 1]))
        l--;
    if (l >= sizeof(buf))
        l = sizeof(buf) - 1;
    memcpy(buf, q, l);
    buf[l] = '\0';

    /* Direct Unicode code point: U+XXXX, u+XXXX, uXXXX */
    const char* hex = NULL;
    if ((buf[0] == 'u' || buf[0] == 'U') && buf[1] == '+' && isxdigit((unsigned char) buf[2]))
        hex = buf + 2;
    else if ((buf[0] == 'u' || buf[0] == 'U') && l >= 5 && isxdigit((unsigned char) buf[1]))
        hex = buf + 1;
    if (hex) {
        char* end = NULL;
        errno = 0;
        unsigned long cp = strtoul(hex, &end, 16);
        if (errno != ERANGE && end != hex && *end == '\0' && cp <= 0x10FFFFUL &&
            encode_utf8((uint32_t) cp, out[0].sym) > 0) {
            snprintf(out[0].name, sizeof(out[0].name), "U+%04lX", cp);
            return 1;
        }
    }

    int total = (int) (sizeof(sym_table) / sizeof(sym_table[0]));
    int n = 0;
    for (int i = 0; i < total && n < cap; i++) {
        if (buf[0] == '\0' || str_contains_ci(sym_table[i].keys, buf) ||
            strcmp(sym_table[i].sym, buf) == 0) {
            snprintf(out[n].sym, sizeof(out[n].sym), "%s", sym_table[i].sym);
            snprintf(out[n].name, sizeof(out[n].name), "%.31s", sym_table[i].keys);
            n++;
        }
    }
    return n;
}
