#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$ROOT_DIR/build/bin"
export PATH="$BIN_DIR:$PATH"
export DWM_MODERN_CONFIG_DIR="/nonexistent-dwm-modern-cfg"
export DBUS_SESSION_BUS_ADDRESS=""

TMP_RUN="$(mktemp -d /tmp/dwm-m4-XXXXXX)"
cleanup() {
    set +e
    [[ -n "${DWM_PID:-}" ]] && kill "$DWM_PID" 2>/dev/null || true
    [[ -n "${XVFB_PID:-}" ]] && kill "$XVFB_PID" 2>/dev/null || true
    rm -rf "$TMP_RUN"
}
trap cleanup EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

export XDG_RUNTIME_DIR="$TMP_RUN/run"
export XDG_CONFIG_HOME="$TMP_RUN/cfg"
mkdir -p "$XDG_RUNTIME_DIR" "$XDG_CONFIG_HOME"
chmod 700 "$XDG_RUNTIME_DIR"

DISP=":96"
Xvfb "$DISP" -screen 0 1280x720x24 -nolisten tcp >/dev/null 2>&1 &
XVFB_PID=$!
export DISPLAY="$DISP"
sleep 0.5

# T14a: Cold-start from /tmp with zero config/template files
(
    cd /tmp
    exec "$BIN_DIR/dwm-modern"
) >"$TMP_RUN/dwm.log" 2>&1 &
DWM_PID=$!

for _ in $(seq 1 40); do
    if "$BIN_DIR/dwm-ctl" svc status >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done
"$BIN_DIR/dwm-ctl" svc status >/dev/null 2>&1 || fail "dwm-core did not become ready on cold start"

got_term="$("$BIN_DIR/dwm-ctl" cfg get key.Mod1+Shift+Return)"
[[ "$got_term" == "ok spawn dwm-st" ]] || fail "expected survival terminal bind, got '$got_term'"
got_quit="$("$BIN_DIR/dwm-ctl" cfg get key.Mod1+Shift+q)"
[[ "$got_quit" == "ok wm quit" ]] || fail "expected survival quit bind, got '$got_quit'"

# T14b: dwm-core automatically spawns dwm-settings --first-run when config is absent
FR_PID=""
for _ in $(seq 1 30); do
    FR_PID="$(pgrep -f "dwm-settings --first-run" | head -n 1 || true)"
    [[ -n "$FR_PID" ]] && break
    sleep 0.1
done
[[ -n "$FR_PID" ]] || fail "dwm-settings --first-run was not auto-launched on cold start"

kill "$FR_PID" 2>/dev/null || true
wait "$FR_PID" 2>/dev/null || true
kill "$DWM_PID" 2>/dev/null || true
wait "$DWM_PID" 2>/dev/null || true
DWM_PID=""

# T14c: Restart with existing dwm-modern.conf must NOT launch --first-run again
mkdir -p "$XDG_CONFIG_HOME/dwm-modern"
cat > "$XDG_CONFIG_HOME/dwm-modern/dwm-modern.conf" <<'EOF'
ime.builtin = false
theme.name = gruvbox
EOF

(
    cd /tmp
    exec "$BIN_DIR/dwm-modern"
) >"$TMP_RUN/dwm2.log" 2>&1 &
DWM_PID=$!

for _ in $(seq 1 40); do
    if "$BIN_DIR/dwm-ctl" svc status >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done
"$BIN_DIR/dwm-ctl" svc status >/dev/null 2>&1 || fail "dwm-core did not restart cleanly"
sleep 0.4
if pgrep -f "dwm-settings --first-run" >/dev/null 2>&1; then
    fail "dwm-settings --first-run launched even though dwm-modern.conf exists"
fi

echo "PASS: T14 (cold-start survival keybinds + auto --first-run + no repeat after config)"
