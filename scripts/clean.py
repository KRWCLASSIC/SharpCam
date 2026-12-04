#!/usr/bin/env python3
"""Remove dist/ and bin/ outputs while keeping .temp/cmake and .temp/artifacts/obj warm."""
from __future__ import annotations

from _common import DIST_DIR, ROOT, TEMP_DIR, find_dirs_by_name, remove_path


def clean_outputs() -> int:
    removed = 0
    fixed = [
        DIST_DIR,
        TEMP_DIR / "artifacts" / "bin",
    ]
    for target in fixed:
        if remove_path(target):
            removed += 1

    for base in (ROOT / "src", ROOT / "examples"):
        for stray_bin in find_dirs_by_name(base, {"bin"}):
            if remove_path(stray_bin):
                removed += 1
    return removed


if __name__ == "__main__":
    print("Cleaning build outputs (keeping .temp/cmake and obj/ warm)...")
    count = clean_outputs()
    print(f"Clean complete ({count} removed)." if count > 0 else "Already clean.")
