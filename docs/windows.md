# Windows

Contents: [one DLL, three roles](#one-dll-three-roles) - [installation](#installation) -
[install elevated, run unelevated](#install-elevated-run-unelevated) - [Media Foundation](#media-foundation-windows-11) -
[DirectShow](#directshow) - [COM exports](#com-exports) - [registry layout](#registry-layout) - [update and uninstall](#updating-and-uninstalling) -
[32 bit](#32-bit)

## One DLL, three roles

`sharpcam.dll` is a single file with a static CRT (about 300 KB, no dependencies outside Windows itself). Windows loads it
for three different reasons:

| Role | Who loads it | Entry point |
|---|---|---|
| Producer library | your program | the `sharpcam_*` C ABI |
| Media Foundation camera source | `FrameServer` (`LocalService`, session 0) | `DllGetClassObject` for the shared Media Foundation CLSID |
| DirectShow source filter | every application that opens the camera | `DllGetClassObject` for the device's own CLSID |

Imports are kept minimal because the DirectShow role puts the DLL into other people's processes: `kernel32`, `advapi32`,
`ole32` and the C runtime (static). `mfplat.dll` is **delay loaded**, so applications that only use the DirectShow side never load
Media Foundation, and a machine without the Media Feature Pack only fails when a Media Foundation function is actually used
(probe reports `NO_BACKEND` first).

## Installation

Windows services and every application read the registration, so install is machine wide and needs elevation. After it, nothing
needs elevation (except renaming a DirectShow camera), and the camera itself must run **unelevated**
([see below](#install-elevated-run-unelevated)).

`sharpcam_install` (see the [C API functions](c-api.md#functions)):

1. refuses to run unless the process is elevated (`SHARPCAM_ERR_ACCESS_DENIED`);
2. creates `%ProgramData%\SharpCam` with its [ACL](architecture.md#folder-acls);
3. copies the running library to the install folder, default `%CommonProgramFiles%\SharpCam`
   (for example `C:\Program Files\Common Files\SharpCam\sharpcam.dll`). That folder is created with an ACL that gives
   administrators write and **Users, LocalService and ALL APPLICATION PACKAGES read and execute**. This is the reason for a
   system location: FrameServer runs as `LocalService` and cannot reliably load a DLL from a user's `%LocalAppData%`;
4. registers the COM class(es) pointing at that copy;
5. records the library version and hash and the device under `HKLM\SOFTWARE\SharpCam`.

The copy is **swap-safe**: it first writes `sharpcam.dll.new`, renames a differing existing file to `sharpcam.dll.old<tick>`
(Windows allows renaming a loaded DLL but not overwriting it), moves the new file in and sweeps old leftovers. A copy that is
byte-identical is left untouched. If the library is already running from the install folder nothing is copied.

`sharpcam_probe` is the other half: it reads the registration, hashes the registered file and the running library (FNV-1a 64
over the bytes) and returns `UPDATE_REQUIRED` when they differ, `NOT_INSTALLED` when the registration or the registered file
is missing.

## Install elevated, run unelevated

Installing and running the camera are two jobs with two different privilege levels:

| Job | Run it in | How often |
|---|---|---|
| `sharpcam_install` / `sharpcam_uninstall` | an **elevated** process (administrator) | once, short lived: let the process end afterwards |
| `sharpcam_create` / `push_frame` / `start` (the camera itself) | a **normal** process of the user, never "run as administrator" | every time the camera runs |

**Do not run the camera from an elevated process.** Under Windows UAC split-token isolation, an elevated process runs in a
separate logon session / high-integrity security context from normal desktop apps. Because `MFCreateVirtualCamera` uses
`MFVirtualCameraAccess_CurrentUser`, a virtual camera created from an elevated process can be invisible to normal (medium-integrity)
applications like Discord, whereas starting it from a normal process makes it visible to all apps in the user's session.

What this means in practice:

- **Developers:** many keep one elevated terminal for installing. Use it for `--install` only, then run the camera from a second,
  normal terminal. The C# example prints `elevated True` or `elevated False` in its first log line; if it says `True`, other
  applications may not list the camera.
- **Your application:** do the install in a separate elevated step (your installer, or a helper that you start with the `runas`
  verb and that exits when done, for example an `--install-camera` mode) and start the camera from the normal process. Do not
  relaunch your whole application elevated just to install.
- **If you started it elevated by mistake:** stop it and start it again from a normal process. Nothing needs cleaning up, the
  registration is the same either way.
- The frame transport itself does not depend on this: it is keyed by the user's SID, which is the same for elevated and normal
  processes of one user. Only whether *applications list the camera* is affected.

## Media Foundation (Windows 11)

Requires build 22000 or newer and `mfsensorgroup.dll` / `mfplat.dll` (Media Feature Pack on N editions and Server).

### Producer side (`mf_backend.cpp`)

`sharpcam_start` does the following:

1. initializes COM (multithreaded) if the thread is not initialized, and `MFStartup(MF_VERSION, MFSTARTUP_LITE)`;
2. resolves `MFCreateVirtualCamera` from `mfsensorgroup.dll` at runtime;
3. creates the virtual camera with

   | Parameter | Value |
   |---|---|
   | type | `MFVirtualCameraType_SoftwareCameraSource` |
   | lifetime | `MFVirtualCameraLifetime_Session` (removed automatically when the process ends) |
   | access | `MFVirtualCameraAccess_CurrentUser` (so no elevation is needed) |
   | name | the friendly name |
   | source id | `{5E3B6F52-0C1D-4C7A-9D2B-8A4F1E6C7B30}` (the shared SharpCam source CLSID) |
   | category | `KSCATEGORY_VIDEO_CAMERA` |

4. sets two string attributes on the virtual camera: the **device UUID** and the **user's SID** (GUID keys in `win_ids.h`);
5. calls `IMFVirtualCamera::Start`.

`sharpcam_stop` calls `Stop` and `Remove`. `sharpcam_rename` removes and re-creates the camera under the new name. Any number of
cameras can run at the same time: each has its own id, shared memory file and virtual camera object, all served by the one
registered source class. A name or id collision surfaces as `SHARPCAM_ERR_BUSY`.

### Consumer side (`mf_source.cpp`), runs inside FrameServer

FrameServer creates the registered CLSID, which is an **activator**:

- `Activator` implements `IMFActivate` (forwarding `IMFAttributes` to a real attribute store) and `IPersistStream` (it can be
  serialized together with its attributes). `ActivateObject` builds the media source from the attributes it received.
- Before anything else the source reads the two attributes and **validates** them: the SID must look exactly like a SID and the
  UUID exactly like a UUID, because they become part of a file path (`%ProgramData%\SharpCam\<sid>\<uuid>.shm`). Anything with
  separators, `..`, wrong length or characters is rejected (`E_INVALIDARG`). Missing attributes give `MF_E_ATTRIBUTENOTFOUND`
  and a line on `OutputDebugString`.
- `MediaSource` (`IMFMediaSourceEx`, `IMFGetService`, `IKsControl`, `IMFSampleAllocatorControl`) is a live source with one
  stream. It handles `Start` (queues `MENewStream`/`MEUpdatedStream` and `MESourceStarted`), `Stop`, `Shutdown`; `Pause` is
  `MF_E_INVALID_STATE_TRANSITION` (live). Camera controls are not offered: `IKsControl` answers
  `ERROR_SET_NOT_FOUND`.
- `MediaStream` (`IMFMediaStream2`) advertises NV12 modes starting with the producer's configured default resolution and frame
  rate (e.g. `1280x720 @ 30 fps` or `1920x1080 @ 60 fps`), followed by the standard sizes (`1280x720`, `1920x1080`, `640x480`,
  `640x360`, `960x540`, `320x240`, plus 30 fps variants if the producer uses another rate), and adopts the type the pipeline selects.

  It follows the Media Foundation pull contract: a sample is produced for each `RequestSample` token (and carries it in
  `MFSampleExtension_Token`), paced by a high-resolution waitable timer at the negotiated frame rate; with no outstanding request
  no sample is produced. Sample time comes from `MFGetSystemTime`.
- Frames come from `FrameFeeder` (see [architecture](architecture.md#the-consumer-side)), so a producer that starts late or restarts
  is picked up within half a second.
- `sharpcam_client_count` is 1 while FrameServer is actively streaming (from the first frame pulled until `Stop` / `Shutdown`,
  which immediately closes `FrameFeeder` and releases the reader slot). FrameServer multiplexes all applications onto one source,
  so the count is 0 or 1.

### Verification notes

The Media Foundation source is tested both in-process (`tests/test_windows_backends.cpp`) and end-to-end on Windows 11 (build 26200,
x64) with FrameServer forwarding the device UUID and user SID attributes to the source and delivering live video to desktop apps.
Remember to run the camera [unelevated](#install-elevated-run-unelevated).

## DirectShow

DirectShow filters are discovered through the registry and created in the **application's** process, so the filter is as small
and conservative as possible. It is written without the DirectShow base classes (they are not part of the Windows SDK).

### Registration

For a device with UUID `{U}` and friendly name `N` the installer writes:

```text
HKLM\SOFTWARE\Classes\CLSID\{U}                                   (default) = N
HKLM\SOFTWARE\Classes\CLSID\{U}\InprocServer32                    (default) = C:\Program Files\Common Files\SharpCam\sharpcam.dll
                                                                  ThreadingModel = Both
HKLM\SOFTWARE\Classes\CLSID\{860BB310-5D01-11d0-BD3B-00A0C911CE86}\Instance\{U}
                                                                  CLSID = {U}
                                                                  FriendlyName = N
```

`{860BB310-...}` is `CLSID_VideoInputDeviceCategory`, so the device appears when an application enumerates video capture
devices. The filter's CLSID **is** the device UUID, which is how one prebuilt DLL serves any device: `DllGetClassObject(clsid)`
learns which device it is from the CLSID alone. It only answers for CLSIDs that `sharpcam_install` registered
(`HKLM\SOFTWARE\SharpCam\Devices\<uuid>`) and returns `CLASS_E_CLASSNOTAVAILABLE` for anything else. No `FilterData` blob is
written; applications that enumerate through the system device enumerator find the device without it.

### The filter

- `IBaseFilter` + `IAMFilterMiscFlags` (`AM_FILTER_MISC_FLAGS_IS_SOURCE`). `GetState` returns `VFW_S_CANT_CUE` while paused: a live
  source cannot preroll, so graphs do not wait for data.
- One output pin `Capture` implementing `IPin`, `IAMStreamConfig` and `IKsPropertySet` (answers `AMPROPERTY_PIN_CATEGORY` with
  `PIN_CATEGORY_CAPTURE`, so applications treat it as a capture pin).
- **Media types**: NV12, YUY2 and RGB32, each in the producer's announced size (when the producer is already running, otherwise
  1280x720) followed by 1920x1080, 1280x720, 640x480 and 640x360 (duplicates removed), at the announced frame rate (default
  30 fps). RGB32 is a bottom-up DIB unless the connecting type has a negative height. `IAMStreamConfig` exposes the same list
  with `VIDEO_STREAM_CONFIG_CAPS`.
- **Connection**: `Connect` accepts a fully specified type, a partial one (only a subtype and/or size) or none; it negotiates the
  allocator with the downstream pin (`IMemInputPin`, the filter's own `CLSID_MemoryAllocator` when the peer has none, at least
  four buffers).
- **Streaming**: when the graph pauses or runs, a thread delivers one sample per frame on an absolute schedule (no drift; a
  thread that falls far behind skips ahead instead of bursting). Time stamps follow the graph clock while running when the graph
  provided one, otherwise a monotonic clock.
- **Format conversion** to YUY2 and RGB32 happens in the filter, from the shared NV12 frame.
- Stopping the graph decommits the allocator, which unblocks a pending `GetBuffer`, then joins the thread.

### Behavior notes

- `sharpcam_start` / `sharpcam_stop` do nothing for DirectShow: the device exists while it is installed. An application that
  opens it while no producer runs gets black.
- `sharpcam_rename` writes `FriendlyName` under `HKLM` and therefore needs elevation. It does not report
  `SHARPCAM_CAP_DYNAMIC_RENAME`.
- Applications that cache their device list need to be restarted after install or rename; that is a property of those
  applications.
- `sharpcam_client_count` counts live filter instances that have the transport open (up to 32). A filter holds its slot from the
  moment it connects to the transport (at creation if the producer is already running) until it is released, so an
  application that only creates the filter briefly to list its formats shows up for that moment too.

### Verification notes

The DirectShow filter is tested in-process (`tests/test_windows_backends.cpp`) against a test receiver pin for NV12, YUY2, and
RGB32, but has not yet been tested end-to-end inside third-party DirectShow host applications (Chrome, OBS, GraphEdit).

## COM exports

| Export | Behavior |
|---|---|
| `DllGetClassObject` | Media Foundation CLSID: class factory for the activator. Any other CLSID: only if the device is registered (see above), class factory for a DirectShow filter. |
| `DllCanUnloadNow` | Always `S_FALSE`. The DLL also hosts the C ABI of whatever process holds it, and Media Foundation/FrameServer unload races are avoided entirely. |
| `DllRegisterServer` / `DllUnregisterServer` | `regsvr32 sharpcam.dll` (elevated) registers/removes the shared Media Foundation class at the DLL's current location. Per-device registration is `sharpcam_install`'s job. |

The exports are declared in `src/Native/api/sharpcam.def` (so they are undecorated on x86); the C ABI uses `__declspec(dllexport)`.

## Registry layout

```text
HKLM\SOFTWARE\SharpCam                       Version  = "1.0.0"
                                             Hash     = FNV-1a 64 of the installed library, 16 hex digits
                                             Path     = the installed library
HKLM\SOFTWARE\SharpCam\Devices\<uuid>        Backend  = 1 (MF) or 2 (DirectShow)
                                             Name     = friendly name at install time
HKLM\SOFTWARE\Classes\CLSID\{5E3B6F52-0C1D-4C7A-9D2B-8A4F1E6C7B30}   shared Media Foundation source class
HKLM\SOFTWARE\Classes\CLSID\{<uuid>}                                  one DirectShow device class per device
HKLM\SOFTWARE\Classes\CLSID\{860BB310-...}\Instance\{<uuid>}          DirectShow device entry
```

A 32-bit library (`sharpcam_x86.dll`) writes into the 32-bit registry view (`WOW6432Node`) automatically, which is where 32-bit
applications look.

## Updating and uninstalling

- **Update:** ship the new library with your program and call `sharpcam_install` again (elevated). It swaps the registered copy
  (see above) without needing FrameServer or applications to close first. `probe` returns `UPDATE_REQUIRED` until you do.
  Layout changes of the shared memory are versioned (`layout_version`); a reader that finds a different layout refuses it.
- **Uninstall:** `sharpcam_uninstall` (elevated) removes the device. With the last device it also removes the Media Foundation
  class, the registry bookkeeping and the library file (which stays if something still has it loaded).
- Stale `*.old<tick>` files from updates are swept at the next install.

## 32 bit

Build `sharpcam_x86.dll` from the `win-x86` preset. It is the same source; run `sharpcam_install` from a 32-bit process (for
example the 32-bit `cpp-colorbar.exe`) to register it for 32-bit DirectShow applications. A 64-bit and a 32-bit library coexist:
each registers into its own registry view and its own file name (`sharpcam.dll` / `sharpcam_x86.dll`).
