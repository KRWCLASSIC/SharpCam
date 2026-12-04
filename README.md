# SharpCam

A small, cross-platform **virtual camera** library. Your program pushes video frames; other applications (Discord, Teams, Zoom, OBS, browsers, etc.) see them as a webcam.

Cameras are identified by a stable UUID and friendly name, so a single binary can serve multiple cameras simultaneously without collisions.

- **Native library** — `sharpcam.dll` (Windows) / `libsharpcam.so` (Linux) + `sharpcam.h`. Flat, versioned `extern "C"` ABI with zero runtime dependencies.
- **`.NET 10` package (`SharpCam`)** — NativeAOT-compatible C# wrapper that embeds the native binaries and extracts the right one on first use.

## Backends

| OS | Backend | Install | Runtime rename | Notes |
|---|---|---|---|---|
| Windows 11 (22000+) | Media Foundation (`MFCreateVirtualCamera`) | Once per machine, elevated | Yes (no elevation) | Session lifetime; disappears when your process exits |
| Windows 10 (or explicit on 11) | DirectShow source filter *(experimental)* | Once per device, elevated | Elevated only | Filter loaded into consuming applications |
| Linux | PipeWire `Video/Source` node *(experimental)* | None | Yes | No root, no kernel module; `libpipewire-0.3` loaded via `dlopen` |

Every call returns an explicit result code and error message (`sharpcam_last_error`). There are no silent fallbacks.

## Quick start

### C#

```csharp
using SharpCam;

var device = new SharpCamDevice(Guid.Parse("6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11"), "My Camera");

// Windows only: run once from a short-lived elevated process, then exit:
// VirtualCamera.Install(device);

// Run the camera itself in a normal (unelevated) process:
using VirtualCamera camera = VirtualCamera.Create(device, new SharpCamOptions(Width: 1280, Height: 720, FpsNumerator: 30));
camera.PushBgra(bgraPixels, 1280, 720); // latched immediately; consumers keep seeing the latest frame
camera.Start();                         // camera is now visible to applications
```

### C

```c
#include <sharpcam/sharpcam.h>

sharpcam_config cfg = {
    SHARPCAM_STRUCT_SIZE(sharpcam_config),
    { SHARPCAM_STRUCT_SIZE(sharpcam_device_desc), "6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11", "My Camera", NULL },
    SHARPCAM_BACKEND_AUTO, 1280, 720, 30, 1, 0, 0 };

sharpcam_handle cam;
if (sharpcam_create(&cfg, &cam) != SHARPCAM_OK) { /* sharpcam_last_error(NULL, buf, sizeof buf) */ }
sharpcam_start(cam);

sharpcam_frame f = { SHARPCAM_STRUCT_SIZE(sharpcam_frame), SHARPCAM_PIXFMT_BGRA, 1280, 720, pixels, 1280 * 4 };
sharpcam_push_frame(cam, &f);
```

> **Windows:** **Install elevated, run unelevated.** Run `Install` once in a separate elevated process, and run `Create`/`Start` from a normal user process. A camera started from an elevated process may not appear in normal desktop apps ([details](docs/windows.md#install-elevated-run-unelevated)).

## Key behavior

- **Latched frames** — `Push` copies the frame and returns immediately; consumers repeat the latest frame at their negotiated rate (black until the first push). Static/paused frames only need to be pushed once.
- **Dynamic resize** — Push any even resolution up to `MaxWidth x MaxHeight` (default `3840x2160`) at any time; mismatched aspect ratios are scaled and letterboxed, never stretched.
- **Input formats** — `NV12`, `YUY2`, `BGRA`, `RGBA` (converted internally to BT.601 limited-range NV12).
- **Single owner per ID** — Starting a second producer with an already-active UUID for the same user fails with `SHARPCAM_ERR_BUSY`.

## Documentation

- [Getting started](docs/getting-started.md) — Setup, examples, and first camera in C# / C
- [C API reference](docs/c-api.md) — Types, functions, result codes, threading, Python `ctypes` example
- [.NET API reference](docs/dotnet-api.md) — `VirtualCamera`, `SharpCamRuntime`, NativeAOT, MSBuild options
- [Windows](docs/windows.md) — Media Foundation, DirectShow, installer, registry, COM exports
- [Linux](docs/linux.md) — PipeWire backend
- [Architecture](docs/architecture.md) — Shared memory transport, ACLs, data flow
- [Building](docs/building.md) — CMake presets, staging, .NET packaging
- [Testing](docs/testing.md) — Automated tests and manual verification
- [Troubleshooting](docs/troubleshooting.md) — Error codes and common issues
- [Security](docs/security.md) — Trust model, ACLs, input validation

## License

MIT — see [LICENSE](LICENSE).
