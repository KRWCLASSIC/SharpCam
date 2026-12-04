#!/usr/bin/env python3
"""Unified SharpCam build CLI (Webmera-style key:value selectors)."""
from __future__ import annotations

import shutil
import sys
import time
from pathlib import Path

from _common import (
    C,
    DIST_DIR,
    DOTNET_EXAMPLE_PROJ,
    DOTNET_PROJ,
    IS_LINUX,
    IS_WINDOWS,
    NATIVE_INCLUDE,
    ROOT,
    TEMP_DIR,
    copy_file,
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
VALID_TARGET = {"all", "native", "dotnet", "pack", "examples"}
VALID_CONF = {"release", "debug", "all"}

OS_ALIASES = {"win": "windows", "win32": "windows", "lin": "linux"}
ARCH_ALIASES = {"amd64": "x64", "x86_64": "x64", "win32": "x86", "aarch64": "arm64"}
TARGET_ALIASES = {"cpp": "native", "c": "native", "cs": "dotnet", "csharp": "dotnet", "nuget": "pack", "nupkg": "pack", "ex": "examples"}
CONF_ALIASES = {"rel": "release", "dbg": "debug", "both": "all"}


def print_help() -> None:
    print(f"""
{C.bold}{C.cyan}SharpCam Build CLI{C.reset}

{C.bold}Scripts:{C.reset}
  {C.green}python scripts/build.py{C.reset}  Unified builder (native C++, .NET package, NuGet, NativeAOT examples)
  {C.green}python scripts/test.py {C.reset}  Build & run C++ unit/integration tests via CTest
  {C.green}python scripts/clean.py{C.reset}  Remove dist/ and bin/ while keeping .temp/cmake and obj/ warm
  {C.green}python scripts/clear.py{C.reset}  Deep-wipe dist/, .temp/, stray bin/obj, and WSL caches

{C.bold}Build Usage:{C.reset}
  {C.green}python scripts/build.py{C.reset} {C.dim}[os:<val>] [arch:<val>] [target:<val>] [conf:<val>] [version:<x.y.z>]{C.reset}

{C.bold}Selectors {C.dim}(comma-separated lists supported){C.reset}{C.bold}:{C.reset}
  {C.cyan}os:{C.reset}       windows {C.dim}(win){C.reset} | linux {C.dim}(lin){C.reset} | all          {C.dim}(default: current OS){C.reset}
  {C.cyan}arch:{C.reset}     x64 | x86 | arm64 | all                    {C.dim}(default: host arch; x64 on Windows){C.reset}
  {C.cyan}target:{C.reset}   all | native {C.dim}(cpp){C.reset} | dotnet {C.dim}(cs){C.reset} | pack {C.dim}(nuget){C.reset} | examples {C.dim}(ex){C.reset}  {C.dim}(default: all){C.reset}
  {C.cyan}conf:{C.reset}     release {C.dim}(rel){C.reset} | debug {C.dim}(dbg){C.reset} | all {C.dim}(both){C.reset}   {C.dim}(default: release){C.reset}
  {C.cyan}version:{C.reset}  SemVer string passed to dotnet build/pack  {C.dim}(default: csproj 1.0.0){C.reset}

{C.bold}Outputs:{C.reset}
  {C.dim}.temp/cmake/<preset>/{C.reset}         CMake/Ninja build intermediates
  {C.dim}.temp/native/<conf>/<rid>/{C.reset}    Staged native binaries for .NET embedding
  {C.dim}.temp/artifacts/{C.reset}              Centralized .NET obj/ and bin/
  {C.dim}dist/<conf>/native/<rid>/{C.reset}     sharpcam.dll/.lib/.pdb or libsharpcam.so + sharpcam.h
  {C.dim}dist/<conf>/dotnet/{C.reset}           SharpCam.dll + SharpCam.xml
  {C.dim}dist/<conf>/nuget/{C.reset}            SharpCam.<version>.nupkg
  {C.dim}dist/<conf>/examples/<rid>/{C.reset}   cpp-colorbar + NativeAOT dotnet-colorbar

{C.bold}Examples:{C.reset}
  {C.dim}python scripts/build.py{C.reset}                                        Host OS/arch Release (all targets)
  {C.dim}python scripts/build.py target:native conf:debug{C.reset}               Native C++ Debug only
  {C.dim}python scripts/build.py arch:x64,x86 target:native,dotnet,pack{C.reset} Win x64+x86 native + multi-RID NuGet
  {C.dim}python scripts/build.py os:linux target:native{C.reset}                 Linux x64 native (via WSL on Windows)
  {C.dim}python scripts/build.py os:all target:native,dotnet,pack{C.reset}       Win + Linux native staged into one SharpCam.dll/.nupkg
""")


def preset_name(rid: str, conf: str) -> str:
    return f"{rid}-debug" if conf == "Debug" else rid


def build_native_windows(arch: str, conf: str) -> None:
    rid = f"win-{arch}"
    tier = conf.lower()
    preset = preset_name(rid, conf)
    env = msvc_env(arch)
    build_dir = TEMP_DIR / "cmake" / preset

    if not (build_dir / "build.ninja").is_file():
        run(["cmake", "--preset", preset], f"Configure native ({preset})", env=env)
    run(["cmake", "--build", "--preset", preset], f"Build native ({preset})", env=env)
    run(["cmake", "--build", "--preset", preset, "--target", "stage"], f"Stage native ({preset}) -> .temp/native/{tier}/{rid}", env=env)

    base = "sharpcam_x86" if arch == "x86" else "sharpcam"
    out_dir = DIST_DIR / tier / "native" / rid
    copy_file(build_dir / "bin" / f"{base}.dll", out_dir / f"{base}.dll")
    lib_src = build_dir / "lib" / f"{base}.lib"
    if lib_src.is_file():
        copy_file(lib_src, out_dir / f"{base}.lib")
    pdb_src = build_dir / "bin" / f"{base}.pdb"
    if pdb_src.is_file():
        copy_file(pdb_src, out_dir / "symbols" / f"{base}.pdb")
    copy_file(NATIVE_INCLUDE, out_dir / "include" / "sharpcam" / "sharpcam.h")


def build_native_linux_host(arch: str, conf: str) -> None:
    rid = f"linux-{arch}"
    tier = conf.lower()
    preset = preset_name(rid, conf)
    build_dir = TEMP_DIR / "cmake" / preset

    if not (build_dir / "build.ninja").is_file():
        run(["cmake", "--preset", preset], f"Configure native ({preset})")
    run(["cmake", "--build", "--preset", preset], f"Build native ({preset})")
    run(["cmake", "--build", "--preset", preset, "--target", "stage"], f"Stage native ({preset}) -> .temp/native/{tier}/{rid}")

    out_dir = DIST_DIR / tier / "native" / rid
    so_src = build_dir / "bin" / "libsharpcam.so"
    copy_file(so_src.resolve(), out_dir / "libsharpcam.so")
    copy_file(NATIVE_INCLUDE, out_dir / "include" / "sharpcam" / "sharpcam.h")


def build_native_linux_wsl(arch: str, conf: str) -> None:
    if arch != "x64":
        fail(f"WSL cross-build only supports linux-x64 (requested linux-{arch}).")
    rid = "linux-x64"
    tier = conf.lower()
    preset = preset_name(rid, conf)
    repo = wsl_path(ROOT)
    wsl_build = f"$HOME/.cache/sharpcam-cmake/{preset}"
    stage_dir = f"{repo}/.temp/native/{tier}"
    dist_native = f"{repo}/dist/{tier}/native/{rid}"
    dist_ex = f"{repo}/dist/{tier}/examples/{rid}"

    script = f"""
set -euo pipefail
cd "{repo}"
mkdir -p "{wsl_build}" "{stage_dir}/{rid}" "{dist_native}/include/sharpcam" "{dist_ex}"
if [ ! -f "{wsl_build}/build.ninja" ]; then
  cmake -S . -B "{wsl_build}" -G Ninja -DCMAKE_BUILD_TYPE={conf} -DSHARPCAM_STAGE_DIR="{stage_dir}"
fi
cmake --build "{wsl_build}"
cmake --build "{wsl_build}" --target stage
cp -L "{wsl_build}/bin/libsharpcam.so" "{dist_native}/libsharpcam.so"
cp "src/Native/include/sharpcam/sharpcam.h" "{dist_native}/include/sharpcam/sharpcam.h"
"""
    run_wsl(script.strip(), f"Build & stage native (linux-x64 {conf} via WSL)")


def build_dotnet_and_pack(conf: str, do_dotnet: bool, do_pack: bool, version: str | None) -> None:
    tier = conf.lower()
    extra = [f"-p:Version={version}"] if version else []

    if do_dotnet:
        run(["dotnet", "build", str(DOTNET_PROJ), "-c", conf, *extra], f"Build SharpCam.csproj ({conf})")
        art_bin = TEMP_DIR / "artifacts" / "bin" / "SharpCam" / tier
        out_dir = DIST_DIR / tier / "dotnet"
        copy_file(art_bin / "SharpCam.dll", out_dir / "SharpCam.dll")
        xml_src = art_bin / "SharpCam.xml"
        if xml_src.is_file():
            copy_file(xml_src, out_dir / "SharpCam.xml")

    if do_pack:
        nuget_out = DIST_DIR / tier / "nuget"
        nuget_out.mkdir(parents=True, exist_ok=True)
        pack_args = ["dotnet", "pack", str(DOTNET_PROJ), "-c", conf, "-o", str(nuget_out), *extra]
        if do_dotnet:
            pack_args.append("--no-build")
        run(pack_args, f"Pack SharpCam NuGet ({conf}) -> dist/{tier}/nuget")


def build_examples_windows(arch: str, conf: str) -> None:
    rid = f"win-{arch}"
    tier = conf.lower()
    preset = preset_name(rid, conf)
    cmake_bin = TEMP_DIR / "cmake" / preset / "bin"
    out_dir = DIST_DIR / tier / "examples" / rid
    base = "sharpcam_x86" if arch == "x86" else "sharpcam"

    cpp_exe = cmake_bin / "cpp-colorbar.exe"
    if cpp_exe.is_file():
        copy_file(cpp_exe, out_dir / "cpp-colorbar.exe")
        copy_file(cmake_bin / f"{base}.dll", out_dir / f"{base}.dll")

    # NativeAOT publish only works for x64 on Windows x64 hosts without cross-arch ILCompiler.
    if arch == "x64":
        env = msvc_env("x64")
        run(
            [
                "dotnet",
                "publish",
                str(DOTNET_EXAMPLE_PROJ),
                "-c",
                conf,
                "-r",
                rid,
                f"-p:SharpCamRids={rid}",
                "-p:AllowedReferenceRelatedFileExtensions=none",
                "-o",
                str(out_dir),
            ],
            f"Publish DotNetColorBar ({rid} {conf} NativeAOT) -> dist/{tier}/examples/{rid}",
            env=env,
        )
    else:
        print(f"\n{C.yellow}note:{C.reset} Skipping NativeAOT DotNetColorBar publish for {rid} (cpp-colorbar.exe copied).")


def build_examples_linux_host(arch: str, conf: str) -> None:
    rid = f"linux-{arch}"
    tier = conf.lower()
    preset = preset_name(rid, conf)
    cmake_bin = TEMP_DIR / "cmake" / preset / "bin"
    out_dir = DIST_DIR / tier / "examples" / rid

    cpp_exe = cmake_bin / "cpp-colorbar"
    if cpp_exe.is_file():
        copy_file(cpp_exe, out_dir / "cpp-colorbar")
        copy_file((cmake_bin / "libsharpcam.so").resolve(), out_dir / "libsharpcam.so")

    run(
        [
            "dotnet",
            "publish",
            str(DOTNET_EXAMPLE_PROJ),
            "-c",
            conf,
            "-r",
            rid,
            f"-p:SharpCamRids={rid}",
            "-o",
            str(out_dir),
        ],
        f"Publish DotNetColorBar ({rid} {conf} NativeAOT) -> dist/{tier}/examples/{rid}",
    )


def build_examples_linux_wsl(arch: str, conf: str) -> None:
    if arch != "x64":
        return
    rid = "linux-x64"
    tier = conf.lower()
    preset = preset_name(rid, conf)
    repo = wsl_path(ROOT)
    wsl_build = f"$HOME/.cache/sharpcam-cmake/{preset}"
    out_dir = f"{repo}/dist/{tier}/examples/{rid}"
    script = f"""
set -euo pipefail
cd "{repo}"
mkdir -p "{out_dir}"
if [ -f "{wsl_build}/bin/cpp-colorbar" ]; then
  cp "{wsl_build}/bin/cpp-colorbar" "{out_dir}/cpp-colorbar"
  cp -L "{wsl_build}/bin/libsharpcam.so" "{out_dir}/libsharpcam.so"
fi
dotnet publish examples/DotNetColorBar/DotNetColorBar.csproj -c {conf} -r {rid} \
  -p:SharpCamRids={rid} \
  -p:ArtifactsPath="$HOME/.cache/sharpcam-artifacts" \
  -o "{out_dir}"
"""
    run_wsl(script.strip(), f"Publish Linux examples (linux-x64 {conf} via WSL)")


def main(argv: list[str]) -> None:
    if any(a in ("help", "--help", "-h") for a in argv):
        print_help()
        return

    os_set: set[str] | None = None
    arch_set: set[str] | None = None
    target_set: set[str] = {"all"}
    conf_set: set[str] = {"release"}
    version: str | None = None

    for arg in argv:
        if ":" not in arg:
            fail(f'Unknown argument "{arg}". Expected key:value (e.g. target:native conf:release).')
        key, val = arg.split(":", 1)
        key = key.lower()
        if key == "os":
            os_set = parse_list(val, VALID_OS, OS_ALIASES, "os")
        elif key in ("arch", "a"):
            arch_set = parse_list(val, VALID_ARCH, ARCH_ALIASES, "arch")
        elif key in ("target", "t"):
            target_set = parse_list(val, VALID_TARGET, TARGET_ALIASES, "target")
        elif key in ("conf", "config", "c"):
            conf_set = parse_list(val, VALID_CONF, CONF_ALIASES, "conf")
        elif key in ("version", "v"):
            if not val.strip():
                fail('Missing value for "version:".')
            version = val.strip()
        else:
            fail(f'Unknown option "{key}:". Allowed keys: os, arch, target, conf, version.')

    if os_set is None:
        oses = [host_os()]
    elif "all" in os_set:
        oses = ["windows", "linux"]
    else:
        oses = [o for o in ("windows", "linux") if o in os_set]

    if "windows" in oses and not IS_WINDOWS:
        fail("Windows builds require a Windows host.")

    confs = ["Release", "Debug"] if "all" in conf_set else [("Debug" if c == "debug" else "Release") for c in ("release", "debug") if c in conf_set]

    do_all = "all" in target_set
    do_native = do_all or "native" in target_set
    do_dotnet = do_all or "dotnet" in target_set
    do_pack = do_all or "pack" in target_set
    do_examples = do_all or "examples" in target_set

    def arches_for(target_os: str) -> list[str]:
        if arch_set is None:
            return ["x64"] if target_os == "windows" else [host_arch() if IS_LINUX else "x64"]
        if "all" in arch_set:
            return ["x64", "x86"] if target_os == "windows" else ([host_arch()] if IS_LINUX else ["x64"])
        allowed = {"x64", "x86"} if target_os == "windows" else {"x64", "arm64"}
        chosen = [a for a in ("x64", "x86", "arm64") if a in arch_set and a in allowed]
        if not chosen:
            fail(f"No valid architecture for {target_os} in arch:{','.join(sorted(arch_set))} (allowed: {', '.join(sorted(allowed))}).")
        return chosen

    arch_desc = ",".join(sorted(arch_set)) if arch_set else "host"
    print(
        f"{C.bold}SharpCam Build Plan:{C.reset} "
        f"{C.dim}os={','.join(oses)}  arch={arch_desc}  target={','.join(sorted(target_set))}  conf={','.join(c.lower() for c in confs)}{C.reset}",
        flush=True,
    )

    started = time.monotonic()

    for conf in confs:
        if do_native:
            for target_os in oses:
                for arch in arches_for(target_os):
                    if target_os == "windows":
                        build_native_windows(arch, conf)
                    elif IS_LINUX:
                        build_native_linux_host(arch, conf)
                    else:
                        build_native_linux_wsl(arch, conf)

        if do_dotnet or do_pack:
            build_dotnet_and_pack(conf, do_dotnet, do_pack, version)

        if do_examples:
            for target_os in oses:
                for arch in arches_for(target_os):
                    if target_os == "windows":
                        build_examples_windows(arch, conf)
                    elif IS_LINUX:
                        build_examples_linux_host(arch, conf)
                    else:
                        build_examples_linux_wsl(arch, conf)

    elapsed = time.monotonic() - started
    print(f"\n{C.green}{C.bold}Build complete{C.reset} {C.dim}({elapsed:.1f}s){C.reset}")


if __name__ == "__main__":
    main(sys.argv[1:])
