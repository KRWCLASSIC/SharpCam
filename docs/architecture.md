# Architecture

Contents: [overview](#overview) - [components](#components) - [data flow](#data-flow) -
[the shared memory transport](#the-shared-memory-transport-windows) - [the consumer side](#the-consumer-side) -
[backend selection](#backend-selection) - [error handling](#error-handling) - [design decisions](#design-decisions)

## Overview

```text
 your program                                              other applications
 ------------                                              ------------------
 C / C++ / Python / C#                                     Teams, Zoom, Chrome, OBS ...
        |                                                            ^
        |  sharpcam_push_frame (BGRA/RGBA/YUY2/NV12)                 |
        v                                                            |
 +-------------------+  Windows   +--------------------------+   +------------------------+
 | sharpcam.dll /    |----------->| %ProgramData%\SharpCam\  |-->| FrameServer (Win 11)   |-- Media Foundation source
 | libsharpcam.so    |  NV12 in   |  <user-sid>\<uuid>.shm   |   | loads sharpcam.dll     |
 | (producer)        |  shared    |  (file-backed ring)      |   +------------------------+
 |                   |  memory    |                          |-->| any app, DirectShow    |-- DirectShow filter
 |                   |            +--------------------------+   | loads sharpcam.dll     |   (same DLL)
 |                   |  Linux
 |                   |----------------------------------------->  PipeWire daemon -- Video/Source node
 +-------------------+  (stream created in-process, frame copied per cycle)
```

One native binary per OS contains everything: the C ABI producer, and on Windows also the COM entry points
(`DllGetClassObject` ...) so the same file is the Media Foundation source and the DirectShow filter. The C# package is only
a loader and a typed wrapper around the C ABI.

## Components

| Path | Role |
|---|---|
| `src/Native/include/sharpcam/sharpcam.h` | The public ABI. |
| `src/Native/api/api.cpp` | Implements the C ABI: validates arguments and structs, canonicalizes ids, dispatches to the OS backend, keeps per-handle errors. No exception crosses it. |
| `src/Native/api/win_platform.cpp` | Windows: backend resolution, probe, install, uninstall (registry + file copy), backend factory. |
| `src/Native/api/win_com.cpp`, `sharpcam.def` | COM exports: `DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer`, `DllUnregisterServer`. |
| `src/Native/api/linux_platform.cpp` | Linux: backend resolution, probe, factory. |
| `src/Native/common/pixel.*` | Converters BGRA/RGBA/YUY2/NV12 to NV12, NV12 to YUY2/BGRA, nearest-neighbor fit with letterbox, black. |
| `src/Native/common/shm.*` | The Windows frame transport (producer, reader), paths, folder ACLs. |
| `src/Native/common/win_acl.h` | Every SDDL string used for folders. |
| `src/Native/common/winutil.*` | UTF-8/UTF-16, elevation check, OS build, module path, file hash, monotonic clock. |
| `src/Native/common/uuid.h`, `error.*` | Strict UUID parsing, thread-local last error. |
| `src/Native/backends/win_common/` | `WinBackendBase` (producer side shared by both Windows backends), `FrameFeeder` (consumer side shared by both consumers), `ComObject` helper. |
| `src/Native/backends/win_mf/` | `mf_backend.cpp` (the `IMFVirtualCamera` owner) and `mf_source.cpp` (the media source FrameServer loads). |
| `src/Native/backends/win_dshow/` | `dshow_backend.cpp` and `dshow_filter.cpp` (a DirectShow filter written without the base classes). |
| `src/Native/backends/linux_pipewire/` | The PipeWire backend, loaded with `dlopen`. |
| `src/DotNet/` | The managed package: loader, P/Invoke, `VirtualCamera`. |

## Data flow

1. The caller invokes `sharpcam_push_frame`. The library validates the frame and converts it to **NV12**:
   - Windows: directly into the next free slot of the shared memory ring (no intermediate copy).
   - Linux: into a scratch buffer, then fitted into the stream-sized latched frame under a mutex.
2. The new frame becomes the *latest*. Nothing is queued: consumers only ever want the newest picture, so an older frame that
   was not read yet is simply overwritten.
3. Each consumer runs its own clock. Every tick it takes the latest frame, fits it to the size it negotiated (copy, or nearest
   neighbor scale with letterbox) and delivers a sample. If the producer stops pushing, the same frame is delivered again:
   that is the "last frame latch" that makes a static picture cost nothing.
4. Before the first push (or when no producer exists yet) consumers deliver black.

All formats collapse to one internal format (NV12, BT.601 limited range) on purpose: consumers never convert from other pixel
layouts and stay small, because the code that gets loaded into other people's processes is the part that matters most.

## The shared memory transport (Windows)

### Why a file

FrameServer runs as `LocalService` in session 0. It cannot open the producer's `Local\` objects, and a normal user cannot create
`Global\` objects (`SeCreateGlobalPrivilege`). A file-backed mapping needs neither: after a one-time elevated install creates
the folder, an unelevated producer, FrameServer and applications in any session can map the same file.

### Files

```text
%ProgramData%\SharpCam\                         created by sharpcam_install (ACL below)
%ProgramData%\SharpCam\<user-sid>\              created by the producer, one per user
%ProgramData%\SharpCam\<user-sid>\<uuid>.shm      frame ring: producer read/write, readers read only
%ProgramData%\SharpCam\<user-sid>\<uuid>.readers  byte-range locks only (the file stays empty)
```

Both files are opened with full sharing (`READ | WRITE | DELETE`), the `.shm` with `FILE_ATTRIBUTE_TEMPORARY` (the lazy writer
does not flush hot frames to disk), `OPEN_ALWAYS`, and **never shrunk** while mapped. Reparse points and directories are
rejected on every open. Opening retries for about a second on "access denied" / "sharing violation", which is what Windows
reports while a reader still has a just-deleted file open (a restarted producer reusing the same id).

### Layout of `<uuid>.shm`

The file is `header page + 2 x slot capacity` bytes. The slot capacity is `max_width * max_height * 3 / 2` rounded up to 4 KiB
(about 12.4 MB per slot at 3840 x 2160, 25 MB per file).

```text
Header (page aligned, little endian, lock free atomics)
  magic 'SCAM' (written last, so a half-initialized header is never accepted)
  layout_version = 1, header_size, slot_count = 2, slot_capacity
  slot_offset[2]
  max_width, max_height, def_width, def_height, fps_num, fps_den    (what the producer announced)
  latest              0 = no frame yet, else (slot index + 1) of the newest complete frame
  producer_closed     set when the producer shuts down cleanly
  frames_written
  SlotHeader[2]
     seq              odd while the producer writes, even when stable   (seqlock counter)
     frame_id, timestamp_ns
     width, height, format (NV12), stride_y, stride_uv, data_size       (per slot!)
Slot payload: Y plane (stride_y * height) followed by UV plane (stride_uv * height / 2); the producer uses stride = width.
```

### Seqlock protocol

Writer (single producer, serialized by the library):

1. pick the slot readers are not looking at (`latest % 2`; first frame slot 0)
2. `seq.store(seq + 1, relaxed)` (odd) then a release fence
3. write width/height/strides, then the pixel data
4. `seq.store(seq + 2, release)` (even), then `latest.store(slot + 1, release)`

Reader:

1. `latest.load(acquire)`; 0 means no frame
2. `s1 = seq.load(acquire)`; if odd, retry
3. if the `frame_id` equals the last one seen, nothing to do
4. validate the slot metadata against the mapped size (a header that does not fit is ignored), `memcpy` the planes
5. acquire fence, `s2 = seq.load(relaxed)`; if `s1 != s2` the slot was overwritten while copying, retry (up to 8 times)

Because the per-slot metadata lives *inside* the seqlock window, a resolution change can never produce a frame whose pixels
come from one size and whose width/height from another. The test `shm_seqlock_never_returns_a_torn_frame` changes size on every
frame and checks every byte of every frame it reads.

### Counting readers (`<uuid>.readers`)

Every reader claims one of 32 byte positions with an exclusive, fail-immediately `LockFileEx` lock on its own handle and holds
it while it reads. `sharpcam_client_count` tries to lock each position itself: a position it can lock is free (and is
**unlocked again immediately**), one that fails with `ERROR_LOCK_VIOLATION` is taken. The kernel releases locks when a handle
closes, so a reader that crashes disappears from the count at once, with no heartbeats and no process inspection. The producer
holds one more byte (offset 4096) for its whole life, which is what makes a second producer with the same id fail with
`SHARPCAM_ERR_BUSY`. A reader only needs read access to take these locks.

### Folder ACLs

| Folder | Who | Access |
|---|---|---|
| `%ProgramData%\SharpCam` | SYSTEM, Administrators | full |
| | Users | read/execute + create sub folders (their own `<sid>` folder) |
| | LocalService, ALL APPLICATION PACKAGES | read/execute (traverse) |
| `...\<user-sid>` | SYSTEM, Administrators, that user | full, inherited by the files |
| | LocalService (FrameServer), ALL APPLICATION PACKAGES | read/execute, inherited |

So the producer can write its files, FrameServer and sandboxed apps can read them, and nobody else can write them. The producer
checks, before using an existing `<sid>` folder, that it is a plain directory (not a junction or link) and that its **owner** is
that user, Administrators or SYSTEM: Users may create sub folders in the base folder, so someone else could try to pre-create
yours. The strings are in `src/Native/common/win_acl.h`; `tests/test_acl.cpp` verifies the resulting ACLs on real files, and that a
junction in place of the folder is refused.

## The consumer side

`FrameFeeder` is the consumer half used by both Windows consumers (Media Foundation source in FrameServer, DirectShow filter in
an application):

- opens the transport lazily and **reconnects** every 500 ms while it is closed or the producer flagged `producer_closed`
  (a restarted producer simply continues);
- copies the newest frame only when `frame_id` changed;
- produces an NV12 image of exactly the negotiated size: equal size is a copy, otherwise nearest-neighbor scaling into the
  largest centered rectangle with the source aspect ratio, black elsewhere (letterbox / pillarbox, never stretched);
- black until the first frame.

Details of the two consumers are in [Windows](windows.md). On Linux there is no separate consumer: the PipeWire backend serves
the latched frame itself.

## Backend selection

`sharpcam_probe` / `sharpcam_create` resolve the backend like this:

| Requested | Windows | Linux |
|---|---|---|
| `AUTO` | build >= 22000: Media Foundation, else DirectShow | PipeWire |
| `WIN_MF`, `WIN_DSHOW` | accepted (MF on a build below 22000 fails in probe with `UNSUPPORTED_OS`) | `UNSUPPORTED_OS` |
| `LINUX_PIPEWIRE` | `UNSUPPORTED_OS` | accepted |

The Windows build number comes from `RtlGetVersion`, which is not subject to the compatibility "lies" of manifest-less
processes. There is no automatic fallback between backends: an unusable Media Foundation setup does not silently turn into a
DirectShow camera. Ask for `WIN_DSHOW` if you want one.

## Error handling

- Every function returns a `sharpcam_result`. Messages go to a thread-local slot (always) and to the handle (for calls on a
  handle). `sharpcam_last_error` copies into the caller's buffer.
- Internal exceptions are caught at the ABI boundary and become `SHARPCAM_ERR_FAILED`.
- COM entry points return COM errors (`CLASS_E_CLASSNOTAVAILABLE` for an unregistered device CLSID, `E_NOINTERFACE`, ...).
- Nothing substitutes dummy data for a failure. The only defined "default picture" is black *before the first frame*, which is
  part of the latched-frame contract, not an error path.

## Design decisions

| Decision | Reason |
|---|---|
| One internal pixel format (NV12) | Smallest consumers, hardware encoder friendly, one conversion path to test. |
| Latched newest frame, no queue | A virtual camera shows "now", not a backlog; static pictures need no keep-alive thread. |
| File-backed mapping in `%ProgramData%` | Works across sessions for an unelevated producer and `LocalService`; see above. |
| Reader accounting with byte-range locks | The kernel cleans up after crashed readers; no `OpenProcess` across the session 0 boundary, no heartbeat timeouts, no PID reuse problems. |
| `<uuid>.shm` is producer-writable only | A buggy or hostile reader can never corrupt frames or wedge the seqlock odd. |
| One DLL for producer, Media Foundation source and DirectShow filter | One thing to install and update, one thing to version. Delay-loading `mfplat.dll` keeps Media Foundation out of applications that only use the DirectShow side. |
| DirectShow filter CLSID = device UUID | One prebuilt DLL serves any id: `DllGetClassObject` is told which device it is by the CLSID itself. |
| Media Foundation: attributes carry the id and SID | The source runs in another process and account; the producer puts the device id and user SID on the `IMFVirtualCamera`, FrameServer forwards them, and the source validates them before building a path. |
| `DllCanUnloadNow` always `S_FALSE` | The DLL also hosts the C ABI and FrameServer lifetime races are not worth the few kilobytes. |
| Static CRT (`/MT`) | The DLL is loaded into other people's processes: no redistributable, no CRT version clash. |
| `libpipewire` via `dlopen` | The same binary runs (and fails cleanly) on systems without PipeWire; only headers are needed to build. |
