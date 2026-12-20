#!/usr/bin/env python3
"""ASuckless Brand & Icon Generator — Unit-Space Geometric SVG / PNG.

Inherits the exact 60-degree / golden-ratio geometry and
Obsidian & Aurora-Cyan-Violet palette from the ALX VON monogram.

Generates:
  1. Project logo (doc/images/logo.svg, logo.png)     — Deconstructed Tiling Rhombus (3c1)
  2. Bar icon     (doc/images/bar-icon.svg, .png)     — Crisp 0-Alpha Top-Bar Mark

Usage:
  python3 tools/gen_logo.py            # generates SVGs and PNGs (via rsvg-convert)
  python3 tools/gen_logo.py --svg-only # generates SVGs only
"""
import argparse
import math
import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
PHI = (math.sqrt(5.0) - 1.0) / 2.0
SQRT3 = math.sqrt(3.0)


def poly(pts, close=False):
    d = "M " + " L ".join(f"{x:.4f},{y:.4f}" for x, y in pts)
    return d + (" Z" if close else "")


def seg(a, b):
    return f"M {a[0]:.4f},{a[1]:.4f} L {b[0]:.4f},{b[1]:.4f}"


COMMON_DEFS = """  <defs>
    <radialGradient id="bg-obsidian" cx="50%" cy="44%" r="68%">
      <stop offset="0%" stop-color="#171C2B" />
      <stop offset="62%" stop-color="#0B0E16" />
      <stop offset="100%" stop-color="#050609" />
    </radialGradient>
    <linearGradient id="sigil-grad" gradientUnits="userSpaceOnUse" x1="-45" y1="-85" x2="45" y2="85">
      <stop offset="0%" stop-color="#FFFFFF" />
      <stop offset="52%" stop-color="#C8E6FF" />
      <stop offset="100%" stop-color="#9D8CFF" />
    </linearGradient>
    <linearGradient id="core-grad" gradientUnits="userSpaceOnUse" x1="-25" y1="-40" x2="25" y2="55">
      <stop offset="0%" stop-color="#70E1F5" />
      <stop offset="55%" stop-color="#8EC5FF" />
      <stop offset="100%" stop-color="#B084FF" />
    </linearGradient>
    <linearGradient id="core-grad-vivid" gradientUnits="userSpaceOnUse" x1="-30" y1="-35" x2="30" y2="45">
      <stop offset="0%" stop-color="#6BF0FF" />
      <stop offset="50%" stop-color="#70C8FF" />
      <stop offset="100%" stop-color="#B380FF" />
    </linearGradient>
    <linearGradient id="frame-grad" gradientUnits="userSpaceOnUse" x1="0" y1="-92" x2="0" y2="92">
      <stop offset="0%" stop-color="#E2F1FF" stop-opacity="0.72" />
      <stop offset="50%" stop-color="#9D8CFF" stop-opacity="0.45" />
      <stop offset="100%" stop-color="#70E1F5" stop-opacity="0.65" />
    </linearGradient>
    <linearGradient id="badge-rim" x1="0%" y1="0%" x2="100%" y2="100%">
      <stop offset="0%" stop-color="#C8E6FF" stop-opacity="0.38" />
      <stop offset="50%" stop-color="#9D8CFF" stop-opacity="0.18" />
      <stop offset="100%" stop-color="#70E1F5" stop-opacity="0.42" />
    </linearGradient>
    <filter id="aurora-glow" x="-30%" y="-30%" width="160%" height="160%">
      <feGaussianBlur stdDeviation="1.4" result="blur" />
      <feMerge>
        <feMergeNode in="blur" />
        <feMergeNode in="SourceGraphic" />
      </feMerge>
    </filter>
  </defs>"""


def build_project_logo_svg():
    """Project Logo: Deconstructed multi-window frames inside the 60-deg rhombus."""
    SIDE = 100.0
    H = SIDE * SQRT3 / 2.0
    W = SIDE / 2.0
    SCALE = 0.88
    SW = 1.45

    T, L, R, B = (0.0, -H), (-W, 0.0), (W, 0.0), (0.0, H)
    FRAME_K = 1.062
    FT, FL, FR, FB = (
        (0.0, -H * FRAME_K),
        (-W * FRAME_K, 0.0),
        (W * FRAME_K, 0.0),
        (0.0, H * FRAME_K),
    )

    BAR_K = 1.0 - PHI
    BAR_Y = -H + BAR_K * H
    BAR_X = W * BAR_K

    OCT_CY = 62.5
    OCT_R = 5.8
    oct_pts = [
        (
            OCT_R * math.cos(-math.pi / 2 + 2 * math.pi * k / 8),
            OCT_CY + OCT_R * 1.15 * math.sin(-math.pi / 2 + 2 * math.pi * k / 8),
        )
        for k in range(8)
    ]

    window_paths = """      <path d="M -21,-24 L 21,-24" />
      <path d="M -21,-15 L -21,24 L -3,24" />
      <path d="M 4,-15 L 21,-15 L 21,0" />
      <path d="M 4,8 L 21,8 L 21,24" />"""

    return f"""<svg xmlns="http://www.w3.org/2000/svg" width="512" height="512" viewBox="-100 -100 200 200">
  <!-- ASuckless Project Logo: Deconstructed Tiling Rhombus -->
{COMMON_DEFS}
  <rect x="-96" y="-96" width="192" height="192" rx="32" fill="url(#bg-obsidian)" stroke="url(#badge-rim)" stroke-width="1.0" />
  <g transform="scale({SCALE:.4f})" fill="none" stroke-linecap="round" stroke-linejoin="miter" stroke-miterlimit="10">
    <path d="{poly([FT, FR, FB, FL], close=True)}" stroke="url(#frame-grad)" stroke-width="{SW * 0.62:.4f}" />
    <g stroke="url(#sigil-grad)" stroke-width="{SW * 1.15:.4f}" filter="url(#aurora-glow)">
      <path d="{poly([L, T, R, B], close=True)}" />
      <path d="{seg((-BAR_X, BAR_Y), (BAR_X, BAR_Y))}" stroke-width="{SW * 1.05:.4f}" />
    </g>
    <g stroke="url(#sigil-grad)" stroke-opacity="0.32" stroke-width="0.95">
      <path d="M -50.0,0.0 L -29.0,0.0" />
      <path d="M 29.0,0.0 L 50.0,0.0" />
    </g>
    <g stroke="url(#core-grad-vivid)" stroke-width="2.35" filter="url(#aurora-glow)">
{window_paths}
    </g>
    <g stroke="#E6FBFF" stroke-opacity="0.58" stroke-width="0.65">
{window_paths}
    </g>
    <path d="{poly(oct_pts, close=True)}" stroke="url(#core-grad)" stroke-width="{SW * 0.78:.4f}" stroke-opacity="0.78" />
  </g>
</svg>
"""


def build_bar_icon_svg():
    """Minimal 0-Alpha Top-Bar System Mark (transparent canvas, crisp at 16-24px)."""
    H = 100.0 * SQRT3 / 2.0
    W = 50.0
    BAR_K = 1.0 - PHI
    BAR_Y = -H + BAR_K * H
    BAR_X = W * BAR_K
    return f"""<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64" viewBox="-100 -100 200 200">
  <!-- ASuckless Top-Bar Minimal Mark -->
  <g fill="none" stroke-linecap="round" stroke-linejoin="miter" stroke-miterlimit="10">
    <path d="M -{W:.4f},0 L 0,-{H:.4f} L {W:.4f},0 L 0,{H:.4f} Z" stroke="#E2F1FF" stroke-width="9.5" />
    <path d="M -{BAR_X:.4f},{BAR_Y:.4f} L {BAR_X:.4f},{BAR_Y:.4f}" stroke="#E2F1FF" stroke-width="8.5" />
    <path d="M -18,-10 L -18,24 L -2,24" stroke="#70E1F5" stroke-width="9.0" />
    <path d="M 5,-10 L 18,-10 L 18,4" stroke="#70E1F5" stroke-width="9.0" />
  </g>
</svg>
"""


def render_png(svg_path, png_path, size):
    rsvg = shutil.which("rsvg-convert")
    if not rsvg:
        print(f"warning: rsvg-convert not found, skipping {png_path}", file=sys.stderr)
        return
    subprocess.run([rsvg, "-w", str(size), "-h", str(size), "-o", png_path, svg_path], check=True)


def main():
    parser = argparse.ArgumentParser(description="Generate ASuckless SVG/PNG brand assets.")
    parser.add_argument("--svg-only", action="store_true", help="Only write SVG files.")
    args = parser.parse_args()

    out_dir = os.path.join(ROOT, "doc", "images")
    os.makedirs(out_dir, exist_ok=True)

    assets = [
        ("logo", build_project_logo_svg(), 512),
        ("bar-icon", build_bar_icon_svg(), 64),
    ]
    for name, svg_src, size in assets:
        svg_path = os.path.join(out_dir, f"{name}.svg")
        with open(svg_path, "w", encoding="utf-8") as f:
            f.write(svg_src)
        print(f"wrote {svg_path}")
        if not args.svg_only:
            png_path = os.path.join(out_dir, f"{name}.png")
            render_png(svg_path, png_path, size)
            print(f"wrote {png_path}")


if __name__ == "__main__":
    main()
