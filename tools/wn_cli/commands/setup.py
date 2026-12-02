from __future__ import annotations
import argparse
import subprocess
import sys

from wn_cli.core import (
    CliError,
    check_binary,
    get_build_env,
    get_paths,
    log_info,
    log_step,
    log_warn,
)
def _probe_version(binary: str, env: dict[str, str]) -> str:
    try:
        proc = subprocess.run(
            [binary, "--version"],
            capture_output=True,
            text=True,
            env=env,
            timeout=10,
        )
        output = (proc.stdout or proc.stderr).strip()
        return output.splitlines()[0] if output else "available"
    except Exception:
        return "available"


def cmd_doctor(_args: argparse.Namespace) -> int:
    paths = get_paths()
    build_env = get_build_env()
    log_step("checking toolchain")

    required_tools = ["python", "cmake", "ninja", "cargo", "rustc"]
    if sys.platform == "win32":
        required_tools.append("cl")

    has_errors = False
    for tool in required_tools:
        resolved = check_binary(tool, env=build_env)
        if resolved:
            ver = _probe_version(resolved, env=build_env)
            log_info(f"[ok]   {tool:<8} {ver}")
        else:
            log_warn(f"[miss] {tool:<8} not found in PATH")
            has_errors = True

    log_step("checking dependencies & build state")
    checks = [
        ("generated/builtin.wnui", (paths.generated / "builtin.wnui").is_file()),
        ("generated/builtin_blob.h", (paths.generated / "builtin_blob.h").is_file()),
        ("build_release/build.ninja", (paths.runtime_build_release / "build.ninja").is_file()),
        ("build_debug/build.ninja", (paths.runtime_build_debug / "build.ninja").is_file()),
    ]
    for label, ok in checks:
        status = "[ok]  " if ok else "[warn]"
        log_info(f"{status} {label}")

    if has_errors:
        raise CliError("environment check failed")

    log_info("environment ready")
    return 0

def register_subcommands(subparsers: argparse._SubParsersAction) -> None:
    p_setup = subparsers.add_parser("setup", help="Provision dependencies and inspect environment")
    setup_sub = p_setup.add_subparsers(dest="setup_cmd", required=True)

    p_doctor = setup_sub.add_parser("doctor", help="Verify toolchain and dependency readiness")
    p_doctor.set_defaults(func=cmd_doctor)