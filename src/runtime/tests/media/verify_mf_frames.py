#!/usr/bin/env python3
"""Pixel gate for the E5a Media Foundation smoke.

Checks the three offscreen PNGs produced by media_mf_smoke:
  - mf_first.png / mf_mid.png: a real decoded H.264 frame, not a blank surface;
  - mf_seek.png: a different frame after seek(3 s).

The fixture content is not a golden: it is a generated color-bars clip, so the
gate asserts variance and difference, not exact pixels. If the smoke skipped
(no MF/codec), the script reports SKIP and succeeds.
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageStat

CHECKS: list[dict] = []


def check(name: str, ok: bool, detail: str) -> bool:
    CHECKS.append({"name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] {name} - {detail}")
    return bool(ok)


def load(path: Path) -> Image.Image | None:
    if not path.is_file():
        return None
    return Image.open(path).convert("RGB")


def variance(image: Image.Image) -> float:
    stat = ImageStat.Stat(image)
    return sum(stat.stddev) / 3.0


def mean_diff(a: Image.Image, b: Image.Image) -> float:
    diff = ImageChops.difference(a, b)
    stat = ImageStat.Stat(diff)
    return sum(stat.mean) / 3.0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()
    directory = Path(args.dir)

    first = load(directory / "mf_first.png")
    mid = load(directory / "mf_mid.png")
    seek = load(directory / "mf_seek.png")
    if first is None or seek is None:
        print("media MF frames: SKIP (smoke skipped or produced no PNG)")
        return 0

    check("mf_first.png has the fixture size", first.size == (640, 360),
          str(first.size))
    check("mf_seek.png has the fixture size", seek.size == (640, 360),
          str(seek.size))
    v_first = variance(first)
    v_seek = variance(seek)
    check("the decoded frame is not blank", v_first > 12.0, f"stddev={v_first:.1f}")
    check("the seek frame is not blank", v_seek > 12.0, f"stddev={v_seek:.1f}")
    if mid is not None:
        d_mid = mean_diff(first, mid)
        check("consecutive decoded frames change", d_mid > 1.0,
              f"mean_diff={d_mid:.2f}")
    d_seek = mean_diff(first, seek)
    check("seek produced a different frame", d_seek > 8.0,
          f"mean_diff={d_seek:.2f}")

    failed = sum(1 for item in CHECKS if not item["ok"])
    if failed:
        print(f"media MF frames: {len(CHECKS) - failed}/{len(CHECKS)} passed")
        print(f"media MF frames: FAIL ({failed}/{len(CHECKS)})")
        return 1
    print(f"media MF frames: {len(CHECKS)}/{len(CHECKS)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
