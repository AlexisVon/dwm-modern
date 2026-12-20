#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$ROOT_DIR/build/bin"
CONFIG_DIR="$ROOT_DIR/config"

TMP_ROOT="$(mktemp -d /tmp/dwm-modern-m1-XXXXXX)"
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
        for _ in $(seq 1 20); do
            kill -0 "$pid" 2>/dev/null || break
            sleep 0.05
        done
        kill -9 "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
}

ipc_send() {
    local sock="$1"
    shift
    python3 - "$sock" "$@" <<'PY'
import socket, sys
sock_path = sys.argv[1]
cmds = sys.argv[2:]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3.0)
s.connect(sock_path)
for c in cmds:
    s.sendall((c + "\n").encode())
    buf = b""
    while b"\n" not in buf:
        chunk = s.recv(4096)
        if not chunk:
            break
        buf += chunk
    print(buf.decode().strip())
s.close()
PY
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

echo "[T1] dwm.sock/core.sock atomic batch, master_side, and dynamic rules"
T1_RT="$TMP_ROOT/t1-rt"
mkdir -p "$T1_RT"
chmod 700 "$T1_RT"
T1_DISP=":91"
T1_XVFB="$(start_xvfb "$T1_DISP")"
DISPLAY="$T1_DISP" XDG_RUNTIME_DIR="$T1_RT" DWM_MODERN_NO_SERVICES=1 \
    DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" PATH="$BIN_DIR:$PATH" \
    "$BIN_DIR/dwm-modern" >/dev/null 2>&1 &
T1_WM=$!
PIDS+=("$T1_WM")

DWM_SOCK="$T1_RT/dwm-modern/dwm.sock"
CORE_SOCK="$T1_RT/dwm-modern/core.sock"
wait_sock "$DWM_SOCK"
wait_sock "$CORE_SOCK"

OUT="$(ipc_send "$DWM_SOCK" \
    "ping" \
    "begin_batch" \
    "bind_btn clear" \
    "bind_btn Mod1 1 move" \
    "rule_clear" \
    "rule_add xfreerdp - - 0 0 0 1 -1" \
    "rule_add dwm-clip-pin - - 0xffffffff 1 1 0 -1" \
    "commit" \
    "rule_reset" \
    "set_opt master_side right" \
    "set_opt master_side toggle" \
    "set_opt master_side left" \
    "set_opt master_side invalid")"
mapfile -t LINES <<<"$OUT"
for idx in 0 1 2 3 4 5 6 7 8 9 10 11; do
    [[ "${LINES[$idx]}" == "ok" ]] || { echo "FAIL: T1 line $idx expected ok, got '${LINES[$idx]}'" >&2; exit 1; }
done
[[ "${LINES[12]}" == err* ]] || { echo "FAIL: T1 line 12 expected err*, got '${LINES[12]}'" >&2; exit 1; }

CORE_OUT="$(ipc_send "$CORE_SOCK" "ping" "cfg reload")"
mapfile -t CLINES <<<"$CORE_OUT"
[[ "${CLINES[0]}" == "ok" ]]
[[ "${CLINES[1]}" == "ok" ]]
stop_pid "$T1_WM"
stop_pid "$T1_XVFB"
echo "  PASS [T1]"

echo "[T2] dwm-modern watchdog timeout kill & 3-fail circuit breaker self-exit"
T2_RT="$TMP_ROOT/t2-rt"
T2_FAKE="$TMP_ROOT/t2-fakebin"
T2_STAMP="$TMP_ROOT/t2-spawns"
mkdir -p "$T2_RT" "$T2_FAKE"
chmod 700 "$T2_RT"
# First spawn hangs silently (tests watchdog kill), subsequent spawns exit quickly (tests circuit breaker)
cat >"$T2_FAKE/dwm-core" <<EOF
#!/usr/bin/env bash
echo "\$\$" >> "$T2_STAMP"
COUNT=\$(wc -l < "$T2_STAMP")
if [[ "\$COUNT" -eq 1 ]]; then
    sleep 30
fi
exit 1
EOF
chmod +x "$T2_FAKE/dwm-core"
T2_DISP=":92"
T2_XVFB="$(start_xvfb "$T2_DISP")"
DISPLAY="$T2_DISP" XDG_RUNTIME_DIR="$T2_RT" PATH="$T2_FAKE:$PATH" \
    "$BIN_DIR/dwm-modern" >/dev/null 2>&1 &
T2_WM=$!
PIDS+=("$T2_WM")
EXITED=0
for _ in $(seq 1 200); do
    if ! kill -0 "$T2_WM" 2>/dev/null; then
        EXITED=1
        break
    fi
    sleep 0.1
done
[[ "$EXITED" -eq 1 ]] || { echo "FAIL: dwm-modern did not self-exit on circuit breaker" >&2; exit 1; }
SPAWNS="$(wc -l < "$T2_STAMP")"
[[ "$SPAWNS" -ge 3 ]] || { echo "FAIL: expected >=3 dwm-core spawns, got $SPAWNS" >&2; exit 1; }
stop_pid "$T2_XVFB"
echo "  PASS [T2] (spawns=$SPAWNS)"

echo "[T3] dwm-lock raises above late-mapped override_redirect window"
T3_RT="$TMP_ROOT/t3-rt"
mkdir -p "$T3_RT"
chmod 700 "$T3_RT"
T3_DISP=":93"
T3_XVFB="$(start_xvfb "$T3_DISP")"
DISPLAY="$T3_DISP" XDG_RUNTIME_DIR="$T3_RT" DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" \
    "$BIN_DIR/dwm-lock" >/dev/null 2>&1 &
T3_LOCK=$!
PIDS+=("$T3_LOCK")
sleep 0.5
DISPLAY="$T3_DISP" python3 - <<'PY'
import ctypes, os, time

lib = ctypes.CDLL("libX11.so.6")
lib.XOpenDisplay.restype = ctypes.c_void_p
lib.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
lib.XDefaultRootWindow.restype = ctypes.c_ulong
lib.XDefaultScreen.argtypes = [ctypes.c_void_p]
lib.XCreateSimpleWindow.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
    ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong
]
lib.XCreateSimpleWindow.restype = ctypes.c_ulong
lib.XChangeWindowAttributes.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_void_p]
lib.XMapRaised.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
lib.XFlush.argtypes = [ctypes.c_void_p]
lib.XQueryTree.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong,
    ctypes.POINTER(ctypes.c_ulong), ctypes.POINTER(ctypes.c_ulong),
    ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong)), ctypes.POINTER(ctypes.c_uint)
]
lib.XFree.argtypes = [ctypes.c_void_p]
lib.XCloseDisplay.argtypes = [ctypes.c_void_p]

d = lib.XOpenDisplay(os.environ["DISPLAY"].encode())
assert d
root = lib.XDefaultRootWindow(d)
# Create a late override_redirect window (CWOverrideRedirect = 1<<9 = 512)
class FullAttrs(ctypes.Structure):
    _fields_ = [
        ("background_pixmap", ctypes.c_ulong),
        ("background_pixel", ctypes.c_ulong),
        ("border_pixmap", ctypes.c_ulong),
        ("border_pixel", ctypes.c_ulong),
        ("bit_gravity", ctypes.c_int),
        ("win_gravity", ctypes.c_int),
        ("backing_store", ctypes.c_int),
        ("backing_planes", ctypes.c_ulong),
        ("backing_pixel", ctypes.c_ulong),
        ("save_under", ctypes.c_int),
        ("event_mask", ctypes.c_long),
        ("do_not_propagate_mask", ctypes.c_long),
        ("override_redirect", ctypes.c_int),
        ("colormap", ctypes.c_ulong),
        ("cursor", ctypes.c_ulong),
    ]
fa = FullAttrs()
fa.override_redirect = 1
w = lib.XCreateSimpleWindow(d, root, 10, 10, 200, 100, 0, 0, 0)
lib.XChangeWindowAttributes(d, w, 1 << 9, ctypes.byref(fa))
lib.XMapRaised(d, w)
lib.XFlush(d)
time.sleep(0.35)

rr = ctypes.c_ulong()
pr = ctypes.c_ulong()
children = ctypes.POINTER(ctypes.c_ulong)()
nch = ctypes.c_uint()
ok = lib.XQueryTree(d, root, ctypes.byref(rr), ctypes.byref(pr), ctypes.byref(children), ctypes.byref(nch))
assert ok and nch.value >= 2
top = children[nch.value - 1]
lib.XFree(children)
lib.XCloseDisplay(d)
assert top != w, f"override_redirect window stayed on top ({hex(w)})"
PY
stop_pid "$T3_LOCK"
stop_pid "$T3_XVFB"
echo "  PASS [T3]"

echo "[T4] dwm-clip INCR 5s timeout cleanup & recovery"
T4_RT="$TMP_ROOT/t4-rt"
mkdir -p "$T4_RT"
chmod 700 "$T4_RT"
T4_DISP=":94"
T4_XVFB="$(start_xvfb "$T4_DISP")"
DISPLAY="$T4_DISP" XDG_RUNTIME_DIR="$T4_RT" "$BIN_DIR/dwm-clip" daemon >/dev/null 2>&1 &
T4_CLIP=$!
PIDS+=("$T4_CLIP")
wait_sock "$T4_RT/dwm-modern/clip.sock"

DISPLAY="$T4_DISP" python3 - <<'PY'
import ctypes, os, time

lib = ctypes.CDLL("libX11.so.6")
lib.XOpenDisplay.restype = ctypes.c_void_p
lib.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
lib.XDefaultRootWindow.restype = ctypes.c_ulong
lib.XCreateSimpleWindow.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
    ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong
]
lib.XCreateSimpleWindow.restype = ctypes.c_ulong
lib.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
lib.XInternAtom.restype = ctypes.c_ulong
lib.XSetSelectionOwner.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_ulong]
lib.XChangeProperty.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_ulong,
    ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_int
]
lib.XSendEvent.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_long, ctypes.c_void_p]
lib.XDestroyWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
lib.XFlush.argtypes = [ctypes.c_void_p]
lib.XPending.argtypes = [ctypes.c_void_p]
lib.XNextEvent.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
lib.XCloseDisplay.argtypes = [ctypes.c_void_p]

class XSelectionRequestEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int),
        ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int),
        ("display", ctypes.c_void_p),
        ("owner", ctypes.c_ulong),
        ("requestor", ctypes.c_ulong),
        ("selection", ctypes.c_ulong),
        ("target", ctypes.c_ulong),
        ("property", ctypes.c_ulong),
        ("time", ctypes.c_ulong),
    ]

class XSelectionEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int),
        ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int),
        ("display", ctypes.c_void_p),
        ("requestor", ctypes.c_ulong),
        ("selection", ctypes.c_ulong),
        ("target", ctypes.c_ulong),
        ("property", ctypes.c_ulong),
        ("time", ctypes.c_ulong),
    ]

class XEvent(ctypes.Union):
    _fields_ = [("type", ctypes.c_int), ("req", XSelectionRequestEvent), ("sel", XSelectionEvent), ("pad", ctypes.c_long * 24)]

d = lib.XOpenDisplay(os.environ["DISPLAY"].encode())
assert d
root = lib.XDefaultRootWindow(d)
owner = lib.XCreateSimpleWindow(d, root, 0, 0, 10, 10, 0, 0, 0)
clip = lib.XInternAtom(d, b"CLIPBOARD", 0)
incr = lib.XInternAtom(d, b"INCR", 0)
lib.XSetSelectionOwner(d, clip, owner, 0)
lib.XFlush(d)

ev = XEvent()
deadline = time.time() + 2.0
while time.time() < deadline:
    while lib.XPending(d):
        lib.XNextEvent(d, ctypes.byref(ev))
        if ev.type == 30:  # SelectionRequest
            r = ev.req
            prop = r.property if r.property else r.target
            val = ctypes.c_ulong(4096)
            lib.XChangeProperty(d, r.requestor, prop, incr, 32, 0, ctypes.byref(val), 1)
            rep = XEvent()
            rep.sel.type = 31  # SelectionNotify
            rep.sel.requestor = r.requestor
            rep.sel.selection = r.selection
            rep.sel.target = r.target
            rep.sel.property = prop
            rep.sel.time = r.time
            lib.XSendEvent(d, r.requestor, 0, 0, ctypes.byref(rep))
            lib.XFlush(d)
            deadline = 0
            break
    time.sleep(0.02)

# Destroy source window abruptly to leave INCR hanging
lib.XDestroyWindow(d, owner)
lib.XFlush(d)
lib.XCloseDisplay(d)
PY

sleep 5.6
kill -0 "$T4_CLIP" 2>/dev/null || { echo "FAIL: dwm-clip daemon died after INCR timeout" >&2; exit 1; }
printf "hello-m1" | DISPLAY="$T4_DISP" XDG_RUNTIME_DIR="$T4_RT" "$BIN_DIR/dwm-clip" put
PASTED="$(DISPLAY="$T4_DISP" XDG_RUNTIME_DIR="$T4_RT" "$BIN_DIR/dwm-clip" get)"
[[ "$PASTED" == "hello-m1" ]] || { echo "FAIL: expected hello-m1, got '$PASTED'" >&2; exit 1; }
stop_pid "$T4_CLIP"
stop_pid "$T4_XVFB"
echo "  PASS [T4]"

echo "[T5] dwm-shell MonitorRect smoke check on single Xvfb & dual-screen Xephyr"
T5_RT="$TMP_ROOT/t5-rt"
mkdir -p "$T5_RT"
chmod 700 "$T5_RT"
T5_DISP=":95"
T5_XVFB="$(start_xvfb "$T5_DISP" "1680x800x24")"
DISPLAY="$T5_DISP" Xephyr :96 +xinerama -screen 800x600 -screen 800x600 -nolisten tcp >/dev/null 2>&1 &
T5_XEP=$!
PIDS+=("$T5_XEP")
sleep 0.5
DISPLAY=":96" XDG_RUNTIME_DIR="$T5_RT" DWM_MODERN_CONFIG_DIR="$CONFIG_DIR" PATH="$BIN_DIR:$PATH" \
    "$BIN_DIR/dwm-modern" >/dev/null 2>&1 &
T5_WM=$!
PIDS+=("$T5_WM")
wait_sock "$T5_RT/dwm-modern/dwm.sock"
wait_sock "$T5_RT/dwm-modern/core.sock"
sleep 0.6
kill -0 "$T5_WM" 2>/dev/null || { echo "FAIL: dwm-modern exited on Xephyr dual-screen" >&2; exit 1; }
DISPLAY=":96" python3 - <<'PY'
import ctypes, os
lib = ctypes.CDLL("libX11.so.6")
lib.XOpenDisplay.restype = ctypes.c_void_p
lib.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
lib.XDefaultRootWindow.restype = ctypes.c_ulong
lib.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
lib.XInternAtom.restype = ctypes.c_ulong
lib.XGetWindowProperty.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_long, ctypes.c_long,
    ctypes.c_int, ctypes.c_ulong, ctypes.POINTER(ctypes.c_ulong),
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_ulong),
    ctypes.POINTER(ctypes.c_ulong), ctypes.POINTER(ctypes.c_char_p)
]
lib.XFree.argtypes = [ctypes.c_void_p]
lib.XCloseDisplay.argtypes = [ctypes.c_void_p]

d = lib.XOpenDisplay(os.environ["DISPLAY"].encode())
assert d
root = lib.XDefaultRootWindow(d)
atom = lib.XInternAtom(d, b"_DWM_MODERN_STATE", 1)
assert atom != 0
da = ctypes.c_ulong()
di = ctypes.c_int()
nitems = ctypes.c_ulong()
dl = ctypes.c_ulong()
prop = ctypes.c_char_p()
st = lib.XGetWindowProperty(d, root, atom, 0, 65536, 0, 0,
                            ctypes.byref(da), ctypes.byref(di),
                            ctypes.byref(nitems), ctypes.byref(dl), ctypes.byref(prop))
assert st == 0 and prop.value
data = prop.value.decode(errors="ignore")
lib.XFree(prop)
lib.XCloseDisplay(d)
assert '"monitors":[' in data and '"focused":1' in data, f"unexpected state: {data[:200]}"
PY
stop_pid "$T5_WM"
stop_pid "$T5_XEP"
stop_pid "$T5_XVFB"
echo "  PASS [T5]"

echo "ALL M1 REGRESSION TESTS PASSED"
