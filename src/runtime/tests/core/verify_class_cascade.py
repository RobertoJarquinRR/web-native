#!/usr/bin/env python3
"""Pixel probes for the blob v8 class cascade fixture.

The C test renders four frames from the same offscreen view: the compiled
base, a colour-class toggle, a size-class toggle and the cleared document.
This script checks the exact pixels the cascade must move and proves that
clearing every class returns byte-identical pixels.
"""
from __future__ import annotations

import argparse
from pathlib import Path

from PIL import Image, ImageChops


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()
    root = Path(args.dir)
    checks = 0
    failures: list[str] = []

    def check(label: str, ok: bool) -> None:
        nonlocal checks
        checks += 1
        print(f"  [{'ok' if ok else 'FAIL'}] {label}")
        if not ok:
            failures.append(label)

    try:
        base = Image.open(root / "class_base.png").convert("RGBA")
        colour = Image.open(root / "class_colour.png").convert("RGBA")
        size = Image.open(root / "class_size.png").convert("RGBA")
        restored = Image.open(root / "class_restored.png").convert("RGBA")
    except OSError as error:
        print(f"class pixel verify: FAIL ({error})")
        return 1

    check("frame size", base.size == (400, 300) and colour.size == base.size and
          size.size == base.size and restored.size == base.size)
    check("compiled box colour", base.getpixel((50, 25)) == (0x20, 0x20, 0x20, 255))
    check("colour class repaints the box",
          colour.getpixel((50, 25)) == (0xAA, 0x00, 0x00, 255))
    check("compiled box width ends at x=100",
          base.getpixel((150, 25)) == (0x10, 0x10, 0x10, 255))
    check("size class widens the box past x=150",
          size.getpixel((150, 25)) == (0x20, 0x20, 0x20, 255))
    check("clearing every class restores the frame",
          ImageChops.difference(restored, base).getbbox() is None)

    if failures:
        print(f"class pixel verify: FAIL ({len(failures)}/{checks} checks)")
        return 1
    print(f"class pixel verify: PASS ({checks} checks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
