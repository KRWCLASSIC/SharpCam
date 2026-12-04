# Getting started

This page takes you from nothing to a camera that other applications can see, on every supported platform.

Contents: [concepts](#concepts) - [Windows 11](#windows-11-media-foundation) - [Windows 10 / DirectShow](#windows-10-directshow) -
[Linux](#linux-pipewire) - [your first camera](#your-first-camera) - [the examples](#the-examples)

## Concepts

**Device.** A camera is identified by a UUID (`xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx`, braces optional, any case) and has a
friendly name. The id never changes: it names the shared memory file on Windows, the registry key for DirectShow and the
PipeWire node. Use one fixed id per camera your product offers. Use a random id for a camera that must not be guessable
(see [security](security.md#the-device-id-is-a-capability)).

**Install.** Windows needs a one-time registration, because Windows' own services load the camera code:

- Media Foundation cameras are created by `FrameServer`, which runs as `LocalService` and loads `sharpcam.dll` from a
  system location (it cannot read your `%LocalAppData%`).
- DirectShow cameras are found through registry keys that every application reads.

`sharpcam_install` / `VirtualCamera.Install` does this. It needs an **elevated** process, copies the library to
`%CommonProgramFiles%\SharpCam\` (or a folder you choose) and writes the registry keys. After that, creating and running
the camera needs **no elevation**, and it must **not** be elevated: install from an elevated process, then run the camera
from a normal one (see [install elevated, run unelevated](windows.md#install-elevated-run-unelevated)). Linux needs no install.

**Create, push, start.** `Create` makes the camera object and its frame transport. You can push frames immediately: the
newest one is latched. `Start` makes the camera visible to applications. `Stop` hides it again (Media Foundation and
PipeWire) while the latched frame stays.

**Probe.** `Probe` tells you before anything else whether the machine is ready: which backend would be used, what it can
do, whether the device is installed and whether the installed library is out of date.

## Windows 11 (Media Foundation)

Requirements: Windows 11 build 22000 or newer, the Media Feature Pack (present on normal installs, missing on N editions
and on Windows Server unless the feature is added).

1. **Install once, elevated.** From an elevated prompt run your installer, or with the example:

   ```text
   cpp-colorbar.exe --install
   ```

   In code this is `sharpcam_install(&device, SHARPCAM_BACKEND_AUTO, NULL)` or `VirtualCamera.Install(device)`.
   Run it again after updating the library: `probe` reports `UPDATE_REQUIRED` while the installed copy differs from the
   copy you are running.

2. **Run as a normal user, in a new, non-elevated process.** `Create` + `Start` register a *session* virtual camera for the
   current user. It disappears when your process exits or calls `Stop`/`Dispose`. Do not run it from an elevated prompt —
   normal desktop apps may not list cameras started elevated ([details](windows.md#install-elevated-run-unelevated)).

3. Open any application's camera picker. The camera shows up under the friendly name you gave.

To remove it: `sharpcam_uninstall` / `VirtualCamera.Uninstall` (elevated). The shared library and the Media Foundation class
are removed together with the last installed device.

## Windows 10 (DirectShow)

Windows 10 has no `MFCreateVirtualCamera`, so `Auto` selects DirectShow below build 22000. You can also ask for it
explicitly on Windows 11 (`SHARPCAM_BACKEND_WIN_DSHOW` / `SharpCamBackend.WindowsDirectShow`), which is useful for
applications that only enumerate DirectShow devices.

- Install is **per device** (it registers a COM class whose CLSID is the device's UUID, plus the device entry in the video
  input category). Run it elevated once for each camera id, then run the camera itself from a normal process
  ([why](windows.md#install-elevated-run-unelevated)).
- `Start`/`Stop` do not hide a DirectShow camera: it exists as long as it is installed. Until the producer pushes a frame
  (or while the producer is not running) applications receive black.
- `Rename` rewrites the registry `FriendlyName` and therefore needs elevation (`SHARPCAM_ERR_ACCESS_DENIED` otherwise).
  The capability flag `SHARPCAM_CAP_DYNAMIC_RENAME` is **not** set for DirectShow.
- 32-bit applications load the **32-bit** build of the library. Build `sharpcam_x86.dll` (see [building](building.md)) and run
  `sharpcam_install` from a 32-bit process once; the 32-bit library writes into the 32-bit registry view that 32-bit
  applications read (this is by design and compiled/tested for the library itself, but not yet checked with a real 32-bit
  application).

## Linux (PipeWire)

Requirements: a running PipeWire daemon (every current desktop distribution has one) and `libpipewire-0.3.so.0` with
PipeWire 0.3.50 or newer. No root, no kernel module, no `v4l2loopback`.

- `sharpcam_install` is a no-op that returns OK; you do not need to call it.
- `Create` connects to the daemon. If PipeWire is not installed or not running you get
  `SHARPCAM_ERR_NO_BACKEND` with the reason, for example
  `libpipewire-0.3.so.0 could not be loaded` or `no PipeWire daemon is reachable`.
- `Start` publishes a `Video/Source` node named `sharpcam.<id>` with your friendly name as its description.
  Applications that enumerate PipeWire video sources can use it (`pw-cli ls Node` lists the node while it runs). Note: the
  PipeWire streaming path is currently experimental and has not yet been tested end-to-end against a live desktop daemon.

## Your first camera

### C#

```csharp
using SharpCam;

var device = new SharpCamDevice(Guid.Parse("6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11"), "My Camera", "My Company");

SharpCamInfo info = VirtualCamera.Probe(device);
if (info.Result == SharpCamResult.NotInstalled)
{
    // Windows only: run your installer elevated, or start a short helper elevated that calls
    // VirtualCamera.Install(device) and exits. Then run the camera from the normal (not elevated) process.
    return;
}

using VirtualCamera camera = VirtualCamera.Create(device, new SharpCamOptions(Width: 1280, Height: 720, FpsNumerator: 30));
camera.PushBgra(firstFrame, 1280, 720);   // latched before Start: picture from the very first moment
camera.Start();

while (running)
{
    camera.PushBgra(nextFrame(), 1280, 720);
    await Task.Delay(33);
}
```

See the [.NET API reference](dotnet-api.md).

### C

```c
#include <stdio.h>
#include <sharpcam/sharpcam.h>

int main(void) {
    sharpcam_device_desc dev = { SHARPCAM_STRUCT_SIZE(sharpcam_device_desc),
                                 "6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11", "My Camera", "My Company" };
    sharpcam_config cfg = { SHARPCAM_STRUCT_SIZE(sharpcam_config), dev, SHARPCAM_BACKEND_AUTO,
                            1280, 720, 30, 1, 0, 0 };

    sharpcam_handle cam = NULL;
    sharpcam_result r = sharpcam_create(&cfg, &cam);
    if (r != SHARPCAM_OK) {
        char msg[512];
        sharpcam_last_error(NULL, msg, sizeof msg);          /* NULL = this thread's last error */
        fprintf(stderr, "%s: %s\n", sharpcam_result_name(r), msg);
        return 1;
    }
    sharpcam_start(cam);

    /* ... in your render loop ... */
    sharpcam_frame f = { SHARPCAM_STRUCT_SIZE(sharpcam_frame), SHARPCAM_PIXFMT_BGRA, 1280, 720, pixels, 1280 * 4 };
    sharpcam_push_frame(cam, &f);

    sharpcam_destroy(cam);
    return 0;
}
```

Link against `sharpcam.lib` (Windows import library) or `-lsharpcam`, or load the library yourself and resolve the
`sharpcam_*` symbols. See the [C API reference](c-api.md), which also has a Python `ctypes` example.

## The examples

Both examples draw the same picture (color bars plus a marker that moves along the bottom and blinks twice a second) and
take the same options:

```text
--install            register the camera on this machine (Windows: run elevated once, per backend)
--uninstall          remove the registration again
--status             probe every backend of this OS and print what is installed
--id <uuid>          device id (each example has its own default)
--name <text>        friendly name
--seconds <n>        stop after n seconds (default: run until Ctrl+C)
--backend <name>     auto | mf | dshow | pipewire (any other value is an error)
--help
```

| Example | Build | Run |
|---|---|---|
| `examples/CppColorBar` (C ABI) | `python scripts/build.py target:native,examples` → `dist/release/examples/<rid>/` | `cpp-colorbar.exe --install` in an **elevated** prompt, then `cpp-colorbar.exe` in a **normal** prompt |
| `examples/DotNetColorBar` (C# API) | `python scripts/build.py target:all` (or `dotnet publish examples/DotNetColorBar -c Release -r win-x64 -p:SharpCamRids=win-x64`) | `dist/release/examples/<rid>/dotnet-colorbar.exe`, same options |

Run the install and the camera in two different prompts: the camera must not run elevated (see
[install elevated, run unelevated](windows.md#install-elevated-run-unelevated)). The Media Foundation and the DirectShow
registrations are separate, so `--backend dshow --install` is needed for DirectShow even when Media Foundation is installed.

The C# example publishes with NativeAOT and embeds exactly one native library when you pass `SharpCamRids`, which keeps the
executable small. Without `SharpCamRids` it embeds every library that was staged.

**Logging.** Every line is timestamped. The examples log the probe of the backend (result, capabilities, installed version),
how long `create` and `start` took, where the frame file lives, client count changes, and a statistics line every 5 seconds
(frames per second, push time, clients). They warn when no application has opened the camera 10 seconds after it went live.
The C# example also prints whether it runs elevated. Typical lines:

```text
[12:00:00.100] INFO  probe auto  -> Ok | backend WindowsMediaFoundation | caps NeedsInstall, AdminInstall, DynamicRename, DynamicResize | library 1.0.0 | installed yes (1.0.0) | update required False
[12:00:00.250] INFO  'SharpCam ColorBar (C#)' is live via WindowsMediaFoundation (Ctrl+C to stop)
[12:00:05.260] INFO  WindowsMediaFoundation | frames 151 (30.1/s) | clients 0 | push avg 2.65 ms, max 7.78 ms
```

and when the camera is not installed for the backend:

```text
[12:00:00.050] ERROR not installed for WindowsDirectShow: run `dotnet-colorbar --backend dshow --install` from an elevated prompt once.
```

**Switching the backend.** Pick it with `--backend` at start. While the example runs in a Windows console the keys `m`
(Media Foundation), `d` (DirectShow), `a` (auto), `s` (status) and `q` (quit) switch the running camera without restarting it.
A backend that is not installed is refused and the camera keeps running on the current one; if a switch fails after the old
camera was stopped, the example logs the error and exits (it does not fall back).

Nothing is hidden: the result codes and what to do about them are in [troubleshooting](troubleshooting.md).
