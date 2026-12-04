# .NET API reference

Package `SharpCam`, namespace `SharpCam`, target `net10.0`. The assembly is NativeAOT compatible (`IsAotCompatible`), uses
source-generated `[LibraryImport]` (no runtime marshalling, no reflection) and **embeds the native library**.

Contents: [overview](#overview) - [VirtualCamera](#virtualcamera) - [types](#types) - [SharpCamRuntime](#sharpcamruntime) -
[how the native library is found](#how-the-native-library-is-found) - [MSBuild properties](#msbuild-properties) -
[NativeAOT and single-file](#nativeaot-single-file-and-trimming) - [errors](#errors)

## Overview

```csharp
using SharpCam;

var device = new SharpCamDevice(Guid.Parse("6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11"), "My Camera", "My Company");

SharpCamInfo info = VirtualCamera.Probe(device);            // never throws for "not ready" results
if (info.Result == SharpCamResult.NotInstalled) VirtualCamera.Install(device);   // Windows, elevated (a separate process that exits)

using VirtualCamera camera = VirtualCamera.Create(device);  // throws SharpCamException on failure
camera.PushBgra(pixels, 1280, 720);
camera.Start();
```

Every operation that can fail exists twice: a throwing method (`Create`, `Start`, `PushBgra`, ...) and a `Try...` method
that returns `bool` and reports a `SharpCamResult` through an `out` parameter.

## VirtualCamera

`public sealed class VirtualCamera : IDisposable`. One instance is one camera. All members are thread safe in the sense of the
[C API](c-api.md#threading-and-lifetime): push frames from one thread while another calls `Start`, `Stop`, `Rename` or reads
`ClientCount`. Do not call `Dispose` concurrently with other members.

### Static members

| Member | Description |
|---|---|
| `SharpCamInfo Probe(SharpCamDevice device, SharpCamBackend backend = Auto)` | What the backend can do, whether the device is ready. Look at `info.Result` / `info.Ready`; `info.Message` has the reason when it is not Ok. |
| `void Install(SharpCamDevice device, SharpCamBackend backend = Auto, string? installDirectory = null)` | Windows, elevated: registers the device and copies the native library to `installDirectory` (default `%CommonProgramFiles%\SharpCam`). Linux: no-op. Run again after updating. |
| `bool TryInstall(device, out SharpCamResult result, backend = Auto, installDirectory = null)` | Same, reporting instead of throwing. |
| `void Uninstall(SharpCamDevice device, SharpCamBackend backend = Auto)` | Windows, elevated: removes the registration. |
| `bool TryUninstall(device, out SharpCamResult result, backend = Auto)` | Same, reporting. |
| `VirtualCamera Create(SharpCamDevice device, SharpCamOptions? options = null, SharpCamBackend backend = Auto)` | Creates the camera and its frame transport. Frames can be pushed immediately. |
| `bool TryCreate(device, out VirtualCamera? camera, out SharpCamResult result, options = null, backend = Auto)` | Same, reporting. |

### Instance members

| Member | Description |
|---|---|
| `SharpCamBackend Backend` | The backend that publishes this camera. |
| `SharpCamCaps Caps` | What that backend can do (`DynamicRename`, ...). |
| `void Start()` / `bool TryStart(out SharpCamResult)` | Make the camera visible to applications. |
| `void Stop()` / `bool TryStop(out SharpCamResult)` | Hide it again (per-backend behavior is in the [C API functions](c-api.md#functions)). |
| `void Rename(string newName)` / `bool TryRename(string, out SharpCamResult)` | Change the visible name; check `Caps.HasFlag(SharpCamCaps.DynamicRename)`. |
| `int ClientCount` | Applications currently receiving video. |
| `void Dispose()` | Stops and destroys the camera. A finalizer does the same if you forget. |

### Pushing frames

All `Push*` methods copy the data before returning; the buffer can be reused at once. The newest frame is latched (consumers
keep seeing it until the next push). Width and height must be positive and even; frames larger than `MaxWidth` x `MaxHeight`
are rejected.

| Method | Data layout |
|---|---|
| `PushBgra(ReadOnlySpan<byte> data, int width, int height, int stride = 0)` | bytes `B G R A`; `stride` 0 = `width * 4` |
| `PushRgba(ReadOnlySpan<byte> data, int width, int height, int stride = 0)` | bytes `R G B A` |
| `PushYuy2(ReadOnlySpan<byte> data, int width, int height, int stride = 0)` | `Y0 U Y1 V`; `stride` 0 = `width * 2` |
| `PushNv12(ReadOnlySpan<byte> data, int width, int height, int stride = 0)` | Y plane immediately followed by the UV plane, both with `stride` (0 = `width`) |
| `PushNv12(ReadOnlySpan<byte> y, int yStride, ReadOnlySpan<byte> uv, int uvStride, int width, int height)` | separate planes |
| `TryPushBgra / TryPushRgba / TryPushYuy2(data, width, height, out SharpCamResult result, int stride = 0)` | reporting variants |
| `TryPushNv12(data, width, height, out SharpCamResult result, int stride = 0)` | reporting variant of the contiguous overload |

A span that is too short for `width x height` at the given stride throws `ArgumentException` **before** anything reaches
native code, so a wrong length can never read past your buffer.

## Types

```csharp
public readonly record struct SharpCamDevice(Guid Id, string Name, string? Manufacturer = null);

public readonly record struct SharpCamOptions(
    int Width = 1280, int Height = 720,        // default stream size announced to applications (even)
    int FpsNumerator = 30, int FpsDenominator = 1,
    int MaxWidth = 3840, int MaxHeight = 2160); // largest frame you will push; sizes the shared memory

public readonly record struct SharpCamInfo(
    SharpCamResult Result, SharpCamBackend Backend, SharpCamCaps Caps,
    bool Installed, bool UpdateRequired,
    string LibraryVersion, string InstalledVersion, string Message)
{ public bool Ready => Result == SharpCamResult.Ok; }

public enum SharpCamBackend { Auto, WindowsMediaFoundation, WindowsDirectShow, LinuxPipeWire }
public enum SharpCamPixelFormat { Nv12 = 1, Yuy2, Bgra, Rgba }
[Flags] public enum SharpCamCaps { None = 0, NeedsInstall = 1, AdminInstall = 2, DynamicRename = 4, DynamicResize = 8 }
public enum SharpCamResult { Ok, InvalidArg, AbiMismatch, UnsupportedOs, NoBackend, NotInstalled,
                             UpdateRequired, AccessDenied, Busy, Failed }

public sealed class SharpCamException : Exception { public SharpCamResult Result { get; } }
```

The enum values equal the native ones, so `SharpCamResult` maps 1:1 to `sharpcam_result` (see the
[result code table](c-api.md#result-codes)).

`SharpCamDevice.Id` is formatted as `Guid.ToString("D")` (lower case, no braces) and passed to native code.

## SharpCamRuntime

`public static class SharpCamRuntime` controls loading of the native library. You rarely need it.

| Member | Description |
|---|---|
| `const uint ExpectedAbiVersion` | The native ABI version this managed library was written for (1). |
| `string? NativeLibraryPath` | Path of the loaded native library; `null` until first use. |
| `void SetNativeLibraryPath(string path)` | Use this file instead of the embedded one (a debug build, a patched build). Must be called **before** the first use of any SharpCam API; throws `InvalidOperationException` afterwards. |
| `void EnsureLoaded()` | Loads the library now and verifies it. All `VirtualCamera` entry points call it; call it yourself to fail early. |

On load SharpCam checks `sharpcam_abi_version() == ExpectedAbiVersion` and that the marshalled structs have exactly the sizes
the C header gives them (the same table `tests/test_abi.cpp` pins). A mismatch throws `SharpCamException` with
`SharpCamResult.AbiMismatch` instead of risking memory corruption.

## How the native library is found

1. If you called `SharpCamRuntime.SetNativeLibraryPath`, that file is loaded.
2. Otherwise the library embedded in `SharpCam.dll` for the **current OS and process architecture** is extracted and loaded:

   | Platform | Embedded resource | Extracted to |
   |---|---|---|
   | Windows x64 | `sharpcam/win-x64/sharpcam.dll` | `%LOCALAPPDATA%\SharpCam\<version>-<hash>\sharpcam.dll` |
   | Windows x86 | `sharpcam/win-x86/sharpcam.dll` (the 32 bit build, `sharpcam_x86.dll` natively) | same folder scheme |
   | Linux x64 / arm64 | `sharpcam/linux-<arch>/libsharpcam.so` | `$XDG_CACHE_HOME/sharpcam/<version>-<hash>/libsharpcam.so`, or `~/.cache/sharpcam/...` |

   `<version>` is the assembly version, `<hash>` the first 16 hex digits of the SHA-256 of the embedded file.

3. Extraction is **atomic and idempotent**: an existing file with the matching SHA-256 is reused and nothing is written;
   otherwise the file is written to a temporary name in the same folder and moved into place. Two processes starting at once
   never see a half-written library, and different versions never share a folder.

If the platform is not covered by the embedded libraries you get `SharpCamResult.UnsupportedOs` with an explanation; if the OS
refuses to load the file you get `SharpCamResult.NoBackend` with the loader's message.

**Windows installs are separate from extraction.** The extracted copy in `%LOCALAPPDATA%` is what your process runs.
`VirtualCamera.Install` copies that loaded copy to `%CommonProgramFiles%\SharpCam` (readable by `LocalService`) and registers
*that* path, because FrameServer cannot load from your profile. `Probe` compares the registered file with the one in use and
reports `UpdateRequired` when they differ.

## MSBuild properties

Set these when building or packing `src/DotNet/SharpCam.csproj` (and when building a project that references it from source):

| Property | Default | Meaning |
|---|---|---|
| `SharpCamNativeDir` | `<repo>/.temp/native/<conf>` | Folder holding `<rid>/sharpcam.dll`, `win-x86/sharpcam_x86.dll`, `<rid>/libsharpcam.so`. Filled by `scripts/build.py` or the CMake `stage` target. |
| `SharpCamRids` | every RID that exists in `SharpCamNativeDir` | Semicolon list of RIDs to embed: `win-x64`, `win-x86`, `linux-x64`, `linux-arm64`. A listed RID whose file is missing fails the build. |
| `Version` | `1.0.0` | Package and assembly version. CI passes the tag (`v1.2.3` becomes `1.2.3`). |

Single-RID embedding for a smaller binary: `dotnet publish -c Release -r win-x64 -p:SharpCamRids=win-x64`.

The package metadata declares the MIT license and includes the repository README.

## NativeAOT, single-file and trimming

- The embedded library is a manifest resource of `SharpCam.dll`, which NativeAOT compiles into your executable, so one
  `.exe` / one ELF carries everything (the example `dotnet-colorbar` is a single 1.7 MB executable for win-x64 with one
  embedded library).
- Extraction uses only `Assembly.GetManifestResourceStream`, `File` APIs and `SHA256`, all NativeAOT/trimming friendly.
  `NativeLibrary.SetDllImportResolver` is used to redirect the `sharpcam` import to the extracted file.
- Single-file / self-contained publishes work the same way: the library is extracted next to the user cache, not next to the
  executable.
- On Linux the cache folder must allow executing mapped files (a `noexec` home or `XDG_CACHE_HOME` breaks `dlopen`). Use
  `SetNativeLibraryPath` to load from somewhere else in that case.

## Errors

| Situation | What you get |
|---|---|
| Native call fails | `SharpCamException` with `Result` and a message that contains the native explanation |
| `Try...` method | `false` plus the `SharpCamResult` (the message is available from the throwing variant) |
| Native library cannot be loaded | `SharpCamException`, `NoBackend` (loader error) or `UnsupportedOs` (no embedded library for this platform) |
| ABI or struct size mismatch | `SharpCamException`, `AbiMismatch` |
| Span shorter than the image needs, non-positive size, stride smaller than a row | `ArgumentException` / `ArgumentOutOfRangeException` (nothing is sent to native code) |
| Used after `Dispose` | `ObjectDisposedException` |

Typical handling:

```csharp
try
{
    using var camera = VirtualCamera.Create(device);
    camera.Start();
    ...
}
catch (SharpCamException e) when (e.Result == SharpCamResult.NotInstalled)
{
    // run VirtualCamera.Install(device) once in a separate elevated process, then create and start the camera
    // from the normal process (a camera that runs elevated is not listed by other applications)
}
catch (SharpCamException e) when (e.Result == SharpCamResult.NoBackend)
{
    // Linux without PipeWire, or Windows without the Media Feature Pack
}
```
