# C API reference

Header: `src/Native/include/sharpcam/sharpcam.h`. Everything is prefixed `sharpcam_` / `SHARPCAM_`. This document describes ABI
version **1** (`SHARPCAM_ABI_VERSION`), library version `SHARPCAM_VERSION_STRING`.

Contents: [conventions](#conventions) - [types](#types) - [functions](#functions) - [result codes](#result-codes) -
[pixel formats](#pixel-formats) - [threading](#threading-and-lifetime) - [Python example](#calling-it-from-python)

## Conventions

- **Calling convention:** `__cdecl` on Windows (`SHARPCAM_CALL`), the platform default on Linux.
- **Exports:** Windows `sharpcam.dll` (`sharpcam_x86.dll` for 32 bit), Linux `libsharpcam.so`. The header expects
  `SHARPCAM_BUILD` to be defined only while building the library itself; consumers get `dllimport` on Windows.
- **Versioned structs.** Every struct starts with `uint32_t struct_size`. Set it to `SHARPCAM_STRUCT_SIZE(type)` before
  every call. The library accepts a size that is **equal or larger** than the one it knows (a newer caller) and fails with
  `SHARPCAM_ERR_ABI_MISMATCH` when it is smaller. New fields are only ever appended.
- **Strings** are UTF-8, NUL terminated, owned by the caller. The library copies what it needs during the call.
- **No cross-module heap.** The library never hands you memory to free. Functions that return text write into your buffer.
- **No exceptions.** Nothing throws across the ABI; unexpected internal failures become `SHARPCAM_ERR_FAILED`.
- **Enums** are 32 bit (`int`).
- **ABI check.** Compare `sharpcam_abi_version()` with `SHARPCAM_ABI_VERSION` right after loading the library.

## Types

### `sharpcam_handle`

Opaque pointer to one camera (`struct sharpcam_handle_s*`). Created by `sharpcam_create`, released by `sharpcam_destroy`.

### `sharpcam_backend`

| Value | Meaning |
|---|---|
| `SHARPCAM_BACKEND_AUTO` (0) | Windows 11 (build 22000+): Media Foundation. Older Windows: DirectShow. Linux: PipeWire. |
| `SHARPCAM_BACKEND_WIN_MF` (1) | Media Foundation virtual camera. Windows 11 only. |
| `SHARPCAM_BACKEND_WIN_DSHOW` (2) | DirectShow source filter. |
| `SHARPCAM_BACKEND_LINUX_PIPEWIRE` (3) | PipeWire node. Linux only. |

Asking for a backend that does not exist on the running OS returns `SHARPCAM_ERR_UNSUPPORTED_OS`. `AUTO` never falls back
to another backend when the chosen one is unusable: you get that backend's error.

### `sharpcam_pixfmt`

`SHARPCAM_PIXFMT_NV12` (1), `SHARPCAM_PIXFMT_YUY2` (2), `SHARPCAM_PIXFMT_BGRA` (3), `SHARPCAM_PIXFMT_RGBA` (4). Layouts are
described [below](#pixel-formats).

### `sharpcam_caps` (bit flags)

| Flag | Value | Meaning |
|---|---|---|
| `SHARPCAM_CAP_NEEDS_INSTALL` | 1 | `sharpcam_install` must run before `sharpcam_create` (Windows). |
| `SHARPCAM_CAP_ADMIN_INSTALL` | 2 | ... and it needs an elevated process. |
| `SHARPCAM_CAP_DYNAMIC_RENAME` | 4 | `sharpcam_rename` works at runtime without elevation. |
| `SHARPCAM_CAP_DYNAMIC_RESIZE` | 8 | Pushed frames may change size at any time. |

| Backend | Flags |
|---|---|
| Media Foundation | NEEDS_INSTALL, ADMIN_INSTALL, DYNAMIC_RENAME, DYNAMIC_RESIZE |
| DirectShow | NEEDS_INSTALL, ADMIN_INSTALL, DYNAMIC_RESIZE (no runtime rename) |
| PipeWire | DYNAMIC_RENAME, DYNAMIC_RESIZE |

### `sharpcam_device_desc`

| Field | Type | Notes |
|---|---|---|
| `struct_size` | `uint32_t` | `SHARPCAM_STRUCT_SIZE(sharpcam_device_desc)` |
| `id` | `const char*` | UUID `xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx`, optionally in `{}`, any case. Anything else (path characters, wrong length) is `SHARPCAM_ERR_INVALID_ARG`. |
| `friendly_name` | `const char*` | Name shown to applications. Not empty, at most 200 bytes. |
| `manufacturer` | `const char*` | Optional, may be `NULL`. Used as the PipeWire vendor name; informational elsewhere. |

### `sharpcam_info`

Filled by `sharpcam_probe`.

| Field | Type | Notes |
|---|---|---|
| `struct_size` | `uint32_t` | `SHARPCAM_STRUCT_SIZE(sharpcam_info)` (caller sets it before the call) |
| `backend` | `sharpcam_backend` | The backend that was resolved, never `AUTO`. |
| `caps` | `uint32_t` | `sharpcam_caps` flags of that backend. |
| `installed` | `uint32_t` | 1 when usable now: registered system wide (Windows) or PipeWire is reachable (Linux). |
| `update_required` | `uint32_t` | 1 when the registered library differs from the one in use. |
| `library_version` | `char[32]` | Version of the library in use. |
| `installed_version` | `char[32]` | Version of the registered library; empty when not installed (and on Linux). |

### `sharpcam_config`

| Field | Type | Notes |
|---|---|---|
| `struct_size` | `uint32_t` | `SHARPCAM_STRUCT_SIZE(sharpcam_config)` |
| `device` | `sharpcam_device_desc` | Embedded (not a pointer); its own `struct_size` must be set too. |
| `backend` | `sharpcam_backend` | Normally `AUTO`. |
| `width`, `height` | `uint32_t` | Default stream size announced to applications. `0` = 1280 x 720. Even, at most the maximum. |
| `fps_num`, `fps_den` | `uint32_t` | Default frame rate. `0` = 30/1. At most 240 fps. |
| `max_width`, `max_height` | `uint32_t` | Largest frame you will push; sizes the shared memory. `0` = 3840 x 2160. Even. |

The maximum determines memory: on Windows two slots of `max_width * max_height * 3 / 2` bytes (rounded up to 4 KiB) are
reserved in a file, about 25 MB at the default. Lower it if you only ever push, say, 1080p.

### `sharpcam_frame`

| Field | Type | Notes |
|---|---|---|
| `struct_size` | `uint32_t` | `SHARPCAM_STRUCT_SIZE(sharpcam_frame)` |
| `format` | `sharpcam_pixfmt` | |
| `width`, `height` | `uint32_t` | Even and non zero. |
| `data` | `const uint8_t*` | Plane 0, or the whole image for packed formats. |
| `stride` | `uint32_t` | Bytes per row of plane 0. `0` = tightly packed. |
| `data_uv` | `const uint8_t*` | NV12 only: the UV plane. `NULL` = directly after plane 0 (`stride * height` bytes in). |
| `stride_uv` | `uint32_t` | NV12 only: bytes per row of the UV plane. `0` = same as `stride`. |
| `timestamp_ns` | `int64_t` | Optional capture time in nanoseconds. `0` = now. |

## Functions

### `uint32_t sharpcam_abi_version(void)`

Returns the ABI version of the loaded library. Compare it with `SHARPCAM_ABI_VERSION`.

### `const char* sharpcam_result_name(sharpcam_result)`

Static name of a result code (`"SHARPCAM_ERR_NOT_INSTALLED"`, ...). Never `NULL`; unknown values give `"SHARPCAM_ERR_UNKNOWN"`.

### `sharpcam_result sharpcam_probe(const sharpcam_device_desc* dev, sharpcam_backend backend, sharpcam_info* out)`

Reports what the backend can do and whether it is ready. Returns `SHARPCAM_OK` only when `sharpcam_create` would work now
**and** the installed library matches the one in use.

`out` is filled whenever the arguments were valid and the backend resolved, including when the result is
`NOT_INSTALLED`, `UPDATE_REQUIRED`, `NO_BACKEND` or (Media Foundation on an old Windows) `UNSUPPORTED_OS`. The reason is in
`sharpcam_last_error(NULL, ...)`.

- **Windows:** resolves the backend, checks the Windows build and that the Media Foundation virtual camera API exists
  (`NO_BACKEND` on machines without the Media Feature Pack), reads the registration under `HKLM`, hashes the registered DLL
  and compares it with the running one (FNV-1a 64; this detects "different build", it is not an integrity check).
- **Linux:** loads `libpipewire-0.3.so.0` and connects to the daemon.

### `sharpcam_result sharpcam_install(const sharpcam_device_desc* dev, sharpcam_backend backend, const char* install_dir_or_null)`

**Windows, elevated only** (`SHARPCAM_ERR_ACCESS_DENIED` otherwise).

1. Creates `%ProgramData%\SharpCam` (the transport folder) with its ACL.
2. Copies the *running* library to `install_dir`, default `%CommonProgramFiles%\SharpCam`, with an ACL that lets
   administrators write and everyone else (users, `LocalService`, AppContainer apps) read and execute. The parent of a custom
   `install_dir` must exist. An identical copy is left alone; a different copy is swapped in by renaming the old one first, so
   a library that FrameServer or an application currently has loaded does not block an update.
3. Registers it in `HKLM` (the 64-bit or 32-bit view that matches the library's bitness):
   - Media Foundation: the shared source class (one CLSID for all SharpCam cameras).
   - DirectShow: a COM class with the device's UUID as CLSID and the device entry in the video input device category.
4. Records the device under `HKLM\SOFTWARE\SharpCam\Devices\<uuid>` and the library's version and hash.

Run it again after updating the library. Call it from a short-lived elevated process and run `create` / `start` from a normal
process: a camera that runs elevated was not listed by other applications
([install elevated, run unelevated](windows.md#install-elevated-run-unelevated)). **Linux:** returns `SHARPCAM_OK` and does nothing.

### `sharpcam_result sharpcam_uninstall(const sharpcam_device_desc* dev, sharpcam_backend backend)`

**Windows, elevated only.** Removes the device's registration. When it was the last registered device the shared Media
Foundation class, the registry bookkeeping and the copied library (and its folder, if empty) are removed as well; a library
that is still loaded by FrameServer or an application cannot be deleted and is left in place. **Linux:** returns `OK`.

### `sharpcam_result sharpcam_create(const sharpcam_config* cfg, sharpcam_handle* out)`

Creates the camera object. `*out` is set to `NULL` on every failure path.

- Validates the configuration (even sizes, `width <= max_width`, frame rate, ...) and resolves the backend.
- Windows: fails with `NOT_INSTALLED` when the device is not registered; `UPDATE_REQUIRED` is **not** an error here (a
  differing installed copy still works as long as the transport layout matches, which is versioned); you decide whether to
  reinstall. Creates the per-user folder and the shared memory files, so frames can be pushed at once. Fails with `BUSY` when
  a camera with the same id is already running for this user.
- Linux: fails with `NO_BACKEND` when PipeWire is missing or not running.

### `sharpcam_result sharpcam_start(sharpcam_handle h)` / `sharpcam_stop(sharpcam_handle h)`

Make the camera visible / hidden.

| Backend | `start` | `stop` |
|---|---|---|
| Media Foundation | creates the virtual camera (`MFCreateVirtualCamera`, session lifetime, current user) and starts it | stops and removes it; the latched frame is kept |
| DirectShow | no-op (the device exists while it is installed) | no-op |
| PipeWire | creates the stream, waits up to 5 s for the daemon to accept the node | destroys the stream and its thread loop |

Both are idempotent.

### `sharpcam_result sharpcam_rename(sharpcam_handle h, const char* new_friendly_name)`

Changes the name applications see. `new_friendly_name` is not empty and at most 200 bytes.

- Media Foundation: a running virtual camera cannot be renamed, so it is stopped, removed and created again with the new
  name (applications see it disappear and reappear).
- DirectShow: rewrites `FriendlyName` in `HKLM`; `SHARPCAM_ERR_ACCESS_DENIED` when not elevated.
- PipeWire: updates the node description and nick live.

### `sharpcam_result sharpcam_push_frame(sharpcam_handle h, const sharpcam_frame* frame)`

Copies the frame (and converts it) before returning, so your buffer can be reused immediately.

- Validates size, strides and pointers (`INVALID_ARG` with a reason otherwise).
- Frames larger than `max_width` x `max_height` are `INVALID_ARG`.
- The newest frame is **latched**: consumers repeat it at their frame rate until the next push. There is no keep-alive loop to
  write for a static picture.
- Until the first push, consumers get black (limited-range black: Y 16, UV 128).
- Windows converts into NV12 inside the shared memory (no extra copy). PipeWire converts to NV12 and scales to the
  stream size under a mutex. Cost is roughly one pass over the pixels; BGRA to NV12 at 1080p is a few milliseconds.

### `uint32_t sharpcam_client_count(sharpcam_handle h)`

Number of applications currently receiving video.

- Media Foundation: 0 or 1. FrameServer is one reader that multiplexes all applications; it counts once it has pulled a
  frame and until it releases the source.
- DirectShow: one per live filter instance that has the transport open (up to 32 are tracked). A crashed process is
  released by the kernel and drops out immediately.
- PipeWire: 0 or 1 (1 while the stream is `STREAMING`, PipeWire does not tell the producer how many consumers are linked).

Returns 0 for a `NULL` handle.

### `void sharpcam_destroy(sharpcam_handle h)`

Stops and destroys the camera. `NULL` is allowed. Do not call it concurrently with other calls on the same handle. On Windows
it also closes and deletes the transport files (best effort; a reader that still has them mapped keeps them alive until it
lets go).

### `size_t sharpcam_last_error(sharpcam_handle h, char* buf, size_t buf_len)`

Copies the last error message (UTF-8, NUL terminated, truncated to `buf_len`) into your buffer and returns the **full**
message length without the NUL, so `sharpcam_last_error(h, NULL, 0)` is a size query.

- `h == NULL`: the calling thread's last error. This is the only place the errors of `probe`, `install`, `uninstall` and
  `create` are available, so read it on the same thread right after the failing call.
- `h != NULL`: the last error of a call made *on that handle* (`start`, `stop`, `rename`, `push_frame`).

Every entry point clears the thread's error at the start, so an old message never survives a successful call.

## Result codes

| Code | Value | Typical cause | What to do |
|---|---|---|---|
| `SHARPCAM_OK` | 0 | | |
| `SHARPCAM_ERR_INVALID_ARG` | 1 | `NULL` pointer, id not a UUID, empty name, odd size, frame too large, stride too small | fix the argument; the message says which |
| `SHARPCAM_ERR_ABI_MISMATCH` | 2 | a `struct_size` smaller than the library's | rebuild against the matching header |
| `SHARPCAM_ERR_UNSUPPORTED_OS` | 3 | Media Foundation on Windows 10, a Windows backend on Linux | use `AUTO` or another backend |
| `SHARPCAM_ERR_NO_BACKEND` | 4 | PipeWire missing / not running / too old, Media Feature Pack missing | install or start it; the message names the part |
| `SHARPCAM_ERR_NOT_INSTALLED` | 5 | Windows: no `sharpcam_install` for this device (or the registered file vanished) | run install elevated |
| `SHARPCAM_ERR_UPDATE_REQUIRED` | 6 | Windows: installed library differs from the running one | run install elevated again |
| `SHARPCAM_ERR_ACCESS_DENIED` | 7 | not elevated for install / uninstall / DirectShow rename; a folder is not owned by you | elevate, or fix the folder |
| `SHARPCAM_ERR_BUSY` | 8 | the id is already running (this user), a file is locked, a camera with that name exists | stop the other instance or use another id |
| `SHARPCAM_ERR_FAILED` | 9 | anything else | read `sharpcam_last_error` |

## Pixel formats

All formats describe a `width` x `height` image, `width` and `height` even.

| Format | Layout | Minimum stride | Notes |
|---|---|---|---|
| NV12 | `height` rows of `width` Y bytes, then `height/2` rows of interleaved `U V` | `width` | `data_uv`/`stride_uv` let the UV plane live elsewhere. |
| YUY2 | `Y0 U Y1 V` per two pixels | `width * 2` | |
| BGRA | bytes `B G R A` per pixel | `width * 4` | The common Windows 32-bit bitmap. Alpha is ignored. |
| RGBA | bytes `R G B A` per pixel | `width * 4` | Alpha is ignored. |

Output is always NV12, **BT.601, limited range** (Y 16-235, UV 16-240). Chroma of RGB input is the average of each 2x2 block.

## Threading and lifetime

- `sharpcam_push_frame` takes an internal lock, so it is safe to call from one thread while others call `start`, `stop`,
  `rename` or `client_count`. Concurrent pushes from several threads serialize.
- `start`, `stop` and `rename` on one handle serialize against each other.
- `sharpcam_destroy` must not run concurrently with another call on the same handle.
- `probe`, `install`, `uninstall` and `create` have no shared state besides the thread-local error and may run on any thread.
- Media Foundation: `start` initializes COM (multithreaded) on the calling thread if it is not initialized yet and starts
  Media Foundation in lite mode. A thread that is already in a single-threaded apartment is fine.

## Calling it from Python

This example was run against both the Windows DLL and the Linux library. It only probes; replace the tail with `create`,
`start` and `push_frame` the same way.

```python
import ctypes as C, sys

lib = C.CDLL(sys.argv[1])          # cdecl: CDLL, not WinDLL

class DeviceDesc(C.Structure):
    _fields_ = [("struct_size", C.c_uint32), ("id", C.c_char_p),
                ("friendly_name", C.c_char_p), ("manufacturer", C.c_char_p)]

class Info(C.Structure):
    _fields_ = [("struct_size", C.c_uint32), ("backend", C.c_int), ("caps", C.c_uint32),
                ("installed", C.c_uint32), ("update_required", C.c_uint32),
                ("library_version", C.c_char * 32), ("installed_version", C.c_char * 32)]

class Config(C.Structure):         # 72 bytes on 64 bit
    _fields_ = [("struct_size", C.c_uint32), ("device", DeviceDesc), ("backend", C.c_int),
                ("width", C.c_uint32), ("height", C.c_uint32), ("fps_num", C.c_uint32),
                ("fps_den", C.c_uint32), ("max_width", C.c_uint32), ("max_height", C.c_uint32)]

class Frame(C.Structure):          # 56 bytes on 64 bit
    _fields_ = [("struct_size", C.c_uint32), ("format", C.c_int), ("width", C.c_uint32),
                ("height", C.c_uint32), ("data", C.c_void_p), ("stride", C.c_uint32),
                ("data_uv", C.c_void_p), ("stride_uv", C.c_uint32), ("timestamp_ns", C.c_int64)]

lib.sharpcam_abi_version.restype = C.c_uint32
lib.sharpcam_result_name.restype = C.c_char_p
lib.sharpcam_result_name.argtypes = [C.c_int]
lib.sharpcam_probe.argtypes = [C.POINTER(DeviceDesc), C.c_int, C.POINTER(Info)]
lib.sharpcam_last_error.restype = C.c_size_t
lib.sharpcam_last_error.argtypes = [C.c_void_p, C.c_char_p, C.c_size_t]

assert lib.sharpcam_abi_version() == 1
dev = DeviceDesc(C.sizeof(DeviceDesc), b"6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c13", b"Python camera", None)
info = Info(C.sizeof(Info))
r = lib.sharpcam_probe(C.byref(dev), 0, C.byref(info))
buf = C.create_string_buffer(512)
lib.sharpcam_last_error(None, buf, len(buf))
print(lib.sharpcam_result_name(r).decode(), info.library_version.decode(), buf.value.decode())
```

Typical output: `SHARPCAM_ERR_NOT_INSTALLED 1.0.0 SharpCam is not installed for this device (run sharpcam_install elevated)`.

Struct sizes (64 bit): device 32, info 84, config 72, frame 56. On 32 bit: 16, 84, 48, 40. The .NET package checks the same
table when it loads the library, and `tests/test_abi.cpp` pins it.

## Binding from other languages

Everything is plain C: fixed-size integers, pointers, `int` enums, structs with a leading size field and no bitfields or
unions. For Rust use `#[repr(C)]` structs with the same field order and `extern "C"` declarations; for Go use `cgo` or
`purego`; C++ can include the header directly. Remember the three rules: set every `struct_size`, check the ABI version
after loading, and read errors from `sharpcam_last_error(NULL, ...)` on the thread that made the call.
