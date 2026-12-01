#!/usr/bin/env python3
"""Pixel evidence for blob v10 gradient fills (D3D11).

The page (gradient.html / gradient.css) holds three absolutely positioned
boxes in a 400x300 viewport:

  .linear    100x60 at (20, 20)   linear-gradient(to right, black, white)
  .diagonal  100x60 at (20, 100)  linear-gradient(45deg, black, white)
  .radial    100x100 at (20, 180) radial-gradient(circle at 50% 50%, white, black)
  .stops     100x40 at (200, 20)   linear-gradient(to right, black, #808080 50%, white)
                                 with border-radius 8

The blob already carries the stops, so this suite only checks the runtime:
the angle mapping for a non-square box, the farthest-corner radial radius and
the sRGB stop interpolation. Every expected value below is computed from that
CSS geometry with the pixel centre at +0.5, never read back from the renderer:

  linear t  = (px + 0.5 - box_x) / box_w                 (angle 90 = to right)
  linear 45 = 0.5 + (u - 0.5) * 0.625 + (v - 0.5) * -0.375
              with u,v the box fractions; the axis is (sin 45 * w / L,
              -cos 45 * h / L), L = |w sin 45| + |h cos 45| = 113.137
  radial t  = |p - centre| / farthest_corner,
              farthest_corner = sqrt(50^2 + 50^2) = 70.7107
  three stops at (225, 40): t=0.255, first segment 0 -> 128/255, so the sRGB
              midpoint is 255 * 0.501961 * 0.51 = 65.3 -> 65 (a linear-light
              ramp would land near 93, so this probe pins the choice)

Colour = 255 * t (black -> white) or 255 * (1 - t) (white -> black), sRGB
interpolation. Tolerance: 3 levels, which covers 8-bit rounding and the D3D11
pixel-centre rule.

Usage:
  python verify_gradients.py --dir out --page page [--dump out/wnui-dump.exe]
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
CHECKS: list[dict] = []

PAGE_BG = (240, 240, 240)
TOLERANCE = 3


def check(group: str, name: str, ok: bool, detail: str) -> bool:
    CHECKS.append({"group": group, "name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] {group}: {name} - {detail}")
    return bool(ok)


def px(img: Image.Image, x: int, y: int) -> tuple[int, int, int]:
    return img.getpixel((x, y))[:3]


def grey(img: Image.Image, x: int, y: int) -> int:
    r, g, b = px(img, x, y)
    return int(round((r + g + b) / 3.0))


def near(actual: int, expected: int, tolerance: int = TOLERANCE) -> bool:
    return abs(actual - expected) <= tolerance


def emit_blob(page: Path, blob: Path) -> bool:
    frontend = ROOT / "src" / "frontend" / "target" / "release" / "frontend-rust.exe"
    if not frontend.is_file():
        check("emit", "frontend-rust.exe", False,
              f"missing {frontend}; run: wn-cli frontend build")
        return False
    blob.parent.mkdir(parents=True, exist_ok=True)
    completed = subprocess.run(
        [str(frontend), "--html", "gradient.html", "--css", "gradient.css",
         "--width", "400", "--height", "300",
         "--emit-blob", str(blob), "--pilot"],
        cwd=page, capture_output=True, text=True,
    )
    ok = check("emit", "frontend-rust --emit-blob gradient", completed.returncode == 0
               and blob.is_file(),
               f"returncode={completed.returncode} blob={blob.is_file()}")
    if not ok:
        print((completed.stdout + completed.stderr).strip())
    return ok


def dump_document(dump: Path, blob: Path) -> dict | None:
    completed = subprocess.run([str(dump), "--json", str(blob)],
                               capture_output=True, text=True)
    if completed.returncode != 0:
        print(f"FAIL: {dump.name} --json {blob}: "
              f"{(completed.stdout + completed.stderr).strip()}")
        return None
    try:
        return json.loads(completed.stdout)
    except json.JSONDecodeError as error:
        print(f"FAIL: {dump.name} --json {blob}: {error}")
        return None


def node_named(nodes: list[dict], suffix: str) -> dict | None:
    for node in nodes:
        if str(node.get("name", "")).endswith(suffix):
            return node
    return None


def document_checks(dump: Path, blob: Path) -> bool:
    ok = True
    document = dump_document(dump, blob)
    if document is None:
        return False
    ok = check("doc", "wnui-dump --json", True,
               f"{document.get('node_count')} nodes, viewport={document.get('viewport')}") and ok
    nodes = document.get("nodes") or []
    cases = (
        ("div.linear", "linear", [90.0, 0.0, 0.0, 0.0], 0, 2),
        ("div.diagonal", "linear", [45.0, 0.0, 0.0, 0.0], 0, 2),
        ("div.radial", "radial", [0.5, 0.5, 0.0, 0.0], 2, 2),
        ("div.stops", "linear", [90.0, 0.0, 0.0, 0.0], 0, 3),
    )
    for suffix, kind, params, flags, stops in cases:
        node = node_named(nodes, suffix)
        if node is None:
            ok = check("doc", suffix, False, "missing node") and ok
            continue
        ok = check("doc", f"{suffix} fill", node.get("fill_kind") == kind
                   and node.get("fill_stops") == stops
                   and node.get("fill_flags") == flags
                   and node.get("fill_params") == params
                   and node.get("background") == "#00000000",
                   f"kind={node.get('fill_kind')} stops={node.get('fill_stops')} "
                   f"flags={node.get('fill_flags')} params={node.get('fill_params')} "
                   f"background={node.get('background')}") and ok
    return ok


def linear_checks(img: Image.Image) -> bool:
    ok = True
    # linear-gradient(to right, #000, #fff) in a 100 px box at x=20.
    probes = (
        (44, 62, "t=(44.5-20)/100=0.245 -> 255*0.245=62"),
        (69, 126, "t=(69.5-20)/100=0.495 -> 255*0.495=126"),
        (94, 190, "t=(94.5-20)/100=0.745 -> 255*0.745=190"),
    )
    for x, expected, comment in probes:
        value = grey(img, x, 50)
        ok = check("pixel/linear", f"column {x}", near(value, expected),
                   f"{value} ~= {expected} ({comment})") and ok
    ok = check("pixel/linear", "vertical invariance",
               near(grey(img, 69, 30), grey(img, 69, 50), 1),
               f"y=30 {grey(img, 69, 30)} vs y=50 {grey(img, 69, 50)}") and ok
    ok = check("pixel/linear", "clamps past the last stop",
               near(grey(img, 119, 50), 254, 2) and near(grey(img, 20, 20), 1),
               f"right edge {grey(img, 119, 50)}, left edge {grey(img, 20, 20)}") and ok
    ok = check("pixel/linear", "outside the box is the page background",
               px(img, 19, 50) == PAGE_BG and px(img, 120, 50) == PAGE_BG
               and px(img, 2, 2) == PAGE_BG,
               f"{px(img, 19, 50)} / {px(img, 120, 50)} / {px(img, 2, 2)}") and ok
    return ok


def diagonal_checks(img: Image.Image) -> bool:
    ok = True
    # 100x60 box at (20,100). Axis (0.625, -0.375); t=0.375 at (60,140).
    ok = check("pixel/diagonal", "45 degrees on a non-square box",
               near(grey(img, 60, 140), 96),
               f"{grey(img, 60, 140)} ~= 96 (t=0.375, 255*0.375=95.6)") and ok
    ok = check("pixel/diagonal", "iso-colour line stays at 45 degrees",
               near(grey(img, 60, 140), grey(img, 70, 150), 1),
               f"{grey(img, 60, 140)} vs {grey(img, 70, 150)} (both t=0.375)") and ok
    ok = check("pixel/diagonal", "the axis, not the box diagonal, sets t",
               near(grey(img, 70, 130), 128),
               f"{grey(img, 70, 130)} ~= 128 (t=0.5, the box centre)") and ok
    ok = check("pixel/diagonal", "top-left corner keeps t=0.375",
               near(grey(img, 20, 100), 96),
               f"{grey(img, 20, 100)} ~= 96 (not 0: 45deg is not the box "
               f"diagonal for a 100x60 box)") and ok
    return ok


def sRGB_checks(img: Image.Image) -> bool:
    ok = True
    # linear-gradient(to right, #000 0%, #808080 50%, #fff 100%), 100 px at
    # x=200. sRGB interpolation: 255 * 0.501961 * (0.51) = 65.3 -> 65.
    ok = check("pixel/srgb", "stops interpolate in sRGB, not linear light",
               near(grey(img, 225, 40), 65),
               f"{grey(img, 225, 40)} ~= 65 (linear-light would be ~93)") and ok
    ok = check("pixel/srgb", "second segment", near(grey(img, 274, 40), 190),
               f"{grey(img, 274, 40)} ~= 190 (t=0.745, "
               f"0.501961 + 0.498039 * 0.49)") and ok
    ok = check("pixel/srgb", "rounded corner follows the solid SDF edge",
               px(img, 200, 20) == PAGE_BG and px(img, 299, 59) == PAGE_BG
               and near(grey(img, 204, 24), 12),
               f"corner {px(img, 200, 20)} is page background, "
               f"inside {grey(img, 204, 24)} ~= 12 (t=0.045)") and ok
    return ok


def radial_checks(img: Image.Image) -> bool:
    ok = True
    # circle at (70, 230), farthest corner sqrt(50^2+50^2)=70.71.
    ok = check("pixel/radial", "centre is the first stop",
               near(grey(img, 70, 230), 252, 4),
               f"{grey(img, 70, 230)} ~= 252 (d=0.71 px, t=0.010)") and ok
    ok = check("pixel/radial", "half radius is the mid colour",
               near(grey(img, 95, 230), 163) and near(grey(img, 45, 230), 167),
               f"right {grey(img, 95, 230)} ~= 163 (t=0.361), "
               f"left {grey(img, 45, 230)} ~= 167 (t=0.347)") and ok
    ok = check("pixel/radial", "farthest-corner radius reaches the corner",
               near(grey(img, 20, 180), 3) and near(grey(img, 119, 279), 3),
               f"corners {grey(img, 20, 180)} / {grey(img, 119, 279)} ~= 3 "
               f"(t=0.99)") and ok
    ok = check("pixel/radial", "radial distance, not a vertical ramp",
               near(grey(img, 70, 181), 80),
               f"{grey(img, 70, 181)} ~= 80 (d=48.50, t=0.686)") and ok
    return ok


def render(exe: Path, blob: Path, png: Path, out: Path) -> bool:
    environment = dict(os.environ)
    environment["WN_RENDERER"] = "d3d11"
    completed = subprocess.run(
        [str(exe), "--document", str(blob), "--render", "400", "300", str(png)],
        cwd=out, capture_output=True, text=True, env=environment,
    )
    for line in (completed.stdout + completed.stderr).splitlines():
        if line.strip():
            print(f"    {line.rstrip()}")
    return check("render", "runtime --document --render (d3d11)",
                 completed.returncode == 0 and png.is_file(),
                 f"returncode={completed.returncode} png={png.is_file()}")


def main() -> int:
    parser = argparse.ArgumentParser(description="blob v10 gradient evidence")
    parser.add_argument("--dir", default=str(HERE / "out"))
    parser.add_argument("--page", default=str(HERE / "page"))
    parser.add_argument("--dump", default=str(HERE / "out" / "wnui-dump.exe"))
    parser.add_argument("--exe", default=None,
                        help="renders the fixture; defaults to "
                             "<dir>/build/card/runtime_css_card.exe")
    args = parser.parse_args()
    out = Path(args.dir).resolve()
    page = Path(args.page).resolve()
    dump = Path(args.dump).resolve()
    exe = (Path(args.exe).resolve() if args.exe
           else out / "build" / "card" / "runtime_css_card.exe")
    blob = out / "emit" / "gradient" / "app.wnui"
    png = out / "render_gradient.png"
    ok = True

    for path, label in ((dump, "wnui-dump"), (exe, "runtime_css_card.exe")):
        if not path.is_file():
            print(f"FAIL: missing {label}: {path}")
            return 1
    if not emit_blob(page, blob):
        return 1
    ok = document_checks(dump, blob) and ok
    if not render(exe, blob, png, out):
        ok = False
    else:
        image = Image.open(png).convert("RGB")
        ok = check("render", "PNG size", image.size == (400, 300),
                   f"{image.size}") and ok
        if image.size == (400, 300):
            ok = linear_checks(image) and ok
            ok = diagonal_checks(image) and ok
            ok = radial_checks(image) and ok
            ok = sRGB_checks(image) and ok

    failed = [item for item in CHECKS if not item["ok"]]
    result = {
        "ok": not failed,
        "total_checks": len(CHECKS),
        "failed_checks": len(failed),
        "tolerance": TOLERANCE,
        "checks": CHECKS,
    }
    (out / "gradient_verify_report.json").write_text(
        json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(f"\ngradient verify: {len(CHECKS) - len(failed)}/{len(CHECKS)} checks passed")
    if failed:
        for item in failed:
            print(f"  FAILED {item['group']}: {item['name']} - {item['detail']}")
        return 1
    print("gradient verify: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
