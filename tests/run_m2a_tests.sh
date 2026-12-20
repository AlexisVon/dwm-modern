#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$ROOT_DIR/build/bin"
CONFIG_DIR="$ROOT_DIR/config"

TMP_ROOT="$(mktemp -d /tmp/dwm-modern-m2a-XXXXXX)"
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
# T6: Session Supervisor attached contract (no auto-restart + pgid stop)
# ------------------------------------------------------------------
t6_attached_supervisor() {
    echo "[T6] Session Supervisor attached contract..."
    local disp=":96"
    local rdir="$TMP_ROOT/t6_rt"
    local cdir="$TMP_ROOT/t6_cfg/dwm-modern"
    mkdir -p "$rdir" "$cdir"
    local child_pidfile="$TMP_ROOT/t6_worker_child.pid"
    local crash_countfile="$TMP_ROOT/t6_crash_count"
    : > "$crash_countfile"

    cat > "$cdir/dwm-modern.conf" <<EOF
ime.builtin = false
svc.attached.count = 2
svc.attached.0.name = crasher
svc.attached.0.cmd = sh -c 'echo x >> $crash_countfile; exit 42'
svc.attached.0.delay_ms = 0
svc.attached.1.name = worker
svc.attached.1.cmd = sh -c 'sleep 60 & echo \$! > $child_pidfile; wait'
svc.attached.1.delay_ms = 0
EOF

    local xpid
    xpid="$(start_xvfb "$disp")"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t6_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" DWM_MODERN_NO_SERVICES=1 \
        "$BIN_DIR/dwm-modern" >/dev/null 2>&1 &
    local wm_pid=$!
    PIDS+=("$wm_pid")
    wait_sock "$rdir/dwm-modern/dwm.sock"

    # Run dwm-core WITH services enabled, but mock dwm-shell/dwm-clip in PATH so we only test core supervisor
    local fakebin="$TMP_ROOT/t6_fakebin"
    mkdir -p "$fakebin"
    for b in dwm-shell dwm-clip; do
        printf '#!/bin/sh\nexec sleep 60\n' > "$fakebin/$b"
        chmod +x "$fakebin/$b"
    done

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t6_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" PATH="$fakebin:$PATH" \
        "$BIN_DIR/dwm-core" >/dev/null 2>&1 &
    local core_pid=$!
    PIDS+=("$core_pid")
    wait_sock "$rdir/dwm-modern/core.sock"

    sleep 0.6

    local status
    status="$(XDG_RUNTIME_DIR="$rdir" "$BIN_DIR/dwm-ctl" svc status)"
    echo "  svc status: $status"
    [[ "$status" == *"attached:crasher=exited:42"* ]] || {
        echo "FAIL: T6 expected attached:crasher=exited:42, got: $status" >&2
        exit 1
    }
    [[ "$status" == *"fcitx5=disabled"* ]] || {
        echo "FAIL: T6 expected fcitx5=disabled, got: $status" >&2
        exit 1
    }
    local runs
    runs="$(wc -l < "$crash_countfile" | tr -d ' ')"
    [[ "$runs" == "1" ]] || {
        echo "FAIL: T6 crasher ran $runs times (expected 1, no auto-restart)" >&2
        exit 1
    }

    [[ "$status" == *"attached:worker=running:"* ]] || {
        echo "FAIL: T6 expected attached:worker=running:<pid>, got: $status" >&2
        exit 1
    }
    local child_pid=""
    for _ in $(seq 1 20); do
        [[ -s "$child_pidfile" ]] && { child_pid="$(cat "$child_pidfile")"; break; }
        sleep 0.05
    done
    [[ -n "$child_pid" ]] && kill -0 "$child_pid" 2>/dev/null || {
        echo "FAIL: T6 worker child not running (pid=$child_pid)" >&2
        exit 1
    }

    XDG_RUNTIME_DIR="$rdir" "$BIN_DIR/dwm-ctl" svc stop worker >/dev/null
    sleep 0.4
    if kill -0 "$child_pid" 2>/dev/null; then
        echo "FAIL: T6 worker child pid=$child_pid survived svc stop (orphan)" >&2
        exit 1
    fi

    stop_pid "$core_pid"
    stop_pid "$wm_pid"
    stop_pid "$xpid"
    echo "[T6] PASS"
}

# ------------------------------------------------------------------
# T7: Built-in fcitx5 env injection & headless flags
# ------------------------------------------------------------------
t7_builtin_fcitx5() {
    echo "[T7] Built-in fcitx5 env & supervision..."
    local disp=":97"
    local rdir="$TMP_ROOT/t7_rt"
    local cdir="$TMP_ROOT/t7_cfg/dwm-modern"
    local fakebin="$TMP_ROOT/t7_fakebin"
    local logf="$TMP_ROOT/t7_fcitx.log"
    mkdir -p "$rdir" "$cdir" "$fakebin"

    cat > "$cdir/dwm-modern.conf" <<EOF
ime.builtin = true
EOF

    cat > "$fakebin/fcitx5" <<EOF
#!/bin/sh
{
  echo "ARGS=\$*"
  echo "GTK_IM_MODULE=\$GTK_IM_MODULE"
  echo "QT_IM_MODULE=\$QT_IM_MODULE"
  echo "XMODIFIERS=\$XMODIFIERS"
} > "$logf"
exec sleep 60
EOF
    chmod +x "$fakebin/fcitx5"
    for b in dwm-shell dwm-clip; do
        printf '#!/bin/sh\nexec sleep 60\n' > "$fakebin/$b"
        chmod +x "$fakebin/$b"
    done

    local xpid
    xpid="$(start_xvfb "$disp")"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t7_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" DWM_MODERN_NO_SERVICES=1 \
        "$BIN_DIR/dwm-modern" >/dev/null 2>&1 &
    local wm_pid=$!
    PIDS+=("$wm_pid")
    wait_sock "$rdir/dwm-modern/dwm.sock"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t7_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" PATH="$fakebin:$PATH" \
        "$BIN_DIR/dwm-core" >/dev/null 2>&1 &
    local core_pid=$!
    PIDS+=("$core_pid")
    wait_sock "$rdir/dwm-modern/core.sock"

    for _ in $(seq 1 40); do
        [[ -s "$logf" ]] && break
        sleep 0.05
    done
    [[ -s "$logf" ]] || {
        echo "FAIL: T7 mock fcitx5 was not invoked" >&2
        exit 1
    }
    grep -q "ARGS=--disable=classicui,wayland,waylandim,clipboard" "$logf" || {
        echo "FAIL: T7 bad fcitx5 args: $(cat "$logf")" >&2
        exit 1
    }
    grep -q "GTK_IM_MODULE=fcitx" "$logf" || { echo "FAIL: T7 missing GTK_IM_MODULE" >&2; exit 1; }
    grep -q "QT_IM_MODULE=fcitx" "$logf" || { echo "FAIL: T7 missing QT_IM_MODULE" >&2; exit 1; }
    grep -q "XMODIFIERS=@im=fcitx" "$logf" || { echo "FAIL: T7 missing XMODIFIERS" >&2; exit 1; }

    local status
    status="$(XDG_RUNTIME_DIR="$rdir" "$BIN_DIR/dwm-ctl" svc status)"
    [[ "$status" =~ fcitx5=[0-9]+ ]] || {
        echo "FAIL: T7 expected running fcitx5 pid in status: $status" >&2
        exit 1
    }

    stop_pid "$core_pid"
    stop_pid "$wm_pid"
    stop_pid "$xpid"
    echo "[T7] PASS"
}

# ------------------------------------------------------------------
# T8: Status Script Slots Protocol A + 500ms refresh + cwd + env
# ------------------------------------------------------------------
t8_script_slots() {
    echo "[T8] Status Script Slots Protocol A & 500ms tick..."
    local disp=":98"
    local rdir="$TMP_ROOT/t8_rt"
    local cdir="$TMP_ROOT/t8_cfg/dwm-modern"
    local workdir="$TMP_ROOT/t8_cwd"
    local envlog="$TMP_ROOT/t8_env.log"
    local countlog="$TMP_ROOT/t8_count.log"
    mkdir -p "$rdir" "$cdir" "$workdir"
    : > "$countlog"

    cat > "$TMP_ROOT/slot0.sh" <<EOF
#!/bin/sh
echo "W=\$DWM_SLOT_W H=\$DWM_SLOT_H PWD=\$PWD" > "$envlog"
echo "TXT"
EOF
    cat > "$TMP_ROOT/slot1.sh" <<EOF
#!/bin/sh
echo 1 >> "$countlog"
echo '{"text":"OK","level":"ok","bar":75,"w":24,"draw":[{"t":"r","x":0,"y":2,"w":10,"h":16,"c":"ok","f":1},{"t":"l","x1":12,"y1":18,"x2":22,"y2":4,"c":"#FABD2F","lw":1.5}]}'
EOF
    chmod +x "$TMP_ROOT/slot0.sh" "$TMP_ROOT/slot1.sh"

    cat > "$cdir/dwm-modern.conf" <<EOF
bar.height = 22
bar.scripts.count = 2
bar.scripts.max_w = 240
bar.script.0.cmd = $TMP_ROOT/slot0.sh
bar.script.0.cwd = $workdir
bar.script.0.interval_ms = 500
bar.script.1.cmd = $TMP_ROOT/slot1.sh
bar.script.1.cwd = $workdir
bar.script.1.interval_ms = 500
EOF

    local xpid
    xpid="$(start_xvfb "$disp")"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t8_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" \
        "$BIN_DIR/dwm-shell" >/dev/null 2>&1 &
    local sh_pid=$!
    PIDS+=("$sh_pid")

    sleep 1.9
    kill -0 "$sh_pid" 2>/dev/null || {
        echo "FAIL: T8 dwm-shell crashed while running script slots" >&2
        exit 1
    }

    stop_pid "$sh_pid"
    stop_pid "$xpid"

    grep -q "W=240 H=22 PWD=$workdir" "$envlog" || {
        echo "FAIL: T8 unexpected slot env/cwd: $(cat "$envlog" 2>/dev/null || echo missing)" >&2
        exit 1
    }
    local cnt
    cnt="$(wc -l < "$countlog" | tr -d ' ')"
    echo "  slot1 invocations in 1.9s: $cnt"
    [[ "$cnt" -ge 3 ]] || {
        echo "FAIL: T8 expected slot1 >= 3 runs at 500ms interval, got $cnt" >&2
        exit 1
    }
    echo "[T8] PASS"
}

# ------------------------------------------------------------------
# T9: dwm-settings smoke with bar.scripts.count = 2
# ------------------------------------------------------------------
t9_settings_smoke() {
    echo "[T9] dwm-settings smoke with dynamic script slots..."
    local disp=":99"
    local rdir="$TMP_ROOT/t9_rt"
    local cdir="$TMP_ROOT/t9_cfg/dwm-modern"
    mkdir -p "$rdir" "$cdir"
    cat > "$cdir/dwm-modern.conf" <<EOF
bar.scripts.count = 2
bar.script.0.cmd = echo hi
bar.script.0.interval_ms = 500
bar.script.1.cmd = echo ok
bar.script.1.interval_ms = 1000
EOF
    local xpid
    xpid="$(start_xvfb "$disp" "860x560x24")"

    DISPLAY="$disp" XDG_RUNTIME_DIR="$rdir" XDG_CONFIG_HOME="$TMP_ROOT/t9_cfg" \
        DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" \
        "$BIN_DIR/dwm-settings" >/dev/null 2>&1 &
    local spid=$!
    PIDS+=("$spid")

    sleep 0.6
    kill -0 "$spid" 2>/dev/null || {
        echo "FAIL: T9 dwm-settings exited prematurely" >&2
        exit 1
    }
    stop_pid "$spid"
    stop_pid "$xpid"
    echo "[T9] PASS"
}

t6_attached_supervisor
t7_builtin_fcitx5
t8_script_slots
t9_settings_smoke
echo "ALL M2-A TESTS PASSED"
