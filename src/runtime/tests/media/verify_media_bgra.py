#!/usr/bin/env python3
"""Pixel gate for the E5a1 BGRA8 upload path.

media_perf_test renders frame 0 of the synthetic provider while the provider
emits B,G,R,A (the Media Foundation RGB32/ARGB32 memory order). If the sink
swapped or dropped a channel, these probes fail; the RGBA path is already
covered by verify_media_frames.py.

media_perf_test builds a single 400x640 player node, so the 320x180 synthetic
frame is stretched over the whole offscreen target.
"""
from __future__ import annotations

import argparse
from pathlib import Path

from PIL import Image

W, H = 320, 180
BOX = (0, 0, 400, 640)
BARS = [
    (255, 255, 255),
    (255, 255, 0),
    (0, 255, 255),
    (0, 255, 0),
    (255, 0, 255),
    (255, 0, 0),
    (0, 0, 255),
    (0, 0, 0),
]
MARKER = (255, 128, 0)
CHECKS: list[dict] = []


def check(name: str, ok: bool, detail: str) -> bool:
    CHECKS.append({"name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] bgra: {name} - {detail}")
    return bool(ok)


def frame_px(index: int, x: int, y: int) -> tuple[int, int, int]:
    if y < 10:
        bit = x // 12
        if bit < 10 and x - bit * 12 < 10:
            return (255, 255, 255) if (index >> bit) & 1 else (0, 0, 0)
    marker_x = index * (W - 24) // 299
    if marker_x <= x < marker_x + 24 and H - 20 <= y < H:
        return MARKER
    return BARS[(x * 8) // W]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()
    image = Image.open(Path(args.dir) / "perf_bgra.png").convert("RGB")
    bx, by, bw, bh = BOX
    check("size", image.size == (400, 640), str(image.size))

    def px(fx: float, fy: float) -> tuple[int, int, int]:
        sx = bx + (fx + 0.5) * bw / W
        sy = by + (fy + 0.5) * bh / H
        return image.getpixel((int(round(sx)), int(round(sy))))[:3]

    index = 0
    for name, fx, fy in (
        ("bar 0 white", 20, 80),
        ("bar 1 yellow", 60, 80),
        ("bar 5 red", 220, 80),
        ("bar 6 blue", 260, 80),
        ("index bit 0 is black", 5, 5),
        ("marker orange", 8, 170),
    ):
        expected = frame_px(index, fx, fy)
        actual = px(fx, fy)
        check(name, all(abs(a - b) <= 3 for a, b in zip(actual, expected)),
              f"{actual} != {expected}")

    passed = sum(1 for c in CHECKS if c["ok"])
    print(f"media BGRA frame: {passed}/{len(CHECKS)} passed")
    return 0 if passed == len(CHECKS) else 1


if __name__ == "__main__":
    raise SystemExit(main())
