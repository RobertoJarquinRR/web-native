from __future__ import annotations
import argparse
import os

from wn_cli import objcache, suites, testout
from wn_cli.commands import frontend, runtime
from wn_cli.core import CliError, log_info, log_step


def _refuse_sanitized_lane(mode: str) -> None:
    """The full gate and the perf budgets run uninstrumented.

    Sanitizers make the binary 2-3x slower, so a perf verdict taken with them
    measures the sanitizer and not the code. The instrumented lane runs one
    suite at a time on purpose; point the caller there instead.
    """
    if os.environ.get("WN_SANITIZE", "").strip():
        raise CliError(
            f"WN_SANITIZE is set; {mode} runs uninstrumented.\n"
            "  instrumented: python tools/cli.py test suite blob"
        )


def cmd_all(args: argparse.Namespace) -> int:
    _refuse_sanitized_lane("test all")
    testout.configure(getattr(args, "out_dir", None))
    try:
        return _run_all_suites(args)
    finally:
        log_info(objcache.summary())
        log_info(f"test artifacts: {testout.root()}")


def _run_all_suites(args: argparse.Namespace) -> int:
    log_step("suite 1/12: frontend-rust tests")
    frontend.cmd_test(argparse.Namespace())

    log_step("suite 2/12: runtime ABI and verification")
    runtime.cmd_verify(
        argparse.Namespace(
            config=args.config,
            pilot=False,
            skip_abi=False,
            skip_visual=args.skip_visual,
        )
    )

    log_step("suite 3/12: css core v1")
    suites.run_suite("css")

    log_step("suite 4/12: e1 fidelity")
    suites.run_suite("fidelity")

    log_step("suite 5/12: dynamic UI")
    suites.run_suite("dynamic")

    log_step("suite 6/12: text input")
    suites.run_suite("input")

    log_step("suite 7/12: offscreen vtable")
    suites.run_suite("offscreen")

    log_step("suite 8/12: runtime text")
    suites.run_suite("text")

    log_step("suite 9/12: blob v8")
    suites.run_suite("blob")

    log_step("suite 10/12: media v1 phase A")
    suites.run_suite("media")

    log_step("suite 11/12: wnui-dump")
    suites.run_suite("dump")

    log_step("suite 12/12: layout conformance")
    suites.run_suite("layout_conformance")

    log_info("all test suites passed")
    return 0


def cmd_suite(args: argparse.Namespace) -> int:
    testout.configure(getattr(args, "out_dir", None))
    try:
        return suites.run_suite(args.name)
    finally:
        log_info(objcache.summary())
        log_info(f"test artifacts: {testout.root()}")



def cmd_perf(args: argparse.Namespace) -> int:
    _refuse_sanitized_lane("test perf")
    testout.configure(getattr(args, "out_dir", None))
    try:
        return suites.run_perf()
    finally:
        log_info(objcache.summary())
        log_info(f"test artifacts: {testout.root()}")



def cmd_unit(args: argparse.Namespace) -> int:
    log_step("unit suite 1/2: frontend-rust tests")
    frontend.cmd_test(argparse.Namespace())

    log_step("unit suite 2/2: runtime ABI & CTest")
    runtime.cmd_verify(
        argparse.Namespace(
            config=args.config,
            pilot=False,
            skip_abi=False,
            skip_visual=True,
        )
    )
    log_info("unit test suites passed")
    return 0


def cmd_abi(args: argparse.Namespace) -> int:
    return runtime.cmd_verify(
        argparse.Namespace(
            config=args.config,
            pilot=False,
            skip_abi=False,
            skip_visual=True,
        )
    )


def register_subcommands(subparsers: argparse._SubParsersAction) -> None:
    p_test = subparsers.add_parser("test", help="Run unified repository test suites")
    test_sub = p_test.add_subparsers(dest="test_cmd", required=True)

    p_all = test_sub.add_parser(
        "all",
        help="Run every correctness suite; wall-clock budgets are reported, not gated")
    p_all.add_argument("--config", choices=["Release", "Debug"], default="Release")
    p_all.add_argument("--skip-visual", action="store_true", help="Skip visual pixel verification")
    p_all.add_argument("--out-dir", default=None,
                       help="Base directory for test artifacts (default: WN_TEST_OUT "
                            "or %%TEMP%%/wn-tests; a unique run-<pid>-<n> directory "
                            "is created inside it and printed at the end)")
    p_all.set_defaults(func=cmd_all)

    p_perf = test_sub.add_parser(
        "perf",
        help="Run wall-clock budgets (sustained fps, upload, UI frame); may fail on a loaded machine")
    p_perf.add_argument("--out-dir", default=None,
                        help="Base directory for test artifacts (default: WN_TEST_OUT "
                             "or %%TEMP%%/wn-tests; a unique run-<pid>-<n> directory "
                             "is created inside it and printed at the end)")
    p_perf.set_defaults(func=cmd_perf)

    p_unit = test_sub.add_parser("unit", help="Run fast headless tests (cargo test + ctest)")
    p_unit.add_argument("--config", choices=["Release", "Debug"], default="Release")
    p_unit.set_defaults(func=cmd_unit)

    p_abi = test_sub.add_parser("abi", help="Run C ABI header and CTest checks only")
    p_abi.add_argument("--config", choices=["Release", "Debug"], default="Release")
    p_abi.set_defaults(func=cmd_abi)

    p_suite = test_sub.add_parser("suite", help="Run one runtime fixture suite")
    p_suite.add_argument("name", choices=sorted(suites.SUITES))
    p_suite.add_argument("--out-dir", default=None,
                         help="Base directory for test artifacts (default: WN_TEST_OUT "
                              "or %%TEMP%%/wn-tests; a unique run-<pid>-<n> directory "
                              "is created inside it and printed at the end)")
    p_suite.set_defaults(func=cmd_suite)
