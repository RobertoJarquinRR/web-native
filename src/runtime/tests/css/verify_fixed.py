#!/usr/bin/env python3
"""Pixel + layout acceptance for `position: fixed`.

The fixture is a real HTML/CSS page compiled by `frontend-rust --emit-blob`.
A short root contains a scrollable list and fixed boxes (one inside the
scroller). The scrolled PNG is rendered after a wheel event, so the flow content
must move while every fixed box stays at its viewport rect.
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

from PIL import Image

CHECKS: list[dict] = []

PAGE_BG = (240, 240, 240)
HOST = (221, 221, 221)
RED = (204, 51, 51)
PURPLE = (153, 51, 204)
BLUE = (0, 119, 170)
GREEN = (34, 170, 102)
ORANGE = (204, 170, 34)   # #ccaa22 at the scroller right edge

EXPECTED_RECTS = {
    "scroller": (20, 20, 240, 160),
    "content": (20, 20, 240, 480),
    "badge": (330, 250, 60, 40),
    "nested": (364, 224, 16, 16),
    "topbadge": (10, 10, 50, 20),
    "bar": (10, 60, 380, 12),
}

EXPECTED_STYLE = {
    # id: (position, inset top/right/bottom/left, mask)
    "badge": ("fixed", [0.0, 10.0, 10.0, 0.0], 0b0110),
    "nested": ("fixed", [0.0, 20.0, 60.0, 0.0], 0b0110),
    "topbadge": ("fixed", [10.0, 0.0, 0.0, 10.0], 0b1001),
    "bar": ("fixed", [60.0, 10.0, 0.0, 10.0], 0b1011),
}


def check(group: str, name: str, ok: bool, detail: str) -> bool:
    CHECKS.append({"group": group, "name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] {group}: {name} - {detail}")
    return bool(ok)


def px(img: Image.Image, x: float, y: float) -> tuple[int, int, int]:
    return img.getpixel((int(round(x)), int(round(y))))[:3]


def node_with_id(nodes: list[dict], element_id: str) -> dict | None:
    needle = f"#{element_id}"
    for node in nodes:
        if needle in str(node.get("name", "")):
            return node
    return None


def rect_of(nodes: list[dict], element_id: str) -> tuple[int, int, int, int]:
    node = node_with_id(nodes, element_id)
    if node is None:
        raise KeyError(element_id)
    return (int(round(node["x"])), int(round(node["y"])),
            int(round(node["w"])), int(round(node["h"])))


def dump_checks(dump: Path, blob: Path) -> bool:
    completed = subprocess.run([str(dump), "--json", str(blob)],
                               capture_output=True, text=True)
    if completed.returncode != 0:
        return check("dump", "wnui-dump --json", False,
                     (completed.stdout + completed.stderr).strip())
    document = json.loads(completed.stdout)
    ok = check("dump", "format is wnui/10",
               document.get("format") == "wnui/10", f"{document.get('format')!r}")
    nodes = document.get("nodes") or []
    for element_id, expected in EXPECTED_STYLE.items():
        node = node_with_id(nodes, element_id)
        if node is None:
            ok = check("dump", element_id, False, "node missing") and ok
            continue
        position, inset, mask = expected
        actual = (node.get("position"), node.get("inset"), node.get("inset_mask"))
        ok = check("dump", element_id, actual == (position, inset, mask),
                   f"{actual} == {(position, inset, mask)}") and ok
    return ok


def layout_checks(nodes: list[dict]) -> bool:
    ok = True
    for element_id, expected in EXPECTED_RECTS.items():
        try:
            actual = rect_of(nodes, element_id)
        except KeyError:
            ok = check("layout", element_id, False, "node missing") and ok
            continue
        ok = check("layout", element_id, actual == expected,
                   f"{actual} == {expected}") and ok
    return ok


def color_checks_scroll0(img: Image.Image) -> bool:
    ok = True

    def probe(name: str, point: tuple[float, float],
              expected: tuple[int, int, int]) -> bool:
        actual = px(img, *point)
        return check("raster", name, actual == expected,
                     f"{point}={actual} expected {expected}")

    ok = probe("page background", (395, 5), PAGE_BG) and ok
    ok = probe("scroller content reaches its right edge", (250, 175), ORANGE) and ok
    ok = probe("top fixed badge", (30, 20), BLUE) and ok
    ok = probe("fixed bar stretches left to right", (200, 65), GREEN) and ok
    ok = probe("fixed badge anchors bottom-right", (340, 260), RED) and ok
    ok = probe("nested fixed badge ignores its fixed parent", (370, 230), PURPLE) and ok
    ok = probe("flow stripe under the fixed bar", (30, 100), GREEN) and ok
    return ok


def color_checks_scrolled(img: Image.Image) -> bool:
    ok = True

    def probe(name: str, point: tuple[float, float],
              expected: tuple[int, int, int]) -> bool:
        actual = px(img, *point)
        return check("raster scrolled", name, actual == expected,
                     f"{point}={actual} expected {expected}")

    ok = probe("scroller content moved", (30, 100), BLUE) and ok
    ok = probe("top fixed badge did not move", (30, 20), BLUE) and ok
    ok = probe("fixed bar did not move", (200, 65), GREEN) and ok
    ok = probe("fixed badge did not move", (340, 260), RED) and ok
    ok = probe("nested fixed badge did not move", (370, 230), PURPLE) and ok
    ok = probe("unchanged page background", (395, 5), PAGE_BG) and ok
    return ok


def main() -> int:
    parser = argparse.ArgumentParser(description="fixed fixture verifier")
    parser.add_argument("--png", required=True)
    parser.add_argument("--scrolled", required=True)
    parser.add_argument("--report", required=True)
    parser.add_argument("--blob", required=True)
    parser.add_argument("--dump", required=True)
    parser.add_argument("--backend", choices=("wgpu", "d3d11"), default="d3d11")
    args = parser.parse_args()

    ok = dump_checks(Path(args.dump), Path(args.blob))
    report = json.loads(Path(args.report).read_text(encoding="utf-8"))
    sizes = {f"{item['width']}x{item['height']}": item for item in report["sizes"]}
    ok = check("report", "400x300 layout present", "400x300" in sizes,
               f"sizes={sorted(sizes)}") and ok
    if ok:
        ok = layout_checks(sizes["400x300"]["nodes"]) and ok

    img = Image.open(args.png).convert("RGB")
    ok = check(f"raster/{args.backend}", "PNG size", img.size == (400, 300),
               f"{img.size}") and ok
    if img.size == (400, 300):
        ok = color_checks_scroll0(img) and ok

    scrolled = Image.open(args.scrolled).convert("RGB")
    ok = check(f"raster/{args.backend}", "scrolled PNG size",
               scrolled.size == (400, 300), f"{scrolled.size}") and ok
    if scrolled.size == (400, 300):
        ok = color_checks_scrolled(scrolled) and ok

    failed = [item for item in CHECKS if not item["ok"]]
    print(f"\nfixed verify ({args.backend}): "
          f"{len(CHECKS) - len(failed)}/{len(CHECKS)} passed")
    if failed:
        for item in failed:
            print(f"  FAILED {item['group']}: {item['name']} - {item['detail']}")
        return 1
    print(f"fixed verify ({args.backend}): PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
