#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$ROOT_DIR/build/bin"
export PATH="$BIN_DIR:$PATH"
export DWM_MODERN_CONFIG_DIR="$ROOT_DIR/config"

TMP_RUN="$(mktemp -d /tmp/dwm-m3b-XXXXXX)"
cleanup() {
    set +e
    [[ -n "${SET_PID:-}" ]] && kill "$SET_PID" 2>/dev/null || true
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
mkdir -p "$XDG_RUNTIME_DIR" "$XDG_CONFIG_HOME/dwm-modern"
chmod 700 "$XDG_RUNTIME_DIR"

cat > "$XDG_CONFIG_HOME/dwm-modern/dwm-modern.conf" <<'EOF'
ime.builtin = false
theme.name = gruvbox
EOF

DISP=":97"
Xvfb "$DISP" -screen 0 1280x720x24 -nolisten tcp >/dev/null 2>&1 &
XVFB_PID=$!
export DISPLAY="$DISP"
sleep 0.5

"$BIN_DIR/dwm-modern" >"$TMP_RUN/dwm.log" 2>&1 &
DWM_PID=$!

for _ in $(seq 1 40); do
    if "$BIN_DIR/dwm-ctl" svc status >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done
"$BIN_DIR/dwm-ctl" svc status >/dev/null 2>&1 || fail "dwm-core did not become ready"

# T13a: key.<spec> = none unbind path in dwm-core
"$BIN_DIR/dwm-ctl" cfg set key.Mod4+F12 "action menu open" >/dev/null || fail "cfg set key.Mod4+F12 failed"
got="$("$BIN_DIR/dwm-ctl" cfg get key.Mod4+F12)"
[[ "$got" == "ok action menu open" ]] || fail "expected 'ok action menu open', got '$got'"

"$BIN_DIR/dwm-ctl" cfg set key.Mod4+F12 none >/dev/null || fail "cfg set key.Mod4+F12 none failed"
got="$("$BIN_DIR/dwm-ctl" cfg get key.Mod4+F12)"
[[ "$got" == "ok none" ]] || fail "expected 'ok none', got '$got'"

"$BIN_DIR/dwm-ctl" svc status >/dev/null 2>&1 || fail "dwm-core unhealthy after key unbind"

# T13b: dwm-settings graceful startup with D-Bus offline
DBUS_SESSION_BUS_ADDRESS="" "$BIN_DIR/dwm-settings" >"$TMP_RUN/settings.log" 2>&1 &
SET_PID=$!
sleep 0.5
kill -0 "$SET_PID" 2>/dev/null || fail "dwm-settings crashed with D-Bus offline"
kill "$SET_PID" 2>/dev/null || true
wait "$SET_PID" 2>/dev/null || true
SET_PID=""

echo "PASS: T13 (keybind none-unbind + dwm-settings offline D-Bus smoke)"
