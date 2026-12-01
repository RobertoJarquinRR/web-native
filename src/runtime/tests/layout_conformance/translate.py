"""Translate one Taffy XML layout fixture into a WebNative subset-v1 page.

The Taffy corpus (https://github.com/DioxusLabs/taffy, MIT) stores each case as
an XML style tree plus the geometry a browser produced for the matching
test_fixtures/<group>/<case>.html page.  This module maps the subset of that
tree the engine contract can express onto a single HTML document with an inline
<style> block, and reports every feature it cannot express as an Unsupported
exception instead of silently dropping it.

The translation is deliberately literal:

* Taffy's browser fixture base sheet makes every div a flex container with
  position: relative and box-sizing: border-box; those are the defaults
  reproduced by the base CSS below, so an absent attribute means the Taffy
  default, not the CSS initial value.
* Every node gets a stable #n<index> id in document order.  The runtime layout
  report names nodes by that id, which is how the runner maps rects back to the
  expectation tree.
* The root is a body child (as #test-root is in the browser fixture), so its
  own rect is compared like any other node and the body plays no part in the
  score.
"""

from __future__ import annotations

import re
import xml.etree.ElementTree as ET
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

_NUMBER = r"-?(?:\d+(?:\.\d*)?|\.\d+)"
_PX = re.compile(rf"^{_NUMBER}px$")
_PCT = re.compile(rf"^{_NUMBER}%$")
_BARE = re.compile(rf"^{_NUMBER}$")
_GRID_AUTO_FILL = re.compile(rf"^repeat\(\s*auto-fill\s*,\s*{_NUMBER}px\s*\)$")

_SIDES = ("top", "right", "bottom", "left")
_MARGINS = tuple(f"margin-{side}" for side in _SIDES)
_PADDINGS = tuple(f"padding-{side}" for side in _SIDES)
_INSETS = _SIDES
_SIZES = ("width", "height")
_MIN_MAX = ("min-width", "min-height", "max-width", "max-height")

# Every attribute the Taffy XML reader understands.  A fixture that carries
# anything else is outside the contract this suite can translate, so it is
# skipped with the attribute name in the report.
_KNOWN_ATTRS = frozenset(
    {
        "display",
        "direction",
        "box-sizing",
        "position",
        "width",
        "height",
        "min-width",
        "min-height",
        "max-width",
        "max-height",
        "top",
        "right",
        "bottom",
        "left",
        "margin-top",
        "margin-right",
        "margin-bottom",
        "margin-left",
        "padding-top",
        "padding-right",
        "padding-bottom",
        "padding-left",
        "border-top",
        "border-right",
        "border-bottom",
        "border-left",
        "column-gap",
        "row-gap",
        "gap",
        "aspect-ratio",
        "align-items",
        "align-self",
        "align-content",
        "justify-items",
        "justify-self",
        "justify-content",
        "text-align",
        "flex-direction",
        "flex-wrap",
        "flex-grow",
        "flex-shrink",
        "flex-basis",
        "grid-template-columns",
        "grid-template-rows",
        "grid-auto-columns",
        "grid-auto-rows",
        "grid-auto-flow",
        "grid-row-start",
        "grid-row-end",
        "grid-column-start",
        "grid-column-end",
        "overflow-x",
        "overflow-y",
        "scrollbar-width",
        "writing-mode",
        "float",
        "clear",
        "contain",
        "flex-line-count",
    }
)

# Attributes that select a code path the engine does not implement.
_UNSUPPORTED_ATTRS = {
    "align-self": "align-self",
    "align-content": "align-content",
    "justify-self": "justify-self",
    "justify-items": "justify-items",
    "grid-template-rows": "grid-template-rows",
    "grid-auto-columns": "grid-auto-columns",
    "grid-auto-rows": "grid-auto-rows",
    "grid-auto-flow": "grid-auto-flow",
    "grid-row-start": "grid-placement",
    "grid-row-end": "grid-placement",
    "grid-column-start": "grid-placement",
    "grid-column-end": "grid-placement",
    "overflow-x": "overflow",
    "overflow-y": "overflow",
    "scrollbar-width": "scrollbar",
    "writing-mode": "writing-mode",
    "float": "float",
    "clear": "clear",
    "contain": "contain",
    "flex-line-count": "flex-line-count",
    "text-align": "text-align",
}

# Feature tags used to group failures in the report.
FEATURE_ORDER = ("min/max", "flex-basis", "wrap", "align", "core")
PRIORITY = FEATURE_ORDER


class Unsupported(Exception):
    """The case uses a feature outside the engine's documented contract."""

    def __init__(self, code: str, detail: str = "", feature: str = "contract"):
        super().__init__(detail or code)
        self.code = code
        self.detail = detail
        self.feature = feature


class FixtureError(Exception):
    """The vendored XML is malformed or its input/expectation trees disagree."""


@dataclass(frozen=True)
class ExpectedNode:
    index: int
    parent: int | None
    x: float
    y: float
    w: float
    h: float

    @property
    def id(self) -> str:
        return f"n{self.index}"


@dataclass(frozen=True)
class Translation:
    group: str
    name: str
    width: int
    height: int
    html: str
    nodes: tuple[ExpectedNode, ...]
    features: frozenset[str]
    pilot: bool


def _is_number(value: str) -> bool:
    return bool(_BARE.match(value.strip()))


def _is_px(value: str) -> bool:
    text = value.strip()
    return bool(_PX.match(text)) or text == "0"


def _is_aspect_ratio(value: str) -> bool:
    """`<ratio>`, `<ratio> / <ratio>` or `auto` (blob v10 field grammar)."""
    text = value.strip()
    if text.lower() == "auto":
        return True
    parts = [part.strip() for part in text.split("/")]
    if len(parts) > 2:
        return False
    return all(
        bool(_BARE.match(part)) and float(part) > 0.0
        for part in parts
    )


def _is_length(value: str, *, percent: bool = False, auto: bool = False) -> bool:
    text = value.strip()
    if text == "auto":
        return auto
    if text == "0" or _PX.match(text):
        return True
    if percent and _PCT.match(text):
        return True
    return bool(_BARE.match(text))


def _has_text(element: ET.Element) -> bool:
    if (element.text or "").strip():
        return True
    for child in element:
        if (child.tail or "").strip():
            return True
        if _has_text(child):
            return True
    return False


def _check_node(element: ET.Element) -> None:
    """Raises Unsupported for the first property this engine cannot express."""
    attrs = element.attrib
    if element.tag != "div":
        raise Unsupported("non-div-node", f"<{element.tag}> cannot be mapped", "contract")
    for key in attrs:
        if key not in _KNOWN_ATTRS:
            raise Unsupported("unsupported-attr", f"attribute {key!r}", "contract")
    for key, code in _UNSUPPORTED_ATTRS.items():
        if key in attrs:
            raise Unsupported(code, f"{key}={attrs[key]!r}", "contract")

    if attrs.get("direction", "ltr") != "ltr":
        raise Unsupported("direction", f"direction={attrs['direction']!r}", "contract")
    if attrs.get("box-sizing", "border-box") != "border-box":
        raise Unsupported("box-sizing", f"box-sizing={attrs['box-sizing']!r}", "contract")

    display = attrs.get("display")
    if display is not None and display not in ("block", "flex", "grid"):
        raise Unsupported("display", f"display={display!r}", "contract")
    if display == "grid":
        tracks = attrs.get("grid-template-columns", "")
        if not _GRID_AUTO_FILL.match(tracks.strip()):
            raise Unsupported(
                "grid-tracks",
                f"grid-template-columns={tracks!r} (engine v2: repeat(auto-fill, <px>))",
                "grid tracks",
            )
        auto_rows = attrs.get("grid-auto-rows")
        if auto_rows is not None and not _is_px(auto_rows):
            raise Unsupported(
                "grid-auto-rows",
                f"grid-auto-rows={auto_rows!r} (engine v2: one px track)",
                "grid tracks",
            )

    if _has_text(element):
        raise Unsupported("text", "text content needs a font measurement", "contract")

    direction = attrs.get("flex-direction")
    if direction is not None and direction not in ("row", "column"):
        raise Unsupported("flex-direction", f"flex-direction={direction!r}", "contract")
    wrap = attrs.get("flex-wrap")
    if wrap is not None and wrap not in ("nowrap", "wrap"):
        raise Unsupported("flex-wrap", f"flex-wrap={wrap!r}", "contract")
    align = attrs.get("align-items")
    if align is not None and align not in (
        "start",
        "stretch",
        "flex-start",
        "center",
        "flex-end",
    ):
        raise Unsupported("align-items", f"align-items={align!r}", "contract")
    justify = attrs.get("justify-content")
    if justify is not None and justify not in (
        "start",
        "end",
        "flex-start",
        "center",
        "flex-end",
        "space-between",
    ):
        raise Unsupported("justify-content", f"justify-content={justify!r}", "contract")
    position = attrs.get("position", "relative")
    if position not in ("static", "relative", "absolute", "fixed", "sticky"):
        raise Unsupported("position", f"position={position!r}", "contract")

    for key in _SIZES + _MIN_MAX + _INSETS:
        value = attrs.get(key)
        if value is not None and not _is_length(value, percent=True, auto=True):
            raise Unsupported("length", f"{key}={value!r}", "contract")

    for key in _MARGINS:
        value = attrs.get(key)
        if value is None:
            continue
        if _PCT.match(value.strip()):
            raise Unsupported(
                "percentage-margin", f"{key}={value!r} (v1 margins are px)", "contract"
            )
        if not _is_length(value, auto=True):
            raise Unsupported("length", f"{key}={value!r}", "contract")

    for key in _PADDINGS + ("column-gap", "row-gap", "gap"):
        value = attrs.get(key)
        if value is None:
            continue
        if _PCT.match(value.strip()):
            raise Unsupported(
                "percentage-box",
                f"{key}={value!r} (v1 padding/gap are px)",
                "contract",
            )
        if not _is_px(value):
            raise Unsupported("length", f"{key}={value!r}", "contract")

    ratio = attrs.get("aspect-ratio")
    if ratio is not None and not _is_aspect_ratio(ratio):
        raise Unsupported(
            "aspect-ratio", f"aspect-ratio={ratio!r} (v10: <number> / <number>)", "contract"
        )

    for key in ("flex-grow", "flex-shrink"):
        value = attrs.get(key)
        if value is not None and not _is_number(value):
            raise Unsupported("flex-number", f"{key}={value!r}", "contract")

    basis = attrs.get("flex-basis")
    if basis is not None and basis != "auto":
        if _PCT.match(basis.strip()):
            raise Unsupported(
                "flex-basis", f"flex-basis={basis!r} (engine: px or auto)", "flex-basis"
            )
        if not _is_length(basis):
            raise Unsupported("flex-basis", f"flex-basis={basis!r}", "flex-basis")

    for key in ("border-top", "border-right", "border-bottom", "border-left"):
        value = attrs.get(key)
        if value is not None and value.strip() not in ("0", "0px"):
            raise Unsupported("border", f"{key}={value!r} (per-side borders)", "contract")


def _check_fixture(case: ET.Element) -> tuple[ET.Element, ET.Element]:
    viewport = case.find("viewport")
    if viewport is not None:
        width = viewport.attrib.get("width", "max-content")
        height = viewport.attrib.get("height", "max-content")
        if width != "max-content" or height != "max-content":
            raise Unsupported(
                "viewport",
                f"viewport={width}x{height} (the harness needs a max-content root)",
                "contract",
            )
    input_element = case.find("input")
    expectations = case.find("expectations")
    if input_element is None or len(input_element) == 0:
        raise FixtureError("fixture has no <input> root")
    if expectations is None or len(expectations) == 0:
        raise FixtureError("fixture has no <expectations> root")
    root = input_element[0]
    width = root.attrib.get("width")
    height = root.attrib.get("height")
    if width is None or not _PX.match(width.strip()):
        raise Unsupported(
            "root-size", f"root width={width!r} (the harness needs a px box)", "contract"
        )
    if height is None or not _PX.match(height.strip()):
        raise Unsupported(
            "root-size", f"root height={height!r} (the harness needs a px box)", "contract"
        )
    for key in _MARGINS:
        if key in root.attrib:
            raise Unsupported(
                "root-margin",
                f"root {key}={root.attrib[key]!r} (body geometry is not compared)",
                "contract",
            )
    return input_element, expectations


def _features(input_element: ET.Element) -> frozenset[str]:
    tags: set[str] = set()
    for element in input_element.iter():
        if element.tag == "input":
            continue
        attrs = element.attrib
        if any(key in attrs for key in _MIN_MAX):
            tags.add("min/max")
        if "flex-basis" in attrs:
            tags.add("flex-basis")
        if "flex-wrap" in attrs and attrs["flex-wrap"] == "wrap":
            tags.add("wrap")
        if "align-items" in attrs or "justify-content" in attrs:
            tags.add("align")
        if "aspect-ratio" in attrs:
            tags.add("aspect-ratio")
        if "display" in attrs and attrs["display"] == "grid":
            tags.add("grid tracks")
    if not tags:
        tags.add("core")
    return frozenset(tags)


def _properties(element: ET.Element) -> list[str]:
    """CSS declarations for one node, in a fixed order."""
    attrs = element.attrib
    style: list[str] = []

    display = attrs.get("display")
    if display is not None and display != "flex":
        style.append(f"display: {display}")
    position = attrs.get("position", "relative")
    if position != "relative":
        style.append(f"position: {position}")

    for key in _SIZES + _MIN_MAX:
        if key in attrs:
            style.append(f"{key}: {attrs[key]}")
    for key in _MARGINS + _PADDINGS:
        if key in attrs:
            style.append(f"{key}: {attrs[key]}")
    for key in ("row-gap", "column-gap"):
        if key in attrs:
            style.append(f"{key}: {attrs[key]}")
    if "aspect-ratio" in attrs:
        style.append(f"aspect-ratio: {attrs['aspect-ratio']}")
    for key in _INSETS:
        if key in attrs:
            style.append(f"{key}: {attrs[key]}")

    direction = attrs.get("flex-direction")
    if direction is not None and direction != "row":
        style.append(f"flex-direction: {direction}")
    wrap = attrs.get("flex-wrap")
    if wrap is not None and wrap != "nowrap":
        style.append(f"flex-wrap: {wrap}")
    align = attrs.get("align-items")
    if align is not None:
        style.append("align-items: " + ("flex-start" if align == "start" else align))
    justify = attrs.get("justify-content")
    if justify is not None:
        mapped = {"start": "flex-start", "end": "flex-end"}.get(justify, justify)
        style.append(f"justify-content: {mapped}")
    for key in ("flex-grow", "flex-shrink", "flex-basis"):
        if key in attrs:
            style.append(f"{key}: {attrs[key]}")
    if "gap" in attrs:
        style.append(f"gap: {attrs['gap']}")
    if "grid-template-columns" in attrs:
        style.append(f"grid-template-columns: {attrs['grid-template-columns']}")
    if "grid-auto-rows" in attrs:
        style.append(f"grid-auto-rows: {attrs['grid-auto-rows']}")
    return style


def _walk(
    element: ET.Element,
    parent: int | None,
    output: list[ET.Element],
    parents: list[int | None],
) -> None:
    index = len(output)
    output.append(element)
    parents.append(parent)
    for child in element:
        _walk(child, index, output, parents)


def _walk_expected(
    element: ET.Element,
    parent: int | None,
    output: list[ExpectedNode],
) -> None:
    index = len(output)
    attrs = element.attrib
    try:
        x = float(attrs["x"])
        y = float(attrs["y"])
        w = float(attrs["width"])
        h = float(attrs["height"])
    except (KeyError, ValueError) as error:
        raise FixtureError(f"expectation node {index} is incomplete: {error}") from error
    output.append(ExpectedNode(index, parent, x, y, w, h))
    for child in element:
        _walk_expected(child, index, output)


def _html(nodes: list[ET.Element], parents: list[int | None]) -> tuple[str, int, int]:
    children: dict[int, list[int]] = {index: [] for index in range(len(nodes))}
    for index, parent in enumerate(parents):
        if parent is not None:
            children[parent].append(index)

    def render(index: int) -> str:
        inner = "".join(render(child) for child in children[index])
        return f'<div id="n{index}">{inner}</div>'

    body = render(0)
    css = [
        "* { box-sizing: border-box; margin: 0; padding: 0; }",
        "div { display: flex; position: relative; }",
        "body { margin: 0; padding: 0; }",
    ]
    for index, element in enumerate(nodes):
        declarations = _properties(element)
        if declarations:
            css.append(f"#n{index} {{ " + "; ".join(declarations) + "; }")

    document = (
        "<!DOCTYPE html>\n<html><head><style>\n"
        + "\n".join(css)
        + "\n</style></head>\n<body>\n"
        + body
        + "\n</body></html>\n"
    )
    root = nodes[0].attrib
    width = int(round(float(root["width"].strip()[:-2])))
    height = int(round(float(root["height"].strip()[:-2])))
    return document, max(width, 1), max(height, 1)


def translate_file(path: Path, group: str, name: str) -> Translation:
    """Returns the page + expectations, or raises Unsupported/FixtureError."""
    try:
        case = ET.parse(path).getroot()
    except ET.ParseError as error:
        raise FixtureError(f"{group}/{name}: {error}") from error
    input_element, expectations = _check_fixture(case)

    elements: list[ET.Element] = []
    parents: list[int | None] = []
    _walk(input_element[0], None, elements, parents)
    expected: list[ExpectedNode] = []
    _walk_expected(expectations[0], None, expected)

    for element in elements:
        _check_node(element)
    if len(elements) != len(expected):
        raise FixtureError(
            f"{group}/{name}: {len(elements)} input nodes vs {len(expected)} expectations"
        )

    html, width, height = _html(elements, parents)
    features = _features(input_element)
    pilot = bool(features & {"min/max", "grid tracks"})
    return Translation(
        group=group,
        name=name,
        width=width,
        height=height,
        html=html,
        nodes=tuple(expected),
        features=features,
        pilot=pilot,
    )


def primary_feature(features: Iterable[str]) -> str:
    tags = set(features)
    for candidate in PRIORITY:
        if candidate in tags:
            return candidate
    return "core"
