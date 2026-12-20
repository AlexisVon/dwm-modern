#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$ROOT_DIR/build/bin"
LIBCOMMON="$ROOT_DIR/build/lib/libdwmcommon.a"
CONFIG_DIR="$ROOT_DIR/config"

TMP_ROOT="$(mktemp -d /tmp/dwm-modern-m2b-XXXXXX)"
PIDS=()

cleanup() {
    for p in "${PIDS[@]:-}"; do
        if [[ -n "$p" ]] && kill -0 "$p" 2>/dev/null; then
            kill "$p" 2>/dev/null || true
            wait "$p" 2>/dev/null || true
        fi
    done
    rm -rf "$TMP_ROOT"
}
trap cleanup EXIT

start_xvfb() {
    local disp="$1"
    local geom="${2:-1280x720x24}"
    Xvfb "$disp" -screen 0 "$geom" -nolisten tcp >/dev/null 2>&1 &
    local pid=$!
    PIDS+=("$pid")
    for _ in $(seq 1 50); do
        if DISPLAY="$disp" python3 -c '
import ctypes, os
lib = ctypes.CDLL("libX11.so.6")
lib.XOpenDisplay.restype = ctypes.c_void_p
d = lib.XOpenDisplay(os.environ["DISPLAY"].encode())
if not d: raise SystemExit(1)
lib.XCloseDisplay(ctypes.c_void_p(d))
' 2>/dev/null; then
            echo "$pid"
            return 0
        fi
        sleep 0.05
    done
    echo "FAIL: Xvfb $disp did not start" >&2
    exit 1
}

stop_pid() {
    local pid="$1"
    if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null || true
        for _ in $(seq 1 25); do
            kill -0 "$pid" 2>/dev/null || break
            sleep 0.05
        done
        kill -9 "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
}

wait_sock() {
    local path="$1"
    for _ in $(seq 1 60); do
        [[ -S "$path" ]] && return 0
        sleep 0.05
    done
    echo "FAIL: socket $path not ready" >&2
    return 1
}

# ------------------------------------------------------------------
# T10: Zero-heap evaluator & read-only symbol table unit test
# ------------------------------------------------------------------
t10_eval_and_sym() {
    echo "[T10] Zero-heap evaluator & symbol table..."
    cat > "$TMP_ROOT/test_eval.c" <<'EOF'
#include "common/eval.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void check_expr(const char* expr, double expected) {
    double v = 0.0;
    int rc = as_eval_expr(expr, &v);
    if (rc != 0 || fabs(v - expected) > 1e-9) {
        fprintf(stderr, "FAIL: expr '%s' -> rc=%d val=%g (expected %g)\n",
                expr, rc, v, expected);
        assert(0);
    }
}

int main(void) {
    double v = 0.0;
    check_expr("2+3*4", 14.0);
    check_expr("(2+3)*4", 20.0);
    check_expr("2^3^2", 512.0);
    check_expr("-5+3", -2.0);
    check_expr("0xFF", 255.0);
    check_expr("0b1010", 10.0);
    check_expr("0o77", 63.0);
    check_expr("sqrt(16)+sin(0)", 4.0);
    assert(as_eval_expr("1/0", &v) != 0);
    assert(as_eval_expr("(1+2", &v) != 0);

    char disp[192], copy[192];
    assert(as_eval_v_mode("date", disp, sizeof(disp), copy, sizeof(copy)) == 0);
    assert(strlen(copy) == 10 && copy[4] == '-' && copy[7] == '-');
    assert(as_eval_v_mode("0x10 + 5", disp, sizeof(disp), copy, sizeof(copy)) == 0);
    assert(strcmp(copy, "21") == 0);

    AsSymHit hits[4];
    assert(as_sym_lookup("U+2192", hits, 4) == 1);
    assert(strcmp(hits[0].sym, "\xe2\x86\x92") == 0);
    assert(as_sym_lookup("alpha", hits, 4) >= 1);
    assert(strcmp(hits[0].sym, "\xce\xb1") == 0);
    return 0;
}
EOF
    cc -std=c11 -O2 -Wall -Wextra -I"$ROOT_DIR/src" \
        "$TMP_ROOT/test_eval.c" "$LIBCOMMON" -lm -o "$TMP_ROOT/test_eval"
    "$TMP_ROOT/test_eval"
    echo "[T10] PASS"
}

# ------------------------------------------------------------------
# T11: Page Extension (calendar + reminder) Xvfb smoke test
# ------------------------------------------------------------------
t11_page_extension_smoke() {
    echo "[T11] Page Extension & Reminder Xvfb smoke..."
    local disp=":95"
    local rdir="$TMP_ROOT/t11_rt"
    local cdir="$TMP_ROOT/t11_cfg/dwm-modern"
    mkdir -p "$rdir" "$cdir"
    cat > "$cdir/dwm-modern.conf" <<EOF
ime.builtin = false
bar.modules.right = reminder,clock
EOF
    local xpid
    xpid="$(start_xvfb "$disp")"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t11_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" DWM_MODERN_NO_SERVICES=1 \
        "$BIN_DIR/dwm-modern" >/dev/null 2>&1 &
    local wm_pid=$!
    PIDS+=("$wm_pid")
    wait_sock "$rdir/dwm-modern/dwm.sock"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t11_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" DWM_MODERN_NO_SERVICES=1 \
        "$BIN_DIR/dwm-core" >/dev/null 2>&1 &
    local core_pid=$!
    PIDS+=("$core_pid")
    wait_sock "$rdir/dwm-modern/core.sock"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t11_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" \
        "$BIN_DIR/dwm-shell" >/dev/null 2>&1 &
    local sh_pid=$!
    PIDS+=("$sh_pid")
    sleep 0.4

    XDG_RUNTIME_DIR="$rdir" "$BIN_DIR/dwm-ctl" action page calendar >/dev/null
    sleep 0.2
    XDG_RUNTIME_DIR="$rdir" "$BIN_DIR/dwm-ctl" action page reminder >/dev/null
    sleep 0.2
    XDG_RUNTIME_DIR="$rdir" "$BIN_DIR/dwm-ctl" action page reminder >/dev/null
    sleep 0.2

    kill -0 "$sh_pid" 2>/dev/null || {
        echo "FAIL: T11 dwm-shell crashed on Page Extension toggle" >&2
        exit 1
    }

    stop_pid "$sh_pid"
    stop_pid "$core_pid"
    stop_pid "$wm_pid"
    stop_pid "$xpid"
    echo "[T11] PASS"
}

t10_eval_and_sym
t11_page_extension_smoke
echo "ALL M2-B TESTS PASSED"
