# Testing

Contents: [running the tests](#running-the-tests) - [what is covered](#what-the-automated-tests-cover) -
[how the in-process tests work](#how-the-in-process-integration-tests-work) - [manual verification](#manual-verification) -
[diagnostics](#diagnostics)

## Running the tests

```text
python scripts/test.py                        (or: ctest --preset win-x64)
.temp\cmake\win-x64\bin\sharpcam_tests.exe    (prints every test and every failed check)
```

The harness is a single header (`tests/check.h`): `TEST(name)` registers a test, `CHECK`, `CHECK_EQ` and `CHECK_NEAR` record
failures, the exit code is 0 only when nothing failed. There are no third party dependencies.

Current counts: **35 tests on Windows** (x64 and x86), **22 on Linux** (the platform neutral ones; the Windows transport and
backend tests are not built there).

## What the automated tests cover

| File | Tests | Covers |
|---|---|---|
| `test_pixel.cpp` | 11 | BGRA/RGBA to NV12 for white, black, red, green and blue (BT.601 limited range, tolerance 1); RGBA and BGRA give identical NV12; NV12 to BGRA round trip and bottom-up flip; YUY2 round trip keeps both planes; NV12 with padding and separate planes; frame validation (odd sizes, missing data, short strides, unknown format); equal-size fit is a copy; letterboxing keeps the aspect ratio and leaves neutral-chroma black borders; nearest-neighbor scale up; black is Y 16 / UV 128 |
| `test_uuid.cpp` | 3 | canonical and braced UUIDs normalize to lower case; wrong length, no dashes, non-hex, path-like input and unbalanced braces are rejected |
| `test_abi.cpp` | 8 | struct layout (`static_assert` on offsets and sizes, including the table the .NET side checks), ABI version, result names, argument validation of `probe` and `create` (null, undersized `struct_size`, bad id, empty name, odd sizes, width above max), probe fills `info` even when not ready, a backend of the other OS is `UNSUPPORTED_OS`, null handles, `last_error` truncation and size query |
| `test_shm.cpp` (Windows) | 8 | frame round trip and hot resolution change; frames larger than the capacity are refused; live reader counting incl. release by closing a handle and slots given back after probing; a second producer for the same id is `BUSY` and does not damage the first; a reader sees `producer_closed`; a reader cannot open a non-existent producer or a path trick; **seqlock stress** (a writer changing size on every frame against a reader that verifies every byte: millions of frames written, hundreds of thousands read, zero torn); SID/UUID text validation |
| `test_acl.cpp` (Windows) | 3 | all three SDDL strings parse; base folder, `<sid>` folder and the created `.shm`/`.readers` files carry the intended ACEs (LocalService and ALL APPLICATION PACKAGES read only, owner read/write, other users nothing); an existing folder is accepted again; a junction in place of the user folder is refused |
| `test_windows_backends.cpp` (Windows) | 2 | **Media Foundation source** created through the DLL's `DllGetClassObject`: activation without attributes, with a path-trick device id and with a path-trick SID all fail; with valid attributes it starts, queues `MENewStream`/`MESourceStarted`, delivers black before the first frame, then frames bit-exact, scaled, and letterboxed; time stamps do not go backwards; the producer sees one reader; it stops cleanly. **DirectShow filter**: `GetState` is `VFW_S_CANT_CUE`, `IAMFilterMiscFlags`, `IAMStreamConfig` capabilities, pin category, connect+run delivers NV12, YUY2 (Y U Y V) and RGB32 (opaque grey) samples to a test receiver, a foreign media type is refused |

The Media Foundation test is skipped (with a message) on machines without `mfplat.dll`, for example Windows Server images
without the feature.

## How the in-process integration tests work

Nothing in the test run registers anything or needs elevation:

- `%ProgramData%` is redirected to a scratch folder for the test process, so the transport files, the `%ProgramData%\SharpCam`
  folder and its ACLs are created for real, but in a throwaway place.
- The Media Foundation source is reached exactly as FrameServer does it, through the exported `DllGetClassObject` of the
  freshly built DLL, then `IMFActivate::ActivateObject`, `Start`, `GetEvent`, `RequestSample`. The test is the pipeline.
- The DirectShow filter object is compiled into the test executable (it is not exported) and connected to a small receiver pin
  implemented in the test.

What this can not show is whether Windows' own components (FrameServer, the DirectShow system device enumerator, real
applications) accept and load these objects. That is the manual part.

## Manual verification

Use **two prompts** on Windows: an elevated one for `--install` / `--uninstall` only, and a normal one for running the camera
([why](windows.md#install-elevated-run-unelevated)).

### Windows 11, Media Foundation

1. In an **elevated** prompt: `cpp-colorbar.exe --install`. Expect `installed` in the log. (`%CommonProgramFiles%\SharpCam\sharpcam.dll`
   exists; `HKLM\SOFTWARE\Classes\CLSID\{5E3B6F52-0C1D-4C7A-9D2B-8A4F1E6C7B30}\InprocServer32` points at it.) Close that prompt.
2. In a **normal, non-elevated** prompt: `cpp-colorbar.exe`. Expect a `probe auto -> SHARPCAM_OK` line and
   `'SharpCam ColorBar (C++)' is live via media-foundation`. `cpp-colorbar.exe --status` shows what is installed for each backend.
3. Open the Windows Camera app, Discord or a browser's camera test page and select "SharpCam ColorBar (C++)".

| You see | Meaning |
|---|---|
| Color bars with a moving, blinking marker | Everything works, including FrameServer forwarding the device id and user SID. The client counter in the example reads 1. |
| The camera in the list, but no picture / an error | The source was loaded but did not start streaming. Run [DebugView](https://learn.microsoft.com/sysinternals/downloads/debugview) with "Capture Global Win32" and look for lines starting with `SharpCam:`. "activated without the device id / user SID attributes" or "rejected a malformed device id / user SID" indicates an attribute delivery or validation failure. |
| The camera is missing from the list | `Start` failed (the example prints why), the app caches its list (reopen it), or **the camera runs elevated**: start it from a normal prompt. |
| `ERR_ACCESS_DENIED` while installing | The prompt was not elevated. |

Further checks: run two instances with different `--id`/`--name` (both visible at once); `Ctrl+C` removes the camera; change
`--name` between runs; push a different resolution (edit the example) and watch the picture letterbox; kill the process and
confirm the camera disappears (session lifetime).

### Windows, DirectShow (also on Windows 11)

1. `cpp-colorbar.exe --backend dshow --install` (elevated prompt, then close it).
2. `cpp-colorbar.exe --backend dshow` (normal prompt). Restart applications that were open before the install, they read
   their DirectShow device list at startup.
3. Use GraphEdit / GraphStudioNext: Insert Filters, "Video Capture Sources", "SharpCam ColorBar (C++)"; connect its pin to a
   renderer and run. Then try OBS "Video Capture Device" and a browser. Try the 32-bit library with a 32-bit application.

### Linux, PipeWire

1. On a desktop with PipeWire running: `cpp-colorbar` (no install step).
2. `pw-cli ls Node` shows `sharpcam.6f1c0c3e-...`; `pw-top` shows it cycling once a consumer is linked.
3. Consume it with something that reads PipeWire video: OBS ("Video Capture Device (PipeWire)"), `gst-launch-1.0 pipewiresrc
   target-object=sharpcam.6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11 ! videoconvert ! autovideosink` (the property is called
   `path` in older GStreamer versions), or a browser camera test through the portal.
4. Rename (`--name` differs between runs, or call `Rename`), push another size, stop pushing (the picture must stay).

## Diagnostics

| Need | How |
|---|---|
| Why a call failed | `sharpcam_last_error(NULL, ...)` on the same thread, or the exception message in C# |
| What the Windows machine looks like | `reg query HKLM\SOFTWARE\SharpCam /s`, and the files under `%ProgramData%\SharpCam\<sid>\` |
| What FrameServer / the source says | DebugView, filter `SharpCam:` |
| Who is reading the camera | `sharpcam_client_count` (the examples print it every second) |
| Which library an app really loaded | Process Explorer / `tasklist /m sharpcam.dll`; `SharpCamRuntime.NativeLibraryPath` in C# |
| PipeWire side | `pw-cli ls Node`, `pw-dump`, `pw-top` |
