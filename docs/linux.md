# Linux

The Linux backend publishes a **PipeWire `Video/Source` node** from user space. No root, no kernel module, no
`v4l2loopback`, nothing to install.

Contents: [requirements](#requirements) - [how it loads](#how-it-loads) - [the node](#the-node) - [behavior](#behavior) -
[inspecting it](#inspecting-it) - [status](#status)

## Requirements

- A running PipeWire daemon (session or user). Every current mainstream desktop has one.
- `libpipewire-0.3.so.0` at runtime, PipeWire **0.3.50 or newer** (`pw_stream_trigger_process`, `PW_STREAM_FLAG_DRIVER`).
- To *build* the library: the headers of `libpipewire-0.3-dev` and `libspa-0.2-dev` (Debian/Ubuntu names; `pipewire-devel` on
  Fedora). Nothing is linked against PipeWire.

## How it loads

`libsharpcam.so` only needs libc (`libstdc++` and `libgcc` are linked statically). PipeWire is opened with
`dlopen("libpipewire-0.3.so.0")` the first time it is needed and the symbols are resolved one by one:

`pw_init`, `pw_get_library_version`, `pw_loop_new/destroy`, `pw_context_new/connect/destroy`, `pw_core_disconnect`,
`pw_thread_loop_new/destroy/start/stop/lock/unlock/get_loop`, `pw_properties_new/set`,
`pw_stream_new_simple/destroy/connect/disconnect/dequeue_buffer/queue_buffer/update_params/update_properties/trigger_process`.

Everything else comes from the (header only) SPA helpers inlined into the library: the POD builder and the loop timer helpers.

`sharpcam_probe` (and `create`) therefore fails cleanly, with `SHARPCAM_ERR_NO_BACKEND` and a message, when:

| Message starts with | Meaning |
|---|---|
| `libpipewire-0.3.so.0 could not be loaded` | PipeWire is not installed (or the library is not on the loader path) |
| `the installed PipeWire is too old, symbol ... is missing` | older than 0.3.50 |
| `no PipeWire daemon is reachable: ...` | the library is there but connecting to the daemon failed (the message includes `strerror` and `XDG_RUNTIME_DIR`) |
| `PipeWire refused the camera node: ...` | the daemon rejected the stream (error from the stream state), or did not answer within 5 s |

A failed load is retried on the next call, so installing PipeWire while your program runs is picked up without a restart.

## The node

`sharpcam_start` creates a thread loop (`sharpcam`), and on it a stream with these properties:

| Property | Value |
|---|---|
| `media.class` | `Video/Source` |
| `media.type` / `media.category` / `media.role` | `Video` / `Capture` / `Camera` |
| `node.name` | `sharpcam.<uuid>` (lower case, stable per device id) |
| `node.description`, `node.nick` | the friendly name |
| `node.virtual` | `true` |
| `app.name` | `SharpCam` |
| `device.vendor.name` | the manufacturer, if given |

The stream is offered as raw video, **NV12**, at the configured `width` x `height` and frame rate, flags
`PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS`. When the format is set it answers with the buffer parameters
(2 to 16 buffers, default 8, one block, stride = width, 16 byte alignment).

The node is a **driver**: a timer on the thread loop triggers one graph cycle per frame (`pw_stream_trigger_process`), and in the
`process` callback the latched frame is copied into the dequeued buffer (Y plane, then UV plane, chunk size
`width * height * 3 / 2`, stride `width`).

## Behavior

- **Latched frame.** `sharpcam_push_frame` converts to NV12 and fits the image into the stream-sized buffer under a mutex; every
  cycle copies the latest one. Until the first push the buffer is black.
- **Size.** The negotiated stream size is fixed at `start`. Pushed frames of other sizes are scaled to it with the same
  aspect-preserving letterbox as the Windows consumers (`SHARPCAM_CAP_DYNAMIC_RESIZE` means "you may push any size", not "the
  stream renegotiates").
- **Rename.** `sharpcam_rename` updates `node.description` and `node.nick` on the live stream; the node name (the id) never
  changes.
- **Stop.** Destroys the stream and the thread loop; `start` creates them again.
- **`client_count`.** 1 while the stream state is `STREAMING` (a consumer is linked and pulling), otherwise 0. PipeWire does not
  expose the number of consumers to the producer.
- **Install.** `sharpcam_install` and `sharpcam_uninstall` are no-ops that return `SHARPCAM_OK`; `probe` reports no
  `NEEDS_INSTALL` capability.

## Inspecting it

```text
pw-cli ls Node                       # look for node.name = sharpcam.<uuid>
pw-dump | grep -A12 sharpcam         # properties as the daemon sees them
pw-top                               # watch the node cycle while a consumer is linked
```

If the node exists but no application lists it, check that the application uses PipeWire for video capture (many browsers go
through the XDG camera portal, which needs the node to be visible to the session manager such as WirePlumber).

## Status

Compiled for x86-64 against PipeWire 1.0.5 headers, loads without PipeWire installed, probes cleanly (`NO_BACKEND` with the
messages above) and passes the platform-neutral tests. **The stream itself has not been run against a live PipeWire daemon**:
the development environment (WSL) has none. Treat the first run on a real desktop as the real test, and see the checklist in
[testing](testing.md#manual-verification).
