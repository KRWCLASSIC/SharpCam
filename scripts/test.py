#!/usr/bin/env python3
"""Unified SharpCam test runner (CMake/CTest across Windows and Linux/WSL)."""
from __future__ import annotations

import sys
import time

from _common import (
    C,
    IS_LINUX,
    IS_WINDOWS,
    ROOT,
    TEMP_DIR,
    fail,
    host_arch,
    host_os,
    msvc_env,
    parse_list,
    run,
    run_wsl,
    wsl_path,
)

VALID_OS = {"windows", "linux", "all"}
VALID_ARCH = {"x64", "x86", "arm64", "all"}
VALID_CONF = {"release", "debug", "all"}

OS_ALIASES = {"win": "windows", "win32": "windows", "lin": "linux"}
ARCH_ALIASES = {"amd64": "x64", "x86_64": "x64", "win32": "x86", "aarch64": "arm64"}
CONF_ALIASES = {"rel": "release", "dbg": "debug", "both": "all"}
HELP_CMD = "python scripts/test.py help"


def print_help() -> None:
    print(f"""
{C.bold}{C.cyan}SharpCam Test CLI{C.reset}

{C.bold}Usage:{C.reset}
  {C.green}python scripts/test.py{C.reset} {C.dim}[os:windows|linux|all] [arch:x64|x86|arm64|all] [conf:release|debug|all]{C.reset}

Builds the native test target if needed and runs CTest with --output-on-failure.
""")


def preset_name(rid: str, conf: str) -> str:
    return f"{rid}-debug" if conf == "Debug" else rid


def main(argv: list[str]) -> None:
    if any(a in ("help", "--help", "-h") for a in argv):
        print_help()
        return

    os_set: set[str] | None = None
    arch_set: set[str] | None = None
    conf_set: set[str] = {"release"}

    for arg in argv:
        if ":" not in arg:
            fail(f'Unknown argument "{arg}". Expected key:value (e.g. conf:debug).', HELP_CMD)
        key, val = arg.split(":", 1)
        key = key.lower()
        if key == "os":
            os_set = parse_list(val, VALID_OS, OS_ALIASES, "os", HELP_CMD)
        elif key in ("arch", "a"):
            arch_set = parse_list(val, VALID_ARCH, ARCH_ALIASES, "arch", HELP_CMD)
        elif key in ("conf", "config", "c"):
            conf_set = parse_list(val, VALID_CONF, CONF_ALIASES, "conf", HELP_CMD)
        else:
            fail(f'Unknown option "{key}:". Allowed keys: os, arch, conf.', HELP_CMD)

    oses = [host_os()] if os_set is None else (["windows", "linux"] if "all" in os_set else [o for o in ("windows", "linux") if o in os_set])
    if "windows" in oses and not IS_WINDOWS:
        fail("Windows tests require a Windows host.", HELP_CMD)
    confs = ["Release", "Debug"] if "all" in conf_set else [("Debug" if c == "debug" else "Release") for c in ("release", "debug") if c in conf_set]

    def arches_for(target_os: str) -> list[str]:
        if arch_set is None:
            return ["x64"] if target_os == "windows" else [host_arch() if IS_LINUX else "x64"]
        if "all" in arch_set:
            return ["x64", "x86"] if target_os == "windows" else ([host_arch()] if IS_LINUX else ["x64"])
        allowed = {"x64", "x86"} if target_os == "windows" else {"x64", "arm64"}
        chosen = [a for a in ("x64", "x86", "arm64") if a in arch_set and a in allowed]
        if not chosen:
            fail(f"No valid architecture for {target_os}.", HELP_CMD)
        return chosen

    started = time.monotonic()

    for conf in confs:
        for target_os in oses:
            for arch in arches_for(target_os):
                rid = f"{'win' if target_os == 'windows' else 'linux'}-{arch}"
                preset = preset_name(rid, conf)
                if target_os == "windows":
                    env = msvc_env(arch)
                    build_dir = TEMP_DIR / "cmake" / preset
                    if not (build_dir / "build.ninja").is_file():
                        run(["cmake", "--preset", preset], f"Configure ({preset})", env=env)
                    run(["cmake", "--build", "--preset", preset, "--target", "sharpcam_tests"], f"Build tests ({preset})", env=env)
                    run(["ctest", "--preset", preset, "--output-on-failure"], f"Run tests ({preset})", env=env)
                elif IS_LINUX:
                    build_dir = TEMP_DIR / "cmake" / preset
                    if not (build_dir / "build.ninja").is_file():
                        run(["cmake", "--preset", preset], f"Configure ({preset})")
                    run(["cmake", "--build", "--preset", preset, "--target", "sharpcam_tests"], f"Build tests ({preset})")
                    run(["ctest", "--preset", preset, "--output-on-failure"], f"Run tests ({preset})")
                else:
                    repo = wsl_path(ROOT)
                    wsl_build = f"$HOME/.cache/sharpcam-cmake/{preset}"
                    script = f"""
set -euo pipefail
cd "{repo}"
mkdir -p "{wsl_build}"
if [ ! -f "{wsl_build}/build.ninja" ]; then
  cmake -S . -B "{wsl_build}" -G Ninja -DCMAKE_BUILD_TYPE={conf}
fi
cmake --build "{wsl_build}" --target sharpcam_tests
ctest --test-dir "{wsl_build}" --output-on-failure
"""
                    run_wsl(script.strip(), f"Build & run tests (linux-x64 {conf} via WSL)")

    elapsed = time.monotonic() - started
    print(f"\n{C.green}{C.bold}All tests passed{C.reset} {C.dim}({elapsed:.1f}s){C.reset}")


if __name__ == "__main__":
    main(sys.argv[1:])
