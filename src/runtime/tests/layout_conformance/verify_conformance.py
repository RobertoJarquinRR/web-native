"""Run the vendored Taffy conformance corpus against the engine.

The suite is infrastructure, not a pass gate for layout: every corpus entry
produces exactly one pass / fail / skip result, the report is always written,
and the process exits 0 when the accounting is complete even if many cases
fail.  It exits non-zero only for a broken harness (missing binary, corrupt
manifest, missing corpus file).

Usage (normally called by tools/wn_cli/suites.py):

    python verify_conformance.py --suite . --out out \
        --frontend <frontend-rust.exe> --runtime <runtime_r2.exe>
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

from translate import FixtureError, Translation, Unsupported, primary_feature, translate_file

TOLERANCE = 0.5
MAX_MISMATCHES = 8
EXAMPLES = 2
NODE_RE = re.compile(r"#(n\d+)(?=[.]|$)")
FEATURE_ORDER = ("min/max", "flex-basis", "wrap", "align", "core")


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_manifest(suite: Path) -> dict:
    path = suite / "manifest.json"
    if not path.is_file():
        raise SystemExit(f"layout conformance: missing corpus manifest {path}")
    try:
        manifest = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        raise SystemExit(f"layout conformance: unreadable manifest {path}: {error}") from error
    files = manifest.get("files")
    if not isinstance(files, list) or not files:
        raise SystemExit("layout conformance: manifest has no files")
    if manifest.get("count") != len(files):
        raise SystemExit(
            f"layout conformance: manifest count {manifest.get('count')} != {len(files)} entries"
        )
    return manifest


def verify_corpus(suite: Path, manifest: dict) -> None:
    for entry in manifest["files"]:
        path = suite / "fixtures" / entry["group"] / entry["name"]
        if not path.is_file():
            raise SystemExit(f"layout conformance: missing fixture {path}")
        actual = sha256(path)
        if actual != entry["sha256"]:
            raise SystemExit(
                f"layout conformance: fixture hash drift for {path}\n"
                f"  expected {entry['sha256']}\n  actual   {actual}"
            )


def _tail(text: str, limit: int = 400) -> str:
    lines = [line for line in text.splitlines() if line.strip()]
    return "\n".join(lines[-6:])[:limit]


def _edges(x: float, y: float, w: float, h: float) -> tuple[float, float, float, float]:
    return (x, y, x + w, y + h)


def _round(values) -> list[float]:
    return [round(float(value), 3) for value in values]


def compare(translation: Translation, report: dict, tolerance: float) -> list[dict]:
    sizes = report.get("sizes") or []
    if not sizes:
        return [{"node": "*", "error": "layout report has no sizes"}]
    nodes = sizes[0].get("nodes") or []
    actual: dict[str, dict] = {}
    for node in nodes:
        leaf = str(node.get("name", "")).rsplit("/", 1)[-1]
        match = NODE_RE.search(leaf)
        if match is not None:
            actual[match.group(1)] = node

    mismatches: list[dict] = []
    if len(actual) != len(translation.nodes):
        mismatches.append(
            {
                "node": "*",
                "error": f"{len(actual)} reported nodes, {len(translation.nodes)} expected",
            }
        )

    for expected in translation.nodes:
        node = actual.get(expected.id)
        if node is None:
            mismatches.append(
                {
                    "node": expected.id,
                    "error": "missing from the layout report",
                    "expected": _round((expected.x, expected.y, expected.w, expected.h)),
                }
            )
            if len(mismatches) >= MAX_MISMATCHES:
                break
            continue
        if expected.parent is None:
            origin_x = origin_y = 0.0
        else:
            parent = actual.get(f"n{expected.parent}")
            if parent is None:
                mismatches.append(
                    {
                        "node": expected.id,
                        "error": f"parent n{expected.parent} is missing",
                    }
                )
                if len(mismatches) >= MAX_MISMATCHES:
                    break
                continue
            origin_x = float(parent["x"])
            origin_y = float(parent["y"])

        actual_box = (
            float(node["x"]) - origin_x,
            float(node["y"]) - origin_y,
            float(node["w"]),
            float(node["h"]),
        )
        expected_edges = _edges(expected.x, expected.y, expected.w, expected.h)
        actual_edges = _edges(*actual_box)
        deltas = [actual_edges[i] - expected_edges[i] for i in range(4)]
        if any(abs(delta) > tolerance + 1e-9 for delta in deltas):
            mismatches.append(
                {
                    "node": expected.id,
                    "expected": _round((expected.x, expected.y, expected.w, expected.h)),
                    "actual": _round(actual_box),
                    "edge_delta": _round(deltas),
                }
            )
            if len(mismatches) >= MAX_MISMATCHES:
                break
    return mismatches


def run_case(
    entry: dict,
    suite: Path,
    out: Path,
    frontend: Path,
    runtime: Path,
    tolerance: float,
) -> dict:
    group = str(entry["group"])
    name = str(entry["name"])
    base = {"group": group, "name": name}
    fixture = suite / "fixtures" / group / name
    try:
        translation = translate_file(fixture, group, name)
    except Unsupported as error:
        return {
            **base,
            "status": "skipped",
            "reason": error.code,
            "detail": error.detail,
            "feature": error.feature,
        }
    except FixtureError as error:
        return {**base, "status": "failed", "feature": "fixture", "error": str(error)}

    case_dir = out / "cases" / group / name[:-4]
    case_dir.mkdir(parents=True, exist_ok=True)
    html = case_dir / "index.html"
    html.write_text(translation.html, encoding="utf-8", newline="\n")
    blob = case_dir / "app.wnui"
    report_path = case_dir / "report.json"

    command = [
        str(frontend),
        "--html",
        str(html),
        "--width",
        str(translation.width),
        "--height",
        str(translation.height),
        "--emit-blob",
        str(blob),
        "--strict-subset",
    ]
    if translation.pilot:
        command.append("--pilot")
    compiled = subprocess.run(command, cwd=case_dir, capture_output=True, text=True)
    if compiled.returncode != 0:
        return {
            **base,
            "status": "failed",
            "feature": "compile",
            "error": _tail(compiled.stdout + compiled.stderr),
        }
    if not blob.is_file():
        return {**base, "status": "failed", "feature": "compile", "error": "no blob emitted"}

    ran = subprocess.run(
        [
            str(runtime),
            "--document",
            str(blob),
            "--report",
            str(report_path),
            "--sizes",
            f"{translation.width}x{translation.height}",
        ],
        cwd=case_dir,
        capture_output=True,
        text=True,
    )
    if ran.returncode != 0 or not report_path.is_file():
        return {
            **base,
            "status": "failed",
            "feature": "harness",
            "error": _tail(ran.stdout + ran.stderr),
        }
    try:
        report = json.loads(report_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        return {**base, "status": "failed", "feature": "harness", "error": str(error)}

    mismatches = compare(translation, report, tolerance)
    result = {
        **base,
        "status": "passed" if not mismatches else "failed",
        "feature": primary_feature(translation.features),
        "features": sorted(translation.features),
        "nodes": len(translation.nodes),
    }
    if mismatches:
        result["mismatches"] = mismatches
    return result


def _render_box(values: list[float]) -> str:
    return "(" + ", ".join(f"{value:g}" for value in values) + ")"


def write_report(
    path: Path,
    manifest: dict,
    results: list[dict],
    counts: dict,
    tolerance: float,
) -> None:
    groups = sorted({result["group"] for result in results})
    lines: list[str] = []
    lines.append("# Layout conformance report")
    lines.append("")
    lines.append(
        "Reference corpus: Taffy `"
        + str(manifest.get("commit", "unknown"))
        + "` (MIT, `tests/xml`, browser-generated expectations from `test_fixtures`)."
    )
    lines.append("")
    lines.append(
        "- corpus: `" + str(manifest.get("repository", "https://github.com/DioxusLabs/taffy")) + "`"
    )
    lines.append(f"- selection: {manifest.get('selection', 'all vendored cases')}")
    lines.append(f"- license: `{manifest.get('license_file', 'LICENSE')}` (MIT)")
    lines.append(f"- tolerance: {tolerance:g} px per edge (left, top, right, bottom)")
    lines.append("- comparison frame: every node is compared relative to its parent, matching")
    lines.append("  the browser capture (`getBoundingClientRect` minus the containing block).")
    lines.append("")
    lines.append(
        f"layout conformance: {counts['passed']}/{counts['run']} passed, "
        f"{counts['skipped']} skipped, {counts['failed']} failed"
    )
    lines.append("")
    lines.append("## Summary")
    lines.append("")
    lines.append("| group | total | passed | failed | skipped |")
    lines.append("|---|---:|---:|---:|---:|")
    for group in groups:
        group_results = [result for result in results if result["group"] == group]
        passed = sum(1 for result in group_results if result["status"] == "passed")
        failed = sum(1 for result in group_results if result["status"] == "failed")
        skipped = sum(1 for result in group_results if result["status"] == "skipped")
        lines.append(
            f"| {group} | {len(group_results)} | {passed} | {failed} | {skipped} |"
        )
    lines.append("")
    root_size = sum(1 for result in results if result.get("reason") == "root-size")
    viewport = sum(1 for result in results if result.get("reason") == "viewport")
    lines.append("## Harness limits")
    lines.append("")
    lines.append(
        "The engine lays out a fixed viewport and always emits the body as the root, so a"
    )
    lines.append(
        "fixture is runnable only when its root declares a px width and height and its viewport"
    )
    lines.append(
        f"is max-content. This wave therefore skipped {root_size} root-size cases and {viewport}"
    )
    lines.append("viewport cases; they are not scored, and they are listed by reason below.")
    lines.append("")
    lines.append("## Skips by reason")
    lines.append("")
    lines.append("| reason | cases | example detail |")
    lines.append("|---|---:|---|")
    skip_reasons: dict[str, list[dict]] = {}
    for result in results:
        if result["status"] == "skipped":
            skip_reasons.setdefault(result["reason"], []).append(result)
    for reason in sorted(skip_reasons, key=lambda key: (-len(skip_reasons[key]), key)):
        entries = skip_reasons[reason]
        detail = entries[0].get("detail", "").replace("|", "\\|")
        lines.append(f"| `{reason}` | {len(entries)} | {detail[:120]} |")
    lines.append("")
    lines.append("## Failures by property")
    lines.append("")
    lines.append(
        "Each failed case is counted once under its primary property "
        "(`min/max` > `flex-basis` > `wrap` > `align` > `core`)."
    )
    lines.append("")
    lines.append("| property | failed | cases touching the property |")
    lines.append("|---|---:|---:|")
    failures = [result for result in results if result["status"] == "failed"]
    for feature in FEATURE_ORDER + ("compile", "harness", "fixture"):
        group_failures = [result for result in failures if result.get("feature") == feature]
        if feature in ("compile", "harness", "fixture") and not group_failures:
            continue
        touching = sum(
            1
            for result in results
            if result["status"] != "skipped" and feature in result.get("features", [])
        )
        lines.append(f"| {feature} | {len(group_failures)} | {touching} |")
    lines.append("")

    for feature in FEATURE_ORDER + ("compile", "harness", "fixture"):
        group_failures = [result for result in failures if result.get("feature") == feature]
        if not group_failures:
            continue
        lines.append(f"### {feature} ({len(group_failures)} failed)")
        lines.append("")
        for result in group_failures[:EXAMPLES]:
            lines.append(f"- `{result['group']}/{result['name']}`")
            for mismatch in result.get("mismatches", [])[:2]:
                if "error" in mismatch:
                    lines.append(f"  - node `{mismatch['node']}`: {mismatch['error']}")
                    continue
                lines.append(
                    "  - node `" + mismatch["node"] + "`: expected "
                    + _render_box(mismatch["expected"])
                    + " actual "
                    + _render_box(mismatch["actual"])
                    + " edge delta "
                    + _render_box(mismatch["edge_delta"])
                )
            if "error" in result:
                lines.append(f"  - {result['error'].splitlines()[0]}")
        if len(group_failures) > EXAMPLES:
            lines.append(f"- ... and {len(group_failures) - EXAMPLES} more in `results.json`")
        lines.append("")

    grid_codes = {
        "grid-tracks",
        "grid-template-rows",
        "grid-auto-columns",
        "grid-auto-rows",
        "grid-auto-flow",
        "grid-placement",
    }
    grid_skips = sum(1 for result in results if result.get("reason") in grid_codes)
    aspect_cases = [
        result for result in results if "aspect-ratio" in result.get("features", [])
    ]
    aspect_skips = sum(1 for result in results if result.get("reason") == "aspect-ratio")
    aspect_run = sum(1 for result in aspect_cases if result["status"] != "skipped")
    aspect_passed = sum(1 for result in aspect_cases if result["status"] == "passed")
    lines.append("### grid tracks")
    lines.append("")
    lines.append(
        f"0 run, {grid_skips} skipped. The engine v2 grid only accepts "
        + chr(96)
        + "grid-template-columns: repeat(auto-fill, <px>)"
        + chr(96)
        + " with"
    )
    lines.append(
        "optional px auto-rows: no explicit tracks, fr/minmax/auto, spans or placement."
    )
    lines.append("No vendored Taffy grid fixture uses that form, so grid geometry is unmeasured.")
    lines.append("")
    lines.append("### aspect-ratio")
    lines.append("")
    if aspect_skips:
        lines.append(
            f"{aspect_run} run ({aspect_passed} passed), {aspect_skips} skipped. The"
        )
        lines.append(
            "translator expresses the field, but some fixtures use a form outside the"
        )
        lines.append("v10 grammar and are listed by reason above.")
    else:
        lines.append(
            f"{aspect_run} run, {aspect_passed} passed, 0 skipped. Blob v10 carries"
        )
        lines.append(
            "aspect-ratio and layout resolves the auto axis in block, flex and absolute"
        )
        lines.append("positioning (min/max and box-sizing included).")
    lines.append("")
    lines.append("## Artifacts")
    lines.append("")
    lines.append("- `results.json`: every corpus entry, skip reason and per-node mismatch")
    lines.append("- `summary.txt`: the stable one-line summary")
    lines.append("- `cases/<group>/<case>/index.html`: the translated document")
    lines.append("- `cases/<group>/<case>/report.json`: the raw runtime layout report")
    lines.append("")
    lines.append("## Failed cases")
    lines.append("")
    for result in failures:
        lines.append(
            f"- `{result['group']}/{result['name']}` "
            f"({result.get('feature', 'core')})"
        )
    lines.append("")
    lines.append("Full per-node expectations, actual rects and up to ")
    lines.append(f"{MAX_MISMATCHES} mismatches per case are in `results.json`.")
    lines.append("")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--frontend", required=True, type=Path)
    parser.add_argument("--runtime", required=True, type=Path)
    parser.add_argument("--tolerance", type=float, default=TOLERANCE)
    args = parser.parse_args(argv)

    suite = args.suite.resolve()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    for binary in (args.frontend, args.runtime):
        if not binary.is_file():
            raise SystemExit(f"layout conformance: missing binary {binary}")

    manifest = load_manifest(suite)
    verify_corpus(suite, manifest)

    results: list[dict] = []
    entries = sorted(manifest["files"], key=lambda entry: (entry["group"], entry["name"]))
    for index, entry in enumerate(entries, 1):
        result = run_case(entry, suite, out, args.frontend, args.runtime, args.tolerance)
        results.append(result)
        if index % 100 == 0 or index == len(entries):
            print(f"layout conformance: {index}/{len(entries)} cases", flush=True)

    passed = sum(1 for result in results if result["status"] == "passed")
    failed = sum(1 for result in results if result["status"] == "failed")
    skipped = sum(1 for result in results if result["status"] == "skipped")
    run = passed + failed
    if len(results) != manifest.get("count"):
        raise SystemExit(
            f"layout conformance: {len(results)} results for {manifest.get('count')} corpus entries"
        )
    if passed + failed + skipped != len(results):
        raise SystemExit("layout conformance: result accounting is inconsistent")

    counts = {"total": len(results), "run": run, "passed": passed, "failed": failed, "skipped": skipped}
    payload = {
        "corpus": {
            "repository": manifest.get("repository"),
            "commit": manifest.get("commit"),
            "license": manifest.get("license"),
            "selection": manifest.get("selection"),
        },
        "tolerance": args.tolerance,
        "counts": counts,
        "results": results,
    }
    (out / "results.json").write_text(
        json.dumps(payload, indent=2, sort_keys=False) + "\n", encoding="utf-8", newline="\n"
    )
    write_report(out / "report.md", manifest, results, counts, args.tolerance)
    summary = (
        f"layout conformance: {passed}/{run} passed, {skipped} skipped, {failed} failed"
    )
    (out / "summary.txt").write_text(summary + "\n", encoding="utf-8", newline="\n")
    print(summary, flush=True)
    print(f"layout conformance: report {out / 'report.md'}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
