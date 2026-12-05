// Windows frame transport: a file-backed shared memory ring (two slots, seqlock) plus a lock file that counts readers.
//
//   %ProgramData%\SharpCam\<user-sid>\<uuid>.shm      producer read/write, readers read only
//   %ProgramData%\SharpCam\<user-sid>\<uuid>.readers  byte range locks only: one byte per reader (kernel releases
//                                                     them when a reader process dies), one byte for the producer
//
// Why a file and not a named mapping: Windows 11's FrameServer runs as LocalService in session 0 and cannot open the
// user's Local\ objects, while a non-elevated producer cannot create Global\ objects (SeCreateGlobalPrivilege).
//
// The slot payload is always NV12. Every slot carries its own width/height/strides, so a resolution change never
// tears: a reader only trusts the metadata it read inside a successful seqlock window.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "sharpcam/sharpcam.h"

#ifdef _MSC_VER
#  pragma warning(disable : 4324)  // padding because of alignas(64) is intended
#endif

namespace sc::shm {

inline constexpr uint32_t kMagic = 0x4D414353u;  // "SCAM"
inline constexpr uint32_t kLayoutVersion = 2;
inline constexpr uint32_t kSlots = 3;
inline constexpr uint32_t kReaderSlots = 32;
inline constexpr uint32_t kFormatNv12 = 1;
inline constexpr uint64_t kProducerLockOffset = 4096;  // byte in .readers locked by the producer

struct alignas(64) SlotHeader {
    std::atomic<uint64_t> seq;  // odd while the producer writes, even when stable
    std::atomic<uint64_t> frame_id;
    std::atomic<uint64_t> timestamp_ns;
    std::atomic<uint32_t> width;
    std::atomic<uint32_t> height;
    std::atomic<uint32_t> format;
    std::atomic<uint32_t> stride_y;
    std::atomic<uint32_t> stride_uv;
    std::atomic<uint32_t> data_size;
};

struct alignas(64) Header {
    std::atomic<uint32_t> magic;
    uint32_t layout_version;
    uint32_t header_size;  // bytes before the first slot payload (page aligned)
    uint32_t slot_count;
    uint64_t slot_capacity;  // payload bytes per slot
    uint64_t slot_offset[kSlots];
    uint32_t max_width;
    uint32_t max_height;
    uint32_t def_width;  // size announced to applications
    uint32_t def_height;
    uint32_t fps_num;
    uint32_t fps_den;
    std::atomic<uint32_t> latest;  // 0 = no frame yet, else (slot index + 1) of the newest complete frame
    std::atomic<uint32_t> producer_closed;
    std::atomic<uint64_t> frames_written;
    SlotHeader slot[kSlots];
};

static_assert(std::atomic<uint64_t>::is_always_lock_free, "seqlock needs lock free 64 bit atomics");
static_assert(std::atomic<uint32_t>::is_always_lock_free, "shared header needs lock free 32 bit atomics");
static_assert(sizeof(std::atomic<uint32_t>) == sizeof(uint32_t) && alignof(std::atomic<uint32_t>) == alignof(uint32_t),
              "atomic payload copy requires standard 32 bit atomic layout");

struct Params {
    uint32_t max_width = 3840;
    uint32_t max_height = 2160;
    uint32_t def_width = 1280;
    uint32_t def_height = 720;
    uint32_t fps_num = 30;
    uint32_t fps_den = 1;
};

struct FrameInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride_y = 0;
    uint32_t stride_uv = 0;
    uint64_t frame_id = 0;
    uint64_t timestamp_ns = 0;
};

// ---- paths and ACLs -------------------------------------------------------------------------------------------

// "%ProgramData%\SharpCam" ("" when the variable is missing).
std::wstring base_dir();

// Validates a custom absolute transport base directory (drive-rooted "X:\...", no "..", no control chars).
bool valid_base_dir(const std::wstring& path);

// Returns the device's configured TransportDir from HKLM if present and valid, else base_dir().
std::wstring device_base_dir(const std::wstring& canonical_uuid);

// Text SID of the calling process' user ("S-1-5-21-...").
bool current_user_sid(std::wstring& out);

// Strict checks used on everything that arrives from outside (FrameServer attributes, registry): no separators,
// no "..", only the characters a SID / canonical UUID can contain.
bool valid_sid_text(const std::wstring& sid);
bool valid_uuid_text(const std::wstring& uuid);

// Creates the transport base directory (default "%ProgramData%\SharpCam") with its ACL (needs elevation).
sharpcam_result create_base_dir(const std::wstring& override_dir = L"");

// "<base>\<current user sid>": created with the ACL described above when missing, verified (owner,
// reparse point) when it exists. The base folder must exist (install).
sharpcam_result ensure_user_dir(std::wstring& out_dir, const std::wstring& override_base_dir = L"");

// Full path of "<dir>\<uuid>.shm" / ".readers"; the uuid must already be validated.
std::wstring shm_path(const std::wstring& dir, const std::wstring& uuid);
std::wstring readers_path(const std::wstring& dir, const std::wstring& uuid);

// ---- producer ---------------------------------------------------------------------------------------------------

class Producer {
public:
    struct Slot {
        uint8_t* y = nullptr;
        uint8_t* uv = nullptr;
        uint32_t y_stride = 0;
        uint32_t uv_stride = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t data_size = 0;
    };

    Producer() = default;
    ~Producer();
    Producer(const Producer&) = delete;
    Producer& operator=(const Producer&) = delete;

    // `dir` must exist. Fails with BUSY when another producer already owns this uuid in this directory.
    sharpcam_result create(const std::wstring& dir, const std::string& uuid, const Params& params);
    void close();
    bool is_open() const { return header_ != nullptr; }

    // Single writer only (the caller serialises). begin() fails when the frame does not fit the slot capacity.
    bool begin(uint32_t width, uint32_t height, Slot& slot);
    void commit(const Slot& slot, uint64_t timestamp_ns);

    // Readers currently holding a slot in the .readers file (crashed readers are released by the kernel).
    uint32_t count_readers() const;

    const Header* header() const { return header_; }

private:
    void* file_ = nullptr;
    void* readers_ = nullptr;
    void* mapping_ = nullptr;
    Header* header_ = nullptr;
    uint8_t* base_ = nullptr;
    size_t map_size_ = 0;
    uint64_t next_frame_id_ = 1;
    bool owned_ = false;
    std::wstring shm_file_;
    std::wstring readers_file_;
    std::vector<uint8_t> staging_;
};

// ---- reader -----------------------------------------------------------------------------------------------------

class Reader {
public:
    Reader() = default;
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Returns 0 on success, else the Win32 error code (ERROR_FILE_NOT_FOUND while no producer exists yet).
    uint32_t open(const std::wstring& dir, const std::wstring& uuid);
    void close();
    bool is_open() const { return header_ != nullptr; }
    const Header* header() const { return header_; }
    bool producer_closed() const;
    // True when this reader holds one of the counted reader slots.
    bool counted() const { return slot_ >= 0; }

    enum class Poll { NoFrame, Unchanged, NewFrame };

    // Copies the newest frame into dst as packed planes (Y at dst, UV at dst + stride_y * height). `cap` is the size of
    // dst. A frame is only returned when its seqlock window was stable.
    Poll poll(uint8_t* dst, size_t cap, FrameInfo& info, uint64_t& last_frame_id);

private:
    void* file_ = nullptr;
    void* readers_ = nullptr;
    void* mapping_ = nullptr;
    const Header* header_ = nullptr;
    size_t map_size_ = 0;
    int slot_ = -1;
};

}  // namespace sc::shm
