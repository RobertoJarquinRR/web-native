#!/usr/bin/env python3
"""Pixel gate for the E5c NV12/P010 plane upload and YUV shaders.

media_color_test renders frame 0 of the synthetic provider through the real
D3D11 sink for each (pixel format, matrix, range, rotation) case. The expected
RGB is the source color bar; the provider encodes it to YUV with the selected
matrix/range and the shader decodes it back. A channel swap, a wrong matrix,
a wrong range or a missing rotation changes the probes.

The provider's pattern is the same one verify_media_frames.py uses: eight
vertical bars, ten 10x10 bit blocks at the top (frame 0 = all black) and a
24x20 orange marker at the bottom-left. The quad fills the 400x640 offscreen
target, so the source point maps linearly through the rotation.
"""
from __future__ import annotations

import argparse
from pathlib import Path

from PIL import Image

W, H = 320, 180
BOX_W, BOX_H = 400, 640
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

CASES = [
    ("nv12_bt709_limited", 0, 5),
    ("nv12_bt709_full", 0, 5),
    ("nv12_bt601_limited", 0, 5),
    ("nv12_bt2020_limited", 0, 5),
    ("p010_bt709_limited", 0, 3),
    ("p010_bt709_full", 0, 3),
    ("p010_bt601_limited", 0, 3),
    ("nv12_rot90_limited", 90, 5),
    ("nv12_rot180_limited", 180, 5),
    ("nv12_rot270_limited", 270, 5),
]

CHECKS: list[dict] = []


def check(name: str, ok: bool, detail: str) -> bool:
    CHECKS.append({"name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] color: {name} - {detail}")
    return bool(ok)


def source_to_display(u: float, v: float, rotation: int) -> tuple[float, float]:
    """Inverse of the shader's display->texture rotation map."""
    if rotation == 90:
        return 1.0 - v, u
    if rotation == 180:
        return 1.0 - u, 1.0 - v
    if rotation == 270:
        return v, 1.0 - u
    return u, v


def close(actual: tuple[int, int, int], expected: tuple[int, int, int],
          tolerance: int) -> bool:
    return all(abs(a - b) <= tolerance for a, b in zip(actual, expected))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()
    root = Path(args.dir)

    for name, rotation, tolerance in CASES:
        path = root / f"color_{name}.png"
        image = Image.open(path).convert("RGB")
        check(f"{name}: size", image.size == (BOX_W, BOX_H), str(image.size))
        probes = [("bar %d" % i, 20 + 40 * i, 90, BARS[i]) for i in range(8)]
        probes.append(("marker", 12, 170, MARKER))
        for label, sx, sy, expected in probes:
            u = (sx + 0.5) / W
            v = (sy + 0.5) / H
            s, t = source_to_display(u, v, rotation)
            px = min(max(int(round(s * (BOX_W - 1))), 0), BOX_W - 1)
            py = min(max(int(round(t * (BOX_H - 1))), 0), BOX_H - 1)
            actual = image.getpixel((px, py))[:3]
            check(f"{name}: {label}", close(actual, expected, tolerance),
                  f"{actual} != {expected} at ({px},{py})")

    passed = sum(1 for item in CHECKS if item["ok"])
    total = len(CHECKS)
    print(f"media color: {passed}/{total} passed")
    return 0 if passed == total else 1


if __name__ == "__main__":
    raise SystemExit(main())
