#!/usr/bin/env python3
"""Pixel gate for the E5a.2 one-shot snapshot thumbnail.

media_snapshot_test dumps the native 1920x1080 BGRA frame captured at 2 s and
the 320x180 thumbnail returned by wn_media_snapshot_file() for the same
position. This gate compares the thumbnail with an independent box downscale of
the native frame (PIL), so it checks the engine's scaling, geometry and channel
order without needing a decoder on the Python side.

The fixture is generated color content, not a golden image: the checks assert
size, alpha, real content, a bounded mean error against the box reference, and
that the correct RGB order is closer than a channel-swapped one.
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageStat

NATIVE_W, NATIVE_H = 1920, 1080
THUMB_W, THUMB_H = 320, 180
MEAN_TOLERANCE = 8.0
NEAR_TOLERANCE = 32
NEAR_RATIO = 0.90
CHECKS: list[dict] = []


def check(name: str, ok: bool, detail: str) -> bool:
    CHECKS.append({"name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] snapshot: {name} - {detail}")
    return bool(ok)


def load_bgra(path: Path, width: int, height: int) -> Image.Image:
    raw = path.read_bytes()
    if len(raw) != width * height * 4:
        raise SystemExit(f"{path}: expected {width * height * 4} bytes, got {len(raw)}")
    return Image.frombytes("RGBA", (width, height), raw, "raw", "BGRA")


def variance(image: Image.Image) -> float:
    stat = ImageStat.Stat(image.convert("RGB"))
    return sum(stat.stddev) / 3.0


def mean_abs_rgb(a: Image.Image, b: Image.Image) -> float:
    diff = ImageChops.difference(a.convert("RGB"), b.convert("RGB"))
    stat = ImageStat.Stat(diff)
    return sum(stat.mean) / 3.0


def near_ratio(a: Image.Image, b: Image.Image, tolerance: int) -> float:
    pa = a.convert("RGB").tobytes()
    pb = b.convert("RGB").tobytes()
    total = len(pa) // 3
    near = 0
    for i in range(0, len(pa), 3):
        if (abs(pa[i] - pb[i]) <= tolerance and
                abs(pa[i + 1] - pb[i + 1]) <= tolerance and
                abs(pa[i + 2] - pb[i + 2]) <= tolerance):
            near += 1
    return near / total if total else 0.0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()
    root = Path(args.dir)
    native_path = root / "snap_1080p_2s_native.bgra"
    thumb_path = root / "snap_1080p_2s_320x180.bgra"
    if not native_path.is_file() or not thumb_path.is_file():
        print("media snapshot thumbnail: SKIP (snapshot dumps missing)")
        return 0

    native = load_bgra(native_path, NATIVE_W, NATIVE_H)
    thumb = load_bgra(thumb_path, THUMB_W, THUMB_H)
    reference = native.convert("RGB").resize((THUMB_W, THUMB_H), Image.BOX)

    check("native dump is 1920x1080", native.size == (NATIVE_W, NATIVE_H),
          str(native.size))
    check("thumbnail dump is 320x180", thumb.size == (THUMB_W, THUMB_H),
          str(thumb.size))
    check("native dump has real video content", variance(native) > 15.0,
          f"stddev={variance(native):.1f}")

    alpha = thumb.getchannel("A")
    alpha_min, alpha_max = alpha.getextrema()
    check("thumbnail alpha is opaque", alpha_min == 255 and alpha_max == 255,
          f"min={alpha_min} max={alpha_max}")

    colors = len(thumb.convert("RGB").getcolors(1 << 20) or [])
    check("thumbnail is not blank", variance(thumb) > 15.0 and colors > 256,
          f"stddev={variance(thumb):.1f} colors={colors}")

    diff = mean_abs_rgb(thumb, reference)
    check("thumbnail matches the box-downscaled native frame",
          diff <= MEAN_TOLERANCE, f"mean_abs={diff:.2f} tolerance={MEAN_TOLERANCE}")

    near = near_ratio(thumb, reference, NEAR_TOLERANCE)
    check("at least 90% of thumbnail pixels are near the box reference",
          near >= NEAR_RATIO, f"near={near:.3f} tolerance={NEAR_TOLERANCE}")

    swapped = reference.copy()
    r, g, b = swapped.split()
    swapped = Image.merge("RGB", (b, g, r))
    swapped_diff = mean_abs_rgb(thumb, swapped)
    check("thumbnail keeps BGRA->RGBA channel order",
          diff < swapped_diff * 0.75,
          f"correct={diff:.2f} swapped={swapped_diff:.2f}")

    failed = sum(1 for item in CHECKS if not item["ok"])
    if failed:
        print(f"media snapshot thumbnail: {len(CHECKS) - failed}/{len(CHECKS)} passed")
        print(f"media snapshot thumbnail: FAIL ({failed}/{len(CHECKS)})")
        return 1
    print(f"media snapshot thumbnail: {len(CHECKS)}/{len(CHECKS)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
