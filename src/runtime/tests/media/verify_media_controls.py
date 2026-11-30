#!/usr/bin/env python3
"""Pixel gate for the native <video controls> bar (E8).

Checks the 1280x720 offscreen evidence produced by media_controls_test:
  - controls_disabled.png: IDLE -> dark disabled bar, no frame;
  - controls_error.png: provider error -> reddish disabled bar;
  - controls_playing.png: real frame + bar with the pause icon and ~80% seek;
  - controls_paused.png: same frame at 5 s, play icon and ~50% seek.
Also crops the 160x90 narrow video to controls_narrow.png and verifies its bar.

The expected geometry matches the fixture (main 960x540 at the origin, narrow
160x90 at 1000,16) and the documented layout: a 40 px bar at the bottom of the
main box and a 20 px bar for the narrow box.
"""
from __future__ import annotations

import argparse
from pathlib import Path

from PIL import Image

CHECKS: list[dict] = []

MAIN = (0, 0, 960, 540)
MAIN_BAR = (0, 500, 960, 40)
NARROW = (1000, 16, 160, 90)
PLAIN = (1000, 140, 160, 90)
PLAY_BUTTON = (7, 507, 26, 26)
SEEK = (103, 518, 742, 5)          # approximate middle track band
PAGE_BG = (16, 16, 16)
PLACEHOLDER = (35, 42, 54)


def check(group: str, name: str, ok: bool, detail: str) -> bool:
    CHECKS.append({"group": group, "name": name, "ok": bool(ok), "detail": detail})
    print(f"[{'ok  ' if ok else 'FAIL'}] {group}: {name} - {detail}")
    return bool(ok)


def px(img: Image.Image, x: float, y: float) -> tuple[int, int, int]:
    return img.getpixel((int(round(x)), int(round(y))))[:3]


def luminance(color: tuple[int, int, int]) -> float:
    return 0.2126 * color[0] + 0.7152 * color[1] + 0.0722 * color[2]


def close(actual: tuple[int, int, int], expected: tuple[int, int, int],
          tolerance: int = 4) -> bool:
    return all(abs(a - b) <= tolerance for a, b in zip(actual, expected))


def count_bright(img: Image.Image, box: tuple[int, int, int, int],
                 minimum: int = 150) -> int:
    x, y, w, h = box
    total = 0
    for yy in range(y, y + h):
        for xx in range(x, x + w):
            if luminance(px(img, xx, yy)) >= minimum:
                total += 1
    return total


def region_diff(a: Image.Image, b: Image.Image,
                box: tuple[int, int, int, int]) -> int:
    x, y, w, h = box
    diff = 0
    for yy in range(y, y + h):
        for xx in range(x, x + w):
            if px(a, xx, yy) != px(b, xx, yy):
                diff += 1
    return diff


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", required=True)
    args = parser.parse_args()
    root = Path(args.dir)

    disabled = Image.open(root / "controls_disabled.png").convert("RGB")
    error = Image.open(root / "controls_error.png").convert("RGB")
    playing = Image.open(root / "controls_playing.png").convert("RGB")
    paused = Image.open(root / "controls_paused.png").convert("RGB")

    check("capture", "all 1280x720",
          all(image.size == (1280, 720) for image in
              (disabled, error, playing, paused)), str(playing.size))

    # Disabled (IDLE): placeholder above, dark bar at the bottom of the box.
    check("disabled", "video area is the neutral placeholder",
          close(px(disabled, 480, 250), PLACEHOLDER),
          str(px(disabled, 480, 250)))
    bar = px(disabled, 480, 534)   # below the seek track: bar background
    check("disabled", "bar is dark and visible", luminance(bar) < 45, str(bar))
    check("disabled", "bar stays inside the video box",
          luminance(px(disabled, 480, 498)) > 20 and
          close(px(disabled, 480, 545), PAGE_BG),
          f"above={px(disabled, 480, 498)} below={px(disabled, 480, 545)}")

    # Error: same geometry, error palette (red-dominant).
    err_bar = px(error, 480, 520)
    check("error", "bar is red-dominant",
          err_bar[0] > err_bar[1] + 12 and err_bar[0] > err_bar[2] + 10,
          str(err_bar))
    check("error", "error bar differs from the disabled bar",
          err_bar != bar, f"{err_bar} vs {bar}")

    # Playing: a real frame above the bar.
    frame_px = px(playing, 100, 100)
    check("playing", "a decoded frame fills the box",
          not close(frame_px, PLACEHOLDER), str(frame_px))
    check("playing", "bar is still on top of the frame",
          luminance(px(playing, 480, 534)) < 100,
          str(px(playing, 480, 534)))
    check("playing", "play/pause button is painted",
          count_bright(playing, PLAY_BUTTON) > 40,
          str(count_bright(playing, PLAY_BUTTON)))
    check("playing", "pause icon differs from the play icon",
          region_diff(playing, paused, PLAY_BUTTON) > 20,
          str(region_diff(playing, paused, PLAY_BUTTON)))

    # Seek: playing is at ~80%, paused at ~50%.
    x25 = SEEK[0] + SEEK[2] * 0.25
    x75 = SEEK[0] + SEEK[2] * 0.75
    y = SEEK[1] + SEEK[3] / 2
    check("seek", "playing fill passes 75%",
          luminance(px(playing, x75, y)) > 180, str(px(playing, x75, y)))
    check("seek", "paused fill stops before 75%",
          luminance(px(paused, x75, y)) < 180, str(px(paused, x75, y)))
    check("seek", "paused fill passes 25%",
          luminance(px(paused, x25, y)) > 180, str(px(paused, x25, y)))
    check("seek", "the two positions paint different fills",
          px(playing, x75, y) != px(paused, x75, y),
          f"{px(playing, x75, y)} vs {px(paused, x75, y)}")

    # Narrow video: crop it as its own evidence PNG and check the scaled bar.
    narrow = playing.crop((NARROW[0], NARROW[1],
                           NARROW[0] + NARROW[2], NARROW[1] + NARROW[3]))
    narrow.save(root / "controls_narrow.png")
    check("narrow", "crop is 160x90", narrow.size == (160, 90), str(narrow.size))
    narrow_bar = px(narrow, 100, 87)
    check("narrow", "bar is visible at the bottom", luminance(narrow_bar) < 100,
          str(narrow_bar))
    check("narrow", "play button is inside the narrow bar",
          count_bright(narrow, (4, 74, 13, 13)) > 8,
          str(count_bright(narrow, (4, 74, 13, 13))))

    # A video without controls never paints a bar.
    check("plain", "no control bar on a controls-less video",
          close(px(playing, 1080, 225), PLACEHOLDER),
          str(px(playing, 1080, 225)))

    passed = sum(1 for item in CHECKS if item["ok"])
    total = len(CHECKS)
    print(f"media controls: {passed}/{total} passed")
    return 0 if passed == total else 1


if __name__ == "__main__":
    raise SystemExit(main())
