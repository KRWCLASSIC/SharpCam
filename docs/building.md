# Building

Contents: [requirements](#requirements) - [Windows](#windows) - [Linux](#linux) - [CMake options](#cmake-options) -
[the .NET package](#the-net-package) - [versioning](#versioning) - [continuous integration](#continuous-integration) -
[what the build produces](#what-the-build-produces)

## Requirements

| | Windows | Linux |
|---|---|---|
| Compiler | MSVC with C++20 (developed with Visual Studio 18 / MSVC 14.51) | GCC or Clang with C++20 |
| SDK | Windows SDK 10.0.22000 or newer (`mfvirtualcamera.h`; developed with 10.0.22621) | glibc, `libpipewire-0.3-dev` + `libspa-0.2-dev` **headers** |
| Build tools | CMake 3.25+, Ninja | CMake 3.25+, Ninja or Make |
| .NET package | .NET 10 SDK | .NET 10 SDK, `clang` + `zlib1g-dev` for NativeAOT publishes |

No third party libraries are used on either platform. Nothing is linked against PipeWire (it is loaded with `dlopen`), the
headers are only needed to compile.

## Unified Python build CLI

The fastest way to build, test, and clean everything (without manually opening a Visual Studio Developer Prompt) is via `scripts/`:

```text
python scripts/build.py                                     # host OS/arch Release (native + dotnet + pack + examples)
python scripts/build.py target:native conf:debug            # native C++ Debug only
python scripts/build.py arch:x64,x86 target:native,dotnet   # Windows x64 + x86 embedded into one SharpCam.dll
python scripts/build.py os:linux target:native              # Linux x64 via WSL when run from Windows
python scripts/test.py                                      # build & run CTest suite
python scripts/clean.py                                     # wipe dist/ and bin/, keep .temp/cmake & obj/ warm
python scripts/clear.py                                     # deep-wipe dist/, .temp/, and WSL caches
```

Run `python scripts/build.py help` for all selectors (`os:`, `arch:`, `target:`, `conf:`, `version:`).
All intermediates live in `.temp/` and final deliverables land in `dist/<conf>/`.

## Windows (direct CMake)

The presets use Ninja and expect the compiler environment to be set already (`architecture.strategy = external`). Open an
**x64 Native Tools Command Prompt** (or run `vcvars64.bat`), then:

```text
cmake --preset win-x64
cmake --build --preset win-x64
ctest --preset win-x64
```

For the optional 32-bit library (`sharpcam_x86.dll`, for 32-bit DirectShow applications) use an **x86** prompt (`vcvars32.bat`)
and the `win-x86` preset.

The CMake outputs land in `.temp/cmake/<preset>/bin`:

```text
sharpcam.dll            (sharpcam_x86.dll for the 32 bit build)
sharpcam.pdb            symbols (keep them next to a release, they are separate on purpose)
sharpcam_tests.exe
cpp-colorbar.exe
```

and the import library `.temp/cmake/<preset>/lib/sharpcam.lib`.

Notes:

- The CRT is static (`/MT`, `/MTd` in Debug), so the DLL has no redistributable dependency. Compiling with `/Zi`, linking with
  `/DEBUG /OPT:REF /OPT:ICF`.
- `mfplat.dll` is delay loaded (`/DELAYLOAD`), `delayimp.lib` is linked. Run `dumpbin /dependents sharpcam.dll`: you should see
  only `ADVAPI32`, `ole32` and `KERNEL32` (plus `MFPlat` as a delay load).
- The COM exports come from `src/Native/api/sharpcam.def` (undecorated names on x86).
- Using a different generator works too (for example the Visual Studio generators), the presets are a convenience.

If your environment cannot find `vswhere.exe` while linking NativeAOT .NET projects (not the native library), add
`%ProgramFiles(x86)%\Microsoft Visual Studio\Installer` to `PATH` or build from a Developer prompt.

## Linux

```text
sudo apt install build-essential cmake ninja-build libpipewire-0.3-dev libspa-0.2-dev
cmake --preset linux-x64          # linux-arm64 on an arm64 machine
cmake --build --preset linux-x64
ctest --preset linux-x64
```

Without root, unpack the two `-dev` packages into a folder and tell CMake where they are:

```text
dpkg-deb -x libpipewire-0.3-dev_*.deb ~/pw && dpkg-deb -x libspa-0.2-dev_*.deb ~/pw
cmake --preset linux-x64 -DSHARPCAM_PIPEWIRE_PREFIX=$HOME/pw/usr
```

`SHARPCAM_PIPEWIRE_PREFIX` is any folder that contains `include/pipewire-0.3` and `include/spa-0.2`. If the headers cannot be
found configuration stops with a message that says so.

The library is built as `.temp/cmake/<preset>/bin/libsharpcam.so.1.0.0` (with the `.so.1` and `.so` links), `SONAME libsharpcam.so.1`.
Flags: `-fvisibility=hidden` (only the `sharpcam_*` functions are exported, 13 symbols), `-static-libstdc++ -static-libgcc`,
`-Wl,--exclude-libs,ALL`, `-z relro -z now`; Release builds carry `-g` so CI can split the debug info.

`readelf -d libsharpcam.so` should list only `libc.so.6` and the loader as `NEEDED`.

Linux arm64 is built on an arm64 machine (CI uses the `ubuntu-24.04-arm` runner); the sources are the same, nothing
architecture specific is used (the PipeWire headers are architecture independent).

## CMake options

| Option | Default | Effect |
|---|---|---|
| `SHARPCAM_BUILD_TESTS` | `ON` | Build `sharpcam_tests`. |
| `SHARPCAM_BUILD_EXAMPLES` | `ON` | Build `cpp-colorbar`. |
| `SHARPCAM_STAGE_DIR` | `<repo>/.temp/native/<conf>` | Where the `stage` target puts the library. |
| `SHARPCAM_PIPEWIRE_PREFIX` | empty | Linux: prefix with `include/pipewire-0.3` and `include/spa-0.2` when not installed system-wide. |

Targets: `sharpcam` (the library), `sharpcam_common` (static helper library shared with the tests), `sharpcam_tests`,
`cpp-colorbar`, and **`stage`**.

`cmake --build --preset <preset> --target stage` copies the library into the layout the .NET package expects:

```text
.temp/native/release/win-x64/sharpcam.dll
.temp/native/release/win-x86/sharpcam_x86.dll
.temp/native/release/linux-x64/libsharpcam.so
.temp/native/release/linux-arm64/libsharpcam.so
```

Each preset stages its own RID; build several and stage each of them to embed several.

## The .NET package

```text
dotnet build src/DotNet/SharpCam.csproj -c Release
dotnet pack  src/DotNet/SharpCam.csproj -c Release -o dist/release/nuget
```

The build embeds the libraries found under `.temp/native/<conf>` (MSBuild property `SharpCamNativeDir`) as manifest resources named
`sharpcam/<rid>/sharpcam.dll` (or `libsharpcam.so`). Choose what to embed with `SharpCamRids`; see the
[property table](dotnet-api.md#msbuild-properties). The build fails with an explicit message if nothing is staged or a named RID is
missing. The project compiles with warnings as errors, generates the XML documentation file, and declares the MIT license and
the repository README in the package.

NativeAOT check, with one embedded library to keep the executable small:

```text
dotnet publish examples/DotNetColorBar/DotNetColorBar.csproj -c Release -r win-x64 -p:SharpCamRids=win-x64
```

## Versioning

| Where | What | Changed by |
|---|---|---|
| `project(SharpCam VERSION x.y.z)` in `CMakeLists.txt` | library version | by hand at release |
| `SHARPCAM_VERSION_STRING` in `src/Native/include/sharpcam/sharpcam.h` | the same, reported by `probe` | by hand; **configure fails if the two differ** |
| `-p:Version=...` for the .NET build | package and assembly version | CI, from the tag (`v1.2.3` gives `1.2.3`) |
| `SHARPCAM_ABI_VERSION` / `SharpCamRuntime.ExpectedAbiVersion` | binary compatibility of the C ABI | only for incompatible changes (never for appended struct fields, which `struct_size` handles) |

Release flow: update the version in both native places, commit, tag `vX.Y.Z`, push the tag; the workflow does the rest.

## Continuous integration

Two workflows mirror the standard manual builder + draft release flow:

- **`.github/workflows/build.yml`** (`Manual Cross-Platform Builder`): runs on pull requests and via manual `workflow_dispatch`
  (pick `conf` and `platform`), builds & tests all selected native targets (`win-x64`, `win-x86`, `linux-x64`, `linux-arm64`),
  packs the multi-RID `.NET` library, runs a NativeAOT smoke test on Linux, and uploads build artifacts.
- **`.github/workflows/draft-release.yml`** (`Production Release Drafter`): triggered manually via `workflow_dispatch` (optional
  `version_tag` defaulting to `v<Directory.Build.props Version>` and `prerelease` toggle). Builds and tests all 4 native targets,
  packages native `.zip`/`.tar.gz` archives with separate symbols, builds & packs the multi-RID `SharpCam.dll` + `.nupkg`,
  generates `SHA256SUMS.txt` and commit changelog notes, and creates a **GitHub Draft Release** ready to review and publish.

## What the build produces

| File | Size (x64 / x86 / Linux x64) | Notes |
|---|---|---|
| `sharpcam.dll` | ~295 KB / ~237 KB | static CRT, symbols in a separate `.pdb` |
| `libsharpcam.so` | ~349 KB (with debug info, smaller stripped) | libc only |
| `SharpCam.dll` (win-x64 + linux-x64 embedded) | ~665 KB | |
| `SharpCam.<version>.nupkg` | ~295 KB | compressed |
| `dotnet-colorbar.exe` (NativeAOT, win-x64 embedded) | ~1.7 MB | |
