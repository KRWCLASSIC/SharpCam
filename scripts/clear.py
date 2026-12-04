#!/usr/bin/env python3
"""Deep-wipe all build outputs, CMake/.NET caches (.temp/), stray bin/obj, and WSL caches."""
from __future__ import annotations

import subprocess

from _common import IS_WINDOWS, ROOT, TEMP_DIR, find_dirs_by_name, remove_path
from clean import clean_outputs


def clear_all() -> int:
    removed = clean_outputs()

    for target in (TEMP_DIR, ROOT / "build", ROOT / "release"):
        if remove_path(target):
            removed += 1

    for base in (ROOT / "src", ROOT / "examples", ROOT / "scripts"):
        for stray in find_dirs_by_name(base, {"bin", "obj", "__pycache__"}, skip_names={".git"}):
            if remove_path(stray):
                removed += 1

    if IS_WINDOWS:
        res = subprocess.run(
            ["wsl", "bash", "-lc", 'rm -rf "$HOME/.cache/sharpcam-cmake" "$HOME/.cache/sharpcam-artifacts"'],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if res.returncode == 0:
            print("  cleared WSL ~/.cache/sharpcam-{cmake,artifacts}")
            removed += 1

    return removed


if __name__ == "__main__":
    print("Deep clearing all build outputs and caches...")
    count = clear_all()
    print(f"Clear complete ({count} removed)." if count > 0 else "Already clear.")
