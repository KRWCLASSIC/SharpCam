"""Shared helpers for SharpCam build/test/clean/clear CLI scripts."""
from __future__ import annotations

import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TEMP_DIR = ROOT / ".temp"
DIST_DIR = ROOT / "dist"
NATIVE_INCLUDE = ROOT / "src" / "Native" / "include" / "sharpcam" / "sharpcam.h"
DOTNET_PROJ = ROOT / "src" / "DotNet" / "SharpCam.csproj"
DOTNET_EXAMPLE_PROJ = ROOT / "examples" / "DotNetColorBar" / "DotNetColorBar.csproj"

IS_WINDOWS = sys.platform == "win32"
IS_LINUX = sys.platform.startswith("linux")


def _enable_ansi() -> None:
    if IS_WINDOWS:
        os.system("")


_enable_ansi()


class C:
    reset = "\033[0m"
    bold = "\033[1m"
    dim = "\033[2m"
    cyan = "\033[36m"
    green = "\033[32m"
    yellow = "\033[33m"
    red = "\033[31m"


def fail(msg: str, help_cmd: str = "python scripts/build.py help") -> None:
    print(f"{C.red}error:{C.reset} {msg}\nRun {C.cyan}{help_cmd}{C.reset} for usage.", file=sys.stderr)
    sys.exit(1)


def parse_list(raw_value: str, valid_set: set[str], aliases: dict[str, str], key_name: str, help_cmd: str = "python scripts/build.py help") -> set[str]:
    parts = [aliases.get(p, p) for p in (s.strip().lower() for s in raw_value.split(",")) if p]
    if not parts:
        fail(f'Missing value for "{key_name}:".', help_cmd)
    for p in parts:
        if p not in valid_set:
            fail(f'Invalid value "{p}" for "{key_name}:". Allowed: {", ".join(sorted(valid_set))}', help_cmd)
    return set(parts)


def host_os() -> str:
    if IS_WINDOWS:
        return "windows"
    if IS_LINUX:
        return "linux"
    fail(f"Unsupported host OS: {sys.platform}")
    return ""


def host_arch() -> str:
    m = platform.machine().lower()
    if m in ("amd64", "x86_64"):
        return "x64"
    if m in ("arm64", "aarch64"):
        return "arm64"
    if m in ("x86", "i386", "i686"):
        return "x86"
    return "x64"


def run(cmd: list[str], label: str, *, cwd: Path = ROOT, env: dict[str, str] | None = None) -> None:
    print(f"\n{C.bold}{C.cyan}==> {label}{C.reset}", flush=True)
    try:
        res = subprocess.run(cmd, cwd=str(cwd), env=env)
    except FileNotFoundError as exc:
        fail(f"Failed to launch {cmd[0]}: {exc}")
        return
    if res.returncode != 0:
        sys.exit(res.returncode)


_VCVARS_CACHE: dict[str, dict[str, str]] = {}


def msvc_env(arch: str) -> dict[str, str]:
    """Return an environment dict initialized with Visual Studio vcvars for 'x64' or 'x86'."""
    if arch in _VCVARS_CACHE:
        return _VCVARS_CACHE[arch]
    if not IS_WINDOWS:
        return os.environ.copy()

    # If cl.exe is already on PATH for the matching arch, check vswhere anyway to guarantee clean arch switching.
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.is_file():
        fail(f"vswhere.exe not found at {vswhere}. Install Visual Studio C++ build tools.")

    res = subprocess.run(
        [
            str(vswhere),
            "-latest",
            "-products",
            "*",
            "-requires",
            "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property",
            "installationPath",
        ],
        capture_output=True,
        text=True,
    )
    vs_path = res.stdout.strip().splitlines()[0] if res.stdout.strip() else ""
    if not vs_path:
        fail("Visual Studio C++ build tools (Microsoft.VisualStudio.Component.VC.Tools.x86.x64) not found.")

    vcvars = Path(vs_path) / "VC" / "Auxiliary" / "Build" / ("vcvars64.bat" if arch == "x64" else "vcvars32.bat")
    if not vcvars.is_file():
        fail(f"{vcvars} not found.")

    dump = subprocess.run(
        f'call "{vcvars}" >nul && set',
        shell=True,
        capture_output=True,
        text=True,
    )
    if dump.returncode != 0:
        fail(f"Failed to initialize {vcvars.name} (exit {dump.returncode}): {dump.stderr.strip()}")

    env: dict[str, str] = {}
    for line in dump.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            env[k] = v
    _VCVARS_CACHE[arch] = env
    return env


def wsl_path(p: Path) -> str:
    resolved = p.resolve()
    drive = resolved.drive.rstrip(":").lower()
    rel = resolved.as_posix().split(":", 1)[1]
    return f"/mnt/{drive}{rel}"


def run_wsl(bash_script: str, label: str) -> None:
    run(["wsl", "bash", "-lc", bash_script], label)


def copy_file(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def remove_path(path: Path) -> bool:
    if not path.exists():
        return False
    if path.is_dir():
        shutil.rmtree(path)
    else:
        path.unlink()
    try:
        rel = path.relative_to(ROOT)
    except ValueError:
        rel = path
    print(f"  removed {rel}")
    return True


def find_dirs_by_name(base_dir: Path, target_names: set[str], skip_names: set[str] | None = None) -> list[Path]:
    if not base_dir.exists():
        return []
    skip = skip_names if skip_names is not None else {".git", ".temp", "dist"}
    results: list[Path] = []
    stack = [base_dir]
    while stack:
        cur = stack.pop()
        try:
            entries = list(cur.iterdir())
        except OSError:
            continue
        for entry in entries:
            if not entry.is_dir():
                continue
            if entry.name in target_names:
                results.append(entry)
            elif entry.name not in skip:
                stack.append(entry)
    return results
