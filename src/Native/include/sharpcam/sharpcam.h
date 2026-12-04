/*
 * SharpCam - universal cross-platform virtual camera library.
 *
 * Flat, versioned C ABI. UTF-8 strings everywhere. Caller-owned buffers only: nothing allocated by the library is
 * ever handed to the caller, so no cross-module heap frees exist.
 *
 *   Windows 11 (build >= 22000)  Media Foundation virtual camera (MFCreateVirtualCamera)
 *   Windows 10                   DirectShow source filter
 *   Linux                        PipeWire (libpipewire-0.3 loaded with dlopen, no root, no kernel module)
 *
 * Every function returns an explicit sharpcam_result. There are no silent fallbacks: when something cannot be
 * done the call fails and sharpcam_last_error() explains why.
 *
 * Threading: sharpcam_push_frame may be called from one producer thread while other functions are called from
 * any other thread. Calls on the same handle are internally serialised.
 */
#ifndef SHARPCAM_H
#define SHARPCAM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHARPCAM_ABI_VERSION 1u
#define SHARPCAM_VERSION_STRING "1.1.0"

#if defined(_WIN32)
#  if defined(SHARPCAM_BUILD)
#    define SHARPCAM_API __declspec(dllexport)
#  else
#    define SHARPCAM_API __declspec(dllimport)
#  endif
#  define SHARPCAM_CALL __cdecl
#else
#  define SHARPCAM_API __attribute__((visibility("default")))
#  define SHARPCAM_CALL
#endif

/* Size of a struct as the caller sees it. Always store it in struct_size before calling the library. */
#define SHARPCAM_STRUCT_SIZE(type) ((uint32_t)sizeof(type))

typedef struct sharpcam_handle_s* sharpcam_handle;

typedef enum sharpcam_backend {
    SHARPCAM_BACKEND_AUTO = 0,           /* pick the right one for this OS */
    SHARPCAM_BACKEND_WIN_MF = 1,         /* Windows 11 Media Foundation virtual camera */
    SHARPCAM_BACKEND_WIN_DSHOW = 2,      /* Windows 10 (and later) DirectShow source filter */
    SHARPCAM_BACKEND_LINUX_PIPEWIRE = 3  /* Linux PipeWire Video/Source node */
} sharpcam_backend;

/*
 * Pixel formats accepted by sharpcam_push_frame.
 *   NV12  Y plane, then interleaved UV plane at half resolution.
 *   YUY2  packed Y0 U Y1 V.
 *   BGRA  bytes B,G,R,A per pixel (Windows "RGB32 / ARGB").
 *   RGBA  bytes R,G,B,A per pixel.
 * Width and height must be even and non zero. Colour matrix of YUV output is BT.601, limited range.
 */
typedef enum sharpcam_pixfmt {
    SHARPCAM_PIXFMT_NV12 = 1,
    SHARPCAM_PIXFMT_YUY2 = 2,
    SHARPCAM_PIXFMT_BGRA = 3,
    SHARPCAM_PIXFMT_RGBA = 4
} sharpcam_pixfmt;

typedef enum sharpcam_result {
    SHARPCAM_OK = 0,
    SHARPCAM_ERR_INVALID_ARG = 1,
    SHARPCAM_ERR_ABI_MISMATCH = 2,     /* a struct_size is too small / the caller was built for another ABI */
    SHARPCAM_ERR_UNSUPPORTED_OS = 3,
    SHARPCAM_ERR_NO_BACKEND = 4,       /* PipeWire missing / not running, Media Foundation missing, ... */
    SHARPCAM_ERR_NOT_INSTALLED = 5,    /* Windows: sharpcam_install has not been run for this device */
    SHARPCAM_ERR_UPDATE_REQUIRED = 6,  /* Windows: the installed sharpcam.dll differs from this library */
    SHARPCAM_ERR_ACCESS_DENIED = 7,    /* elevation needed (install / uninstall / DirectShow rename) */
    SHARPCAM_ERR_BUSY = 8,             /* the camera name / id is already in use or a file is locked */
    SHARPCAM_ERR_FAILED = 9            /* anything else, see sharpcam_last_error */
} sharpcam_result;

typedef enum sharpcam_caps {
    SHARPCAM_CAP_NEEDS_INSTALL = 1,    /* sharpcam_install must run (once, per machine) before create */
    SHARPCAM_CAP_ADMIN_INSTALL = 2,    /* ... and it needs an elevated process */
    SHARPCAM_CAP_DYNAMIC_RENAME = 4,   /* sharpcam_rename works at runtime without elevation */
    SHARPCAM_CAP_DYNAMIC_RESIZE = 8    /* pushed frames may change size at any time */
} sharpcam_caps;

typedef struct sharpcam_device_desc {
    uint32_t struct_size;
    const char* id;             /* stable UUID "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"; identifies the camera */
    const char* friendly_name;  /* name shown to applications */
    const char* manufacturer;   /* optional, may be NULL */
} sharpcam_device_desc;

typedef struct sharpcam_info {
    uint32_t struct_size;
    sharpcam_backend backend;   /* the backend that was resolved (never AUTO) */
    uint32_t caps;              /* sharpcam_caps flags */
    uint32_t installed;         /* 1 = usable right now (Windows: registered system wide) */
    uint32_t update_required;   /* 1 = the registered library differs from the one in use */
    char library_version[32];   /* version of this library */
    char installed_version[32]; /* version of the registered library, empty when not installed */
} sharpcam_info;

typedef struct sharpcam_config {
    uint32_t struct_size;
    sharpcam_device_desc device;
    sharpcam_backend backend;
    uint32_t width;             /* default stream size announced to applications, 0 = 1280 */
    uint32_t height;            /*                                                0 = 720 */
    uint32_t fps_num;           /* default frame rate, 0 = 30/1 */
    uint32_t fps_den;
    uint32_t max_width;         /* largest frame that may be pushed, 0 = 3840 */
    uint32_t max_height;        /*                                    0 = 2160 */
} sharpcam_config;

typedef struct sharpcam_frame {
    uint32_t struct_size;
    sharpcam_pixfmt format;
    uint32_t width;
    uint32_t height;
    const uint8_t* data;        /* plane 0 (or the whole image for packed formats) */
    uint32_t stride;            /* bytes per row of plane 0, 0 = tightly packed */
    const uint8_t* data_uv;     /* NV12 only: UV plane, NULL = directly after plane 0 */
    uint32_t stride_uv;         /* NV12 only: bytes per row of the UV plane, 0 = same as stride */
    int64_t timestamp_ns;       /* optional capture time, 0 = now */
} sharpcam_frame;

typedef struct sharpcam_install_options {
    uint32_t struct_size;
    const char* install_dir;    /* optional DLL install folder; NULL/empty = "%CommonProgramFiles%\SharpCam" */
    const char* transport_dir;  /* optional shared memory base folder; NULL/empty = "%ProgramData%\SharpCam" */
} sharpcam_install_options;

/* Version of the ABI this library implements. Compare with SHARPCAM_ABI_VERSION at load time. */
SHARPCAM_API uint32_t SHARPCAM_CALL sharpcam_abi_version(void);

/* Static name of a result code, e.g. "SHARPCAM_ERR_NOT_INSTALLED". Never NULL. */
SHARPCAM_API const char* SHARPCAM_CALL sharpcam_result_name(sharpcam_result result);

/*
 * Reports what the backend can do and whether it is ready. `out` is filled in whenever the arguments are valid,
 * also when the result is NOT_INSTALLED / UPDATE_REQUIRED. Returns OK only when the camera can be created now and
 * the installed copy matches this library.
 */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_probe(const sharpcam_device_desc* dev, sharpcam_backend backend,
                                                          sharpcam_info* out);

/*
 * Windows: needs an elevated process. Copies this library to install_dir (default
 * "%CommonProgramFiles%\SharpCam") and registers it in HKLM. Run again after updating the library.
 * Linux (PipeWire): nothing to install, returns OK.
 */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_install(const sharpcam_device_desc* dev, sharpcam_backend backend,
                                                            const char* install_dir_or_null);

/*
 * Like sharpcam_install, with optional custom DLL install_dir and shared memory transport_dir (Windows).
 * opts may be NULL for defaults. Linux: returns OK.
 */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_install_ex(const sharpcam_device_desc* dev, sharpcam_backend backend,
                                                               const sharpcam_install_options* opts);

/* Windows: needs an elevated process. Removes the registration of one device (and the shared files with the last one). */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_uninstall(const sharpcam_device_desc* dev, sharpcam_backend backend);

/* Creates the camera object. Frames may be pushed right away; the latest one is latched until replaced. */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_create(const sharpcam_config* cfg, sharpcam_handle* out);

/* Makes the camera visible to applications. */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_start(sharpcam_handle h);

/* Hides the camera again. The latched frame is kept. */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_stop(sharpcam_handle h);

/* Changes the name shown to applications. Check SHARPCAM_CAP_DYNAMIC_RENAME. */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_rename(sharpcam_handle h, const char* new_friendly_name);

/*
 * Copies the frame and returns immediately. The latest frame is latched: consumers keep seeing it at their frame
 * rate until the next push, so a static "paused" picture needs to be pushed only once.
 * Until the first frame arrives consumers receive black.
 */
SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_push_frame(sharpcam_handle h, const sharpcam_frame* frame);

/* Number of applications currently receiving video. On Windows 11 this is 0 or 1 (FrameServer is one reader). */
SHARPCAM_API uint32_t SHARPCAM_CALL sharpcam_client_count(sharpcam_handle h);

SHARPCAM_API void SHARPCAM_CALL sharpcam_destroy(sharpcam_handle h);

/*
 * Copies the last error message (UTF-8, NUL terminated, truncated to buf_len) into the caller's buffer and returns
 * the full message length without the NUL. h may be NULL: then the calling thread's last error is returned (this is
 * the only way to get the error of probe / install / uninstall / create).
 */
SHARPCAM_API size_t SHARPCAM_CALL sharpcam_last_error(sharpcam_handle h, char* buf, size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif /* SHARPCAM_H */
