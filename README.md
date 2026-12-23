<p align="center">
  <img src="doc/images/logo.svg" width="160" alt="dwm-modern Logo" />
</p>

# dwm-modern

A modern pure-C11, zero-compositor (0-Alpha solid-color, sharp-rectangle) X11 desktop suite refactored from [suckless.org](https://suckless.org/) `dwm` and `dwm-st`.

## Architecture & Design Boundaries

- **Strict 0-Alpha Pure-Rect UI**: No compositor (`picom`), no ARGB transparency, blur, drop shadows, or rounded corners. Visual hierarchy uses 4-tier solid `#RRGGBB` elevation (`bg.canvas`, `bg.bar`, `bg.surface`, `bg.elevated`), 1px hairline strokes, and 2px semantic accent bars.
- **Layer 0 — `dwm-modern`**: Closed microkernel WM (`PR_SET_CHILD_SUBREAPER`, 2s heartbeat watchdog with 3-miss circuit breaker, 4-layer `restack()`, dynamic `tagcount` + per-tag `T/M/F`, configurable `wm.master_side`, dynamic `rule.*`, multi-monitor strut, atomic `_DWM_MODERN_STATE`, `dwm.sock`).
- **Layer 1 — `dwm-core` + `dwm-ctl`**: Single-threaded headless session hub (centralized config/theme hot-reload, global `XGrabKey` routing, `essential` vs `attached` process supervision with `PR_SET_PDEATHSIG`, optional managed headless `fcitx5`, `XSync IDLETIME` + `systemd-logind` sleep lock coordination).
- **Layer 2 — Persistent Daemons (2)**:
  - `dwm-shell`: Unified 0-Alpha visual shell (`wallpaper`, `bar` with Protocol A script slots, `tray`, `notify`, `ime`, `menu` with inline math/symbol lookup, `sysmon`, `calendar`, `reminder`, `switcher`, `page`).
  - `dwm-clip`: RAM-only clipboard daemon (`XFixes` + inbound/outbound `INCR`) + `shot` (multi-CRTC region/full capture) + `pin` (zoomable floating image pin).
- **Layer 2 — On-Demand Tools (2)**:
  - `dwm-settings`: 7-group native settings panel with live keybinding recorder, native `fcitx5` D-Bus configuration, dynamic status script editor, 6 theme presets, and `--first-run` onboarding.
  - `dwm-lock`: Asymmetric 0-Alpha PAM screen locker with pre-flight auth check, RandR coverage, and overlay suppression.
- **Terminal — `dwm-st`**: Ordered `fonts[]` fallback, `MODE_ALTSCREEN`-aware configurable scrollback (`st.scrollback_lines`), thin 2px 0-Alpha scrollbar, and live `core.sock` theme hot-reload.

## Installation

### Arch Linux (AUR)

```sh
yay -S dwm-modern-git
```

### Build from Source

```sh
make -j7
sudo make install
```

All binaries are built into `build/bin/`: `dwm-modern`, `dwm-core`, `dwm-ctl`, `dwm-clip`, `dwm-shell`, `dwm-settings`, `dwm-lock`, `dwm-st`.

`make install` also installs:
- Default config, app list, and 6 solid themes (`gruvbox`, `dark`, `light`, `nord`, `catppuccin`, `tokyo-night`) to `/usr/local/share/dwm-modern/`.
- Display manager session entry to `/usr/local/share/xsessions/dwm-modern.desktop`.

## Default Keybindings

| Keybinding | Action |
|---|---|
| `Alt + Shift + Enter` | Open terminal (`dwm-st`) |
| `Alt + P` / `Super` | App launcher |
| `Alt + Shift + P` / `Super + R` | Run command menu |
| `Super + V` | Clipboard history menu |
| `Super + S` | System monitor popup |
| `Super + N` | Notification center |
| `Alt + Shift + C` | Close focused window |
| `Alt + 1..9` | Switch workspace |
| `Alt + Shift + 1..9` | Move window to workspace |
| `Alt + J` / `Alt + K` | Focus next / previous window |
| `Alt + T` / `M` / `F` | Set layout: Tile / Monocle / Float |
| `Alt + Tab` | Workspace switcher |
| `Alt + Shift + S` / `Super + Shift + P` | Screenshot (`dwm-clip shot`) |
| `Alt + Shift + L` | Lock screen (`dwm-lock`) |
| `Alt + Shift + R` | Reload configuration |
| `Alt + Shift + Q` | Quit session |

## First-Run & Configuration

- When `~/.config/dwm-modern/dwm-modern.conf` does not exist on startup, `dwm-core` loads built-in survival keybindings and automatically launches `dwm-settings --first-run` once to show keybindings, managed `fcitx5` status, and config persistence details.
- User overrides are saved to `~/.config/dwm-modern/dwm-modern.conf` and hot-reloaded live across `dwm-modern`, `dwm-core`, `dwm-shell`, and `dwm-st`.
- To rebind or remove keys, open `dwm-settings` -> **Keybindings** (or set `key.<Mod>+<Key> = none` in `dwm-modern.conf`).

## Optional Recommended Tools

- **File manager**: [dwm-modern-fm](https://github.com/AlexisVon/dwm-modern-fm) (official zero-config C11 TUI), or `pcmanfm` / `thunar` (GUI)
- **System monitor**: `btop`
- **Input method**: `fcitx5` + `fcitx5-chinese-addons` (automatically managed headlessly when `ime.builtin = true`)
- **Cursor theme**: any Xcursor theme under `/usr/share/icons/` (e.g. `Adwaita`, `Bibata-Modern-Classic`)

## Upstream Baselines & Licenses

| Component | Upstream Repository | Baseline Commit | License |
|---|---|---|---|
| `dwm` | https://git.suckless.org/dwm | `ab7a337` (2026-12-11) | [MIT/X Consortium](licenses/LICENSE.dwm) |
| `dwm-st` | https://git.suckless.org/st | `fdaadd5` (2026-10-16) | [MIT/X Consortium](licenses/LICENSE.st) |

All original components (`libdwmcommon`, `libdwmui`, `dwm-core`, `dwm-ctl`, `dwm-shell`, `dwm-clip`, `dwm-settings`, `dwm-lock`) are licensed under the [MIT License](LICENSE).
