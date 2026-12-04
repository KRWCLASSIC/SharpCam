# Security

This page describes who is trusted, what the library checks and what it deliberately does not protect against. SharpCam is
code that is loaded into other people's processes (applications, and on Windows 11 a `LocalService` system process), so the
trust model matters.

Contents: [trust model](#trust-model) - [input validation](#input-validation) - [file system and ACLs](#file-system-and-acls) -
[the device id is a capability](#the-device-id-is-a-capability) - [installer and DLL placement](#installer-and-dll-placement) -
[the .NET extraction](#the-net-extraction) - [attack surface in other processes](#attack-surface-in-other-processes) -
[recommendations](#recommendations) - [reporting](#reporting-a-problem)

## Trust model

| Party | Runs as | Trusted for |
|---|---|---|
| The producer (your program) | the user, normally not elevated | writes frames, creates its own folder and virtual camera |
| FrameServer + the Media Foundation source | `LocalService`, session 0 | reads frames; **must not be trickable into reading outside the transport folder** |
| Applications with the DirectShow filter | the user (possibly an AppContainer) | read frames |
| The installer (`sharpcam_install`) | administrator | writes `HKLM`, `Program Files\Common Files`, `%ProgramData%\SharpCam` |

Everything running as the **same user** is in the same trust domain: another process of the same user can already read your
process's memory, so the library does not try to hide the frames from it.

## Input validation

Values that cross a trust boundary become part of paths and registry keys, so they are checked strictly:

- **Device id (C ABI).** Must parse as a UUID in exactly the form `8-4-4-4-12` hex digits, optionally in braces; it is then
  rewritten in canonical lower-case form and only that form is used for file names and registry keys. Path separators, dots, wrong
  lengths and non-hex characters are rejected with `SHARPCAM_ERR_INVALID_ARG`.
- **Friendly name.** Not empty, at most 200 bytes, UTF-8. It is only ever stored as data (registry value, node property).
- **Inside FrameServer.** The Media Foundation source receives the device id and the user SID as plain attributes and **re-validates
  both** before opening anything: the SID must match `S-1-` followed by digits and dashes (no `..`, no separators, no double
  dashes), the id must be a 36-character UUID. Anything else makes activation fail (`E_INVALIDARG`).
- **Inside applications.** The DirectShow CLSID can only be served if `HKLM\SOFTWARE\SharpCam\Devices\<uuid>` exists, so the
  DLL does not answer for arbitrary CLSIDs.
- **Frames.** Dimensions are even and non-zero and bounded by the configured maximum; strides and the pointers' extents are
  checked in the managed API before native code runs (`ArgumentException`); the reader re-validates every slot's metadata against
  the size of its own mapping and ignores a slot that does not fit, so a corrupt or hostile header can not cause an out-of-bounds
  read.
- **Frame files.** Opened without following links (`FILE_FLAG_OPEN_REPARSE_POINT`), refused when they are directories or reparse
  points.

## File system and ACLs

See [architecture](architecture.md#folder-acls) for the table. The properties that matter:

- The frame files are **producer read/write, readers read-only**. A reader (FrameServer or an application) can never write a
  frame, corrupt the ring or leave the seqlock in the "writing" state.
- Users can create sub folders in `%ProgramData%\SharpCam` (that is how an unelevated producer gets its own folder) but nothing
  else, and the folder of each user is only writable by that user (plus SYSTEM and Administrators).
- Because other users may *create* folders there, a producer verifies that an existing `<sid>` folder is a real directory
  **owned by that user, Administrators or SYSTEM** before using it; a pre-created folder or junction is refused with
  `SHARPCAM_ERR_ACCESS_DENIED`.
- The installed library folder is writable only by administrators; everyone else, `LocalService` and AppContainer apps can read and
  execute it, so a normal user cannot replace the DLL FrameServer will load.
- Reader accounting uses byte-range locks that the kernel releases, so a malicious reader can at most hold up to 32 slots
  (which only affects the *count*), it cannot block the producer.

## The device id is a capability

The Media Foundation source runs as `LocalService` and is told *which* file to read by two attributes on the virtual camera:
the device id and the user SID. Those attributes are set by the process that creates the virtual camera. Consequently another local
user could create a virtual camera that carries **your** SID and device id, and FrameServer (which may read your frame files) would
serve your frames in *their* camera.

The mitigation is secrecy of the pair: the SID is not secret, but a **random device id is** (a v4 UUID has 122 random bits).
So: if the stream is private, generate a random UUID per run (or per user) and do not publish it. If the camera is a normal
product feature with a fixed id, assume that any local user who knows that id could view its frames. `ALL APPLICATION PACKAGES`
can read the folder as well, so sandboxed apps that know the path and id can read the frames too.

This is an inherent trade-off of one shared source class plus per-camera attributes; it is documented rather than hidden.

## Installer and DLL placement

- `sharpcam_install` and `sharpcam_uninstall` refuse to run unless the process is elevated, and the install folder gets an
  explicit protected ACL (see above). A caller-supplied `install_dir` receives the same ACL if the folder does not exist yet;
  an **existing** folder keeps whatever ACL it has, so do not install into a folder ordinary users can write to.
- The "hash" that `probe` compares (FNV-1a 64) detects *different builds*. It is **not** an integrity or authenticity check and
  must not be treated as one.
- The library is **not code-signed** by this repository. For production use, Authenticode-sign `sharpcam.dll` (and the
  executables that ship it): enterprise policy, antivirus and some applications treat unsigned DLLs loaded into foreign processes
  with suspicion.

## The .NET extraction

- The embedded library is extracted to a per-user cache (`%LOCALAPPDATA%\SharpCam\...` / `~/.cache/sharpcam/...`) in a folder named
  by version and SHA-256 prefix, written under a temporary name and moved into place, and reused only when its SHA-256 matches.
  A damaged or replaced file is rewritten.
- Anyone who can already write to your user profile can replace the extracted file between the check and the load; that is the
  same-user trust domain again. Use `SharpCamRuntime.SetNativeLibraryPath` with a file in a protected location if you need more.
- The extracted copy is *not* what FrameServer loads: `sharpcam_install` copies the running library to the administrator-owned
  install folder.

## Attack surface in other processes

The DirectShow role loads `sharpcam.dll` into arbitrary applications, so it is kept small on purpose: static CRT, three always-loaded
imports (`kernel32`, `advapi32`, `ole32`; Media Foundation only when used), no network access, no registry writes outside
installation, no files written except by the producer, no dependency on the application's own data. The only input from
outside is the shared memory it validates (above).

The library creates threads only while a graph or stream runs and joins them on stop.

## Recommendations

1. Use a random device id for private video; fixed ids only for features that are not sensitive.
2. Install into the default `%CommonProgramFiles%\SharpCam` (or another folder only administrators can write).
3. Sign `sharpcam.dll` and your executables.
4. Keep the library up to date: `probe` tells you with `UPDATE_REQUIRED`, `sharpcam_install` replaces the copy while it is in use.
5. Do not run the producer as an administrator: nothing needs elevation after installation, and a camera started from an
   elevated process was not listed by other applications in practice ([install elevated, run unelevated](windows.md#install-elevated-run-unelevated)).

## Reporting a problem

If you find a vulnerability, report it privately to the maintainers before publishing details. Include the library version
(`sharpcam_probe` prints it), the Windows build or Linux distribution, and how to reproduce it.
