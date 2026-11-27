#!/usr/bin/env python3
"""Evidence gate for the E5a1 benchmark PNGs.

media_bench captures the real offscreen surface after the 3 s sustain window and
after each seek. A black or uniform surface would mean the numbers describe an
empty renderer, so every capture must have real video content.
"""
from __future__ import annotations

import argparse
from pathlib import Path

from PIL import Image, ImageStat

PHASES = ("bench_sustain.png", "bench_seek_5s.png", "bench_seek_2s.png")
FIXTURES = ("bench-1080p", "bench-720p")
CHECKS: list[dict] = []


def check(name: str, ok: bool, detail: str) -> None:
    CHECKS.append({"name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] bench: {name} - {detail}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()
    root = Path(args.dir)
    for fixture in FIXTURES:
        for phase in PHASES:
            path = root / fixture / phase
            if not path.is_file():
                check(f"{fixture}/{phase}", False, "missing")
                continue
            image = Image.open(path).convert("RGB")
            gray = ImageStat.Stat(image.convert("L"))
            colors = len(image.getcolors(200000) or [])
            check(f"{fixture}/{phase} size", image.size == (640, 360),
                  str(image.size))
            check(f"{fixture}/{phase} has video content",
                  gray.stddev[0] > 10.0 and colors > 500,
                  f"stddev={gray.stddev[0]:.1f} colors={colors}")
    passed = sum(1 for c in CHECKS if c["ok"])
    print(f"media bench frames: {passed}/{len(CHECKS)} passed")
    return 0 if passed == len(CHECKS) else 1


if __name__ == "__main__":
    raise SystemExit(main())
