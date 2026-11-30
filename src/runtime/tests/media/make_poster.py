#!/usr/bin/env python3
"""Deterministic 300x150 poster for the media suite.

The size matches the documented video default (300x150), so `object-fit:
contain/cover` has an exact expected geometry even in phase A (no poster size
probe yet). The fill is a solid distinctive color with a small corner mark so a
solid-fill regression is still visible if one is ever added.
"""
from __future__ import annotations

import sys
from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
PAGE = HERE / "page"
COLOR = "#c0392b"
MARK = "#f5f5f5"


def main() -> int:
    # suites.py passes the staged page inside the run directory; the default
    # stays the fixture page for a manual run.
    page = Path(sys.argv[1]) if len(sys.argv) > 1 else PAGE
    poster = page / "posters" / "poster.png"
    poster.parent.mkdir(parents=True, exist_ok=True)
    image = Image.new("RGB", (300, 150), COLOR)
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 9, 9), fill=MARK)
    image.save(poster)
    print(f"wrote {poster} (300x150)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
