# Troubleshooting

Start with the message: every failing call explains itself through `sharpcam_last_error` (C, on the same thread) or the
`SharpCamException` message / `SharpCamInfo.Message` (C#). The tables below map codes and symptoms to causes.

Contents: [result codes](#by-result-code) - [symptoms](#by-symptom) - [.NET](#net-specific) - [Windows specifics](#windows-specifics) -
[Linux specifics](#linux-specifics) - [collecting information](#collecting-information-for-a-bug-report)

## By result code

### `SHARPCAM_ERR_NOT_INSTALLED` (Windows)

`SharpCam is not installed for this device (run sharpcam_install elevated)`, or
`the registered library '...' is missing, run sharpcam_install again`, or from `create`:
`SharpCam is not installed on this machine (run sharpcam_install elevated once)`.

Run `sharpcam_install` / `VirtualCamera.Install` from an elevated process, once per machine for Media Foundation and once per
device id for DirectShow. If it was installed before, the registered file may have been deleted (a cleanup tool, an uninstalled
product): install again.

### `SHARPCAM_ERR_UPDATE_REQUIRED` (Windows)

`the installed library '...' differs from the one in use, run sharpcam_install again`. The registered copy under
`%CommonProgramFiles%\SharpCam` is another build than the one your program loaded. Run install again (elevated). `create` still works
in this state; `probe` just tells you.

### `SHARPCAM_ERR_ACCESS_DENIED`

| Message | Cause |
|---|---|
| `sharpcam_install needs an elevated (administrator) process` (also uninstall) | start the process elevated, or use an installer |
| `renaming a DirectShow camera needs an elevated process` | DirectShow names live in `HKLM`; use the Media Foundation backend for runtime renames or elevate |
| `'...' is not owned by the current user or is a link, refusing to use it` | `%ProgramData%\SharpCam\<your sid>` was created by someone else or is a junction. Inspect it; delete it (elevated) if it is not legitimate |
| `registry: ... failed (error 5)` | the elevation check passed but `HKLM` writes were still refused (policy / security software) |

### `SHARPCAM_ERR_BUSY`

| Message | Cause |
|---|---|
| `a camera with this id is already running` | another process (or another handle in this one) is producing the same id for this user. Stop it or use another id |
| `... a camera with this name or id already exists` (Media Foundation) | a virtual camera with this name exists, often a leftover of a process that is still alive |
| `cannot open '...' (error 32)` | the transport file is locked by something else (antivirus holding it); retry |

### `SHARPCAM_ERR_NO_BACKEND`

| Message | Cause |
|---|---|
| `Media Foundation virtual camera support (mfsensorgroup.dll) is not available ...` / `mfplat.dll is not available ...` | Windows N edition or Windows Server without Media Foundation: install the Media Feature Pack / the `Server-Media-Foundation` feature |
| `libpipewire-0.3.so.0 could not be loaded ...` | install PipeWire (`libpipewire-0.3-0`) |
| `the installed PipeWire is too old, symbol pw_stream_trigger_process is missing` | upgrade to PipeWire 0.3.50 or newer |
| `no PipeWire daemon is reachable: ...` | the daemon is not running for this user session; `systemctl --user status pipewire`; check `XDG_RUNTIME_DIR` (printed in the message) |
| `PipeWire refused the camera node: ...` | the daemon rejected the node; the message carries its reason |

### `SHARPCAM_ERR_UNSUPPORTED_OS`

`the Media Foundation virtual camera needs Windows 11 (build 22000+), this is build N`: use `Auto` (it picks DirectShow below build
22000) or ask for DirectShow. Or a Windows backend was requested on Linux / the PipeWire backend on Windows. In C#: `SharpCam has
no native library for <OS> <arch>` means this build of `SharpCam.dll` did not embed that platform.

### `SHARPCAM_ERR_INVALID_ARG`

The message names the argument: `device id must be a UUID like xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx`,
`friendly_name must not be empty`, `frame width and height must be even`, `32 bit stride is smaller than width * 4`,
`frame WxH is larger than the configured maximum` (raise `max_width`/`max_height` at `create`), `width, height, max_width and
max_height must be even and non zero`, `frame rate above 240 fps`.

### `SHARPCAM_ERR_ABI_MISMATCH`

A `struct_size` is smaller than the library expects: the caller was built against an older header than the library it loaded.
Rebuild against the matching `sharpcam.h`. In C#: the managed structs differ from the native layout, which means `SharpCam.dll`
and the native library come from different releases (for example `SetNativeLibraryPath` pointing at an old build).

## By symptom

| Symptom | Likely cause and fix |
|---|---|
| The camera is not in the application's list (but the producer runs and logs no error) | **The producer runs elevated** ("run as administrator", or started from an elevated terminal). Stop it and start it again from a normal process; install is the only step that needs elevation ([why](windows.md#install-elevated-run-unelevated)). The C# example prints `elevated True` when this is the case. |
| The camera is not in the application's list | `Start` was not called or failed; **Media Foundation cameras only exist while your process runs**; the application caches its device list (reopen it); DirectShow only: the application is 32 bit and no `sharpcam_x86.dll` was installed |
| The camera appears but shows black | no frame was pushed yet (by design: black until the first push); the producer runs as another user than the application expects (the folder is per user SID); on Windows 11 FrameServer could not read the transport (check DebugView for `SharpCam:` lines); the producer was started after the application and the first `0.5 s` reconnect has not happened yet |
| The picture is frozen | the producer stopped pushing: that is the latch working as designed (the last frame stays). Push a new one |
| Wrong colors (blue and red swapped) | BGRA vs RGBA mix-up: BGRA is bytes `B G R A`, the usual Windows bitmap |
| Colors slightly washed or too contrasty in a viewer | the output is BT.601 limited range; a viewer assuming BT.709 or full range shows small shifts. This is a fixed property of the output format |
| The picture has black bars | the pushed aspect ratio differs from the stream the application chose: it is letterboxed, never stretched. Push the aspect ratio you want, or announce it with `width`/`height` |
| Resolution changes cause a flash of black bars | the consumer keeps its negotiated size and rescales; push consistent sizes if that bothers you |
| Low frame rate in the application | the producer pushes slower than the consumer's rate (the last frame repeats), or conversion is the bottleneck: push NV12 to skip converting, lower `max_width`/`max_height` |
| `sharpcam_client_count` stays 0 | no application has opened the camera yet; on Windows 11 it becomes 1 once FrameServer pulled a frame |
| The camera shows an old name after `Rename` | DirectShow: needs elevation and the application re-reading its device list; Media Foundation re-creates the camera, applications that were using it see it disappear |
| Two cameras with the same name | give every camera its own id and name; Media Foundation reports a name collision as `BUSY` |

## .NET specific

| Problem | Fix |
|---|---|
| `SharpCamException ... NoBackend: The native SharpCam library could not be loaded` | the extracted file failed to load: wrong architecture (a 32-bit process on a package that only embeds x64), blocked by security software, or a `noexec` cache folder on Linux. Use `SharpCamRuntime.SetNativeLibraryPath` or fix the folder (`XDG_CACHE_HOME`) |
| `This build of SharpCam.dll does not contain the native library for win-x86` | embed it: run `python scripts/build.py arch:x64,x86 target:native,dotnet` (stages into `.temp/native/release/win-x86`), or run as 64-bit |
| `SharpCamRuntime.SetNativeLibraryPath` throws `InvalidOperationException` | call it before the first use of any SharpCam API |
| Build error `SharpCam: no native library to embed` | build the native library and run the CMake `stage` target, or set `SharpCamNativeDir` |
| NativeAOT publish cannot link | the NativeAOT toolchain (Visual Studio C++ tools, or `clang` + `zlib1g-dev` on Linux), and `vswhere.exe` must be reachable (see [building](building.md#windows)) |
| Publishing a single-file app and the library is not found next to it | it is not supposed to be: the library is extracted into the user cache, not next to the executable |

## Windows specifics

- **Where things are.** Library copy: `%CommonProgramFiles%\SharpCam\sharpcam.dll` (or your `install_dir`). Registration:
  `HKLM\SOFTWARE\SharpCam` and `HKLM\SOFTWARE\Classes\CLSID\{...}` (see [windows.md](windows.md#registry-layout)). Frames:
  `%ProgramData%\SharpCam\<sid>\<uuid>.shm` and `.readers`. All of them can be inspected and, if everything else fails, deleted
  by an administrator; the next `install`/`create` rebuilds them.
- **Updating while apps use the camera.** `sharpcam_install` renames the loaded old file out of the way and puts the new one
  in place, so it succeeds while FrameServer or applications still hold the old copy; they keep running the old code until they
  reload the DLL (reopen the camera / restart the application). `*.old<tick>` leftovers are removed at the next install.
- **After a crash.** The frame files stay behind; the next producer with that id re-initializes them. Locks held by the dead
  process are released by Windows, so the id is free immediately.
- **Running elevated or not.** Install elevated, run the camera **not** elevated (otherwise normal desktop apps may not list
  the camera; see [install elevated, run unelevated](windows.md#install-elevated-run-unelevated)).
  The frame transport is keyed by the user's SID, which is the same for elevated and normal processes of one user, so that part
  is not the problem. "Run as a different user" is a different SID and therefore a different, invisible-to-each-other transport.
- **Antivirus / EDR.** The DLL is loaded by FrameServer and into applications; unsigned DLLs may be blocked by strict policies.
  Sign the library (Authenticode) for production use.

## Linux specifics

- `NO_BACKEND` right after boot or in a container usually means there is no PipeWire session. Containers need the PipeWire
  socket (`$XDG_RUNTIME_DIR/pipewire-0`) mapped in.
- Flatpak/Snap sandboxed consumers see PipeWire nodes through the portal; whether a sandboxed application lists the node is up to
  the portal policy, not to SharpCam.
- The extracted .NET library lives in `~/.cache/sharpcam/<version>-<hash>/`; deleting it is always safe.

## Collecting information for a bug report

1. The exact result name and message (`sharpcam_result_name`, `sharpcam_last_error`).
2. `SharpCamInfo` / `sharpcam_info` from `probe`: backend, caps, installed, update required, both versions.
3. Windows: OS build (`winver`), elevated or not, the DebugView log (filter `SharpCam:`), `reg query HKLM\SOFTWARE\SharpCam /s`,
   a directory listing of `%ProgramData%\SharpCam\<sid>`.
4. Linux: `pw-cli ls Node`, `pw-cli info 0`, the PipeWire version (`pipewire --version`).
5. The application you tried it with and its version.
