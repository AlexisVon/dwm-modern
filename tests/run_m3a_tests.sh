#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$ROOT_DIR/build/bin"
export PATH="$BIN_DIR:$PATH"
export DWM_MODERN_CONFIG_DIR="$ROOT_DIR/config"

TMP_RUN="$(mktemp -d /tmp/dwm-m3a-XXXXXX)"
cleanup() {
    set +e
    [[ -n "${ST_PID:-}" ]] && kill "$ST_PID" 2>/dev/null || true
    [[ -n "${DWM_PID:-}" ]] && kill "$DWM_PID" 2>/dev/null || true
    [[ -n "${XVFB_PID:-}" ]] && kill "$XVFB_PID" 2>/dev/null || true
    rm -rf "$TMP_RUN"
}
trap cleanup EXIT

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

# T12a: Verify all 6 theme presets define required semantic tokens
REQ_TOKENS=(
    color.bg.canvas color.bg.bar color.bg.surface color.bg.elevated color.bg.hover
    color.fg.primary color.fg.secondary color.fg.muted
    color.accent color.border.subtle color.border.strong color.border.focus color.border.unfocused
)
THEMES=(gruvbox dark light nord catppuccin tokyo-night)
for th in "${THEMES[@]}"; do
    f="$ROOT_DIR/config/themes/${th}.theme"
    [[ -f "$f" ]] || fail "missing theme file: $f"
    for tok in "${REQ_TOKENS[@]}"; do
        grep -qE "^${tok}[[:space:]]*=[[:space:]]*#[0-9A-Fa-f]{6}$" "$f" \
            || fail "theme ${th} missing valid hex token ${tok}"
    done
done

# T12b: Verify dwm-lock preflight check
"$BIN_DIR/dwm-lock" --dry-check >/dev/null || fail "dwm-lock --dry-check failed"

# T12c: Verify live theme hot-reload with dwm-modern + dwm-st under Xvfb
export XDG_RUNTIME_DIR="$TMP_RUN/run"
export XDG_CONFIG_HOME="$TMP_RUN/cfg"
mkdir -p "$XDG_RUNTIME_DIR" "$XDG_CONFIG_HOME/dwm-modern"
chmod 700 "$XDG_RUNTIME_DIR"

cat > "$XDG_CONFIG_HOME/dwm-modern/dwm-modern.conf" <<'EOF'
ime.builtin = false
theme.name = gruvbox
EOF

DISP=":98"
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

"$BIN_DIR/dwm-st" -e sh -c 'sleep 30' >"$TMP_RUN/st.log" 2>&1 &
ST_PID=$!
sleep 0.4
kill -0 "$ST_PID" 2>/dev/null || fail "dwm-st exited prematurely"

for th in nord catppuccin tokyo-night gruvbox; do
    "$BIN_DIR/dwm-ctl" cfg set theme.name "$th" >/dev/null || fail "cfg set theme.name $th failed"
    sleep 0.2
    got="$("$BIN_DIR/dwm-ctl" cfg get theme.name)"
    [[ "$got" == "ok $th" ]] || fail "expected 'ok $th', got '$got'"
    kill -0 "$ST_PID" 2>/dev/null || fail "dwm-st died on theme reload to $th"
done

svc_out="$("$BIN_DIR/dwm-ctl" svc status)"
[[ "$svc_out" =~ dwm-shell=[0-9]+ ]] || fail "dwm-shell not running after theme reload: $svc_out"

echo "PASS: T12 (6 theme presets + dwm-lock dry-check + live dwm-shell/dwm-st theme reload)"
