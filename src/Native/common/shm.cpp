#include "shm.h"

#include <cstring>
#include <vector>

#include "error.h"
#include "uuid.h"
#include "win_acl.h"
#include "winutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
// order matters
#include <aclapi.h>
#include <sddl.h>

namespace sc::shm {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kMaxSlotCapacity = 512ull * 1024 * 1024;

inline uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

std::wstring widen_ascii(const std::string& s) { return std::wstring(s.begin(), s.end()); }

sharpcam_result map_error(DWORD err) { return win::map_error(err); }

// The handle must be a regular file: never follow a link someone planted in the folder.
bool is_regular_file(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) return false;
    return (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) == 0;
}

HANDLE open_file(const std::wstring& path, DWORD access, DWORD disposition, DWORD attrs, DWORD& err) {
    // A reader that still has a deleted file open makes CreateFile fail with ERROR_ACCESS_DENIED (delete pending) for a moment.
    for (int attempt = 0; attempt < 20; ++attempt) {
        HANDLE h = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, disposition,
                               attrs | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            if (!is_regular_file(h)) {
                CloseHandle(h);
                err = ERROR_INVALID_DATA;
                return INVALID_HANDLE_VALUE;
            }
            err = 0;
            return h;
        }
        err = GetLastError();
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) break;
        Sleep(50);
    }
    return INVALID_HANDLE_VALUE;
}

bool lock_byte(HANDLE h, uint64_t offset) {
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFull);
    ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    return LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov) != 0;
}

void unlock_byte(HANDLE h, uint64_t offset) {
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFull);
    ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    UnlockFileEx(h, 0, 1, 0, &ov);
}

}  // namespace

// ---- paths ------------------------------------------------------------------------------------------------------

std::wstring base_dir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    return std::wstring(buf) + L"\\SharpCam";
}

bool valid_base_dir(const std::wstring& path) {
    if (path.size() < 4 || path.size() > 240) return false;
    const wchar_t drive = path[0];
    if (!((drive >= L'A' && drive <= L'Z') || (drive >= L'a' && drive <= L'z'))) return false;
    if (path[1] != L':' || (path[2] != L'\\' && path[2] != L'/')) return false;
    if (path.back() == L'\\' || path.back() == L'/') return false;
    for (wchar_t c : path) {
        if (c < 0x20 || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|') return false;
    }
    // Reject any ".." segment.
    size_t i = 3;
    while (i < path.size()) {
        size_t sep = path.find_first_of(L"\\/", i);
        size_t end = sep == std::wstring::npos ? path.size() : sep;
        if (end == i + 2 && path[i] == L'.' && path[i + 1] == L'.') return false;
        if (sep == std::wstring::npos) break;
        i = sep + 1;
    }
    return true;
}

std::wstring device_base_dir(const std::wstring& canonical_uuid) {
    if (valid_uuid_text(canonical_uuid)) {
        const std::wstring subkey = L"SOFTWARE\\SharpCam\\Devices\\" + canonical_uuid;
        DWORD size = 0;
        if (RegGetValueW(HKEY_LOCAL_MACHINE, subkey.c_str(), L"TransportDir", RRF_RT_REG_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS && size >= 2) {
            std::wstring buf(size / sizeof(wchar_t), L'\0');
            if (RegGetValueW(HKEY_LOCAL_MACHINE, subkey.c_str(), L"TransportDir", RRF_RT_REG_SZ, nullptr, buf.data(), &size) == ERROR_SUCCESS) {
                while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
                if (valid_base_dir(buf)) return buf;
            }
        }
    }
    return base_dir();
}

bool current_user_sid(std::wstring& out) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buf(size);
    bool ok = size && GetTokenInformation(token, TokenUser, buf.data(), size, &size);
    CloseHandle(token);
    if (!ok) return false;
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &text)) return false;
    out = text;
    LocalFree(text);
    return true;
}

bool valid_sid_text(const std::wstring& sid) {
    if (sid.size() < 5 || sid.size() > 184) return false;
    if (sid.compare(0, 4, L"S-1-") != 0) return false;
    for (wchar_t c : sid) {
        if (!((c >= L'0' && c <= L'9') || c == L'-' || c == L'S')) return false;
    }
    return sid.find(L"--") == std::wstring::npos && sid.back() != L'-';
}

bool valid_uuid_text(const std::wstring& uuid) {
    if (uuid.size() != 36) return false;
    std::string narrow;
    for (wchar_t c : uuid) {
        if (c > 127) return false;
        narrow.push_back(static_cast<char>(c));
    }
    uint8_t b[16];
    return parse_uuid(narrow.c_str(), b);
}

std::wstring shm_path(const std::wstring& dir, const std::wstring& uuid) { return dir + L"\\" + uuid + L".shm"; }
std::wstring readers_path(const std::wstring& dir, const std::wstring& uuid) { return dir + L"\\" + uuid + L".readers"; }

sharpcam_result create_base_dir(const std::wstring& override_dir) {
    std::wstring base = override_dir.empty() ? base_dir() : override_dir;
    if (base.empty()) return fail(SHARPCAM_ERR_FAILED, "the ProgramData environment variable is not set");
    if (!override_dir.empty() && !valid_base_dir(base)) {
        return fail(SHARPCAM_ERR_INVALID_ARG, "transport_dir must be an absolute path without '..'");
    }
    // SYSTEM + Administrators full; Users, LocalService and ALL APPLICATION PACKAGES may traverse; Users may add
    // sub folders (their own <sid> folder). Nothing inherits: the per user folders get their own DACL.
    return win::create_dir_with_sddl(base, win::acl::kBaseDir);
}

sharpcam_result ensure_user_dir(std::wstring& out_dir, const std::wstring& override_base_dir) {
    std::wstring base = override_base_dir.empty() ? base_dir() : override_base_dir;
    if (base.empty()) return fail(SHARPCAM_ERR_FAILED, "the ProgramData environment variable is not set");
    if (GetFileAttributesW(base.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return fail(SHARPCAM_ERR_NOT_INSTALLED, "SharpCam is not installed on this machine (run sharpcam_install elevated once)");
    }
    std::wstring sid;
    if (!current_user_sid(sid) || !valid_sid_text(sid)) return fail(SHARPCAM_ERR_FAILED, "cannot determine the current user's SID");

    std::wstring dir = base + L"\\" + sid;
    // Producer: full control. FrameServer (LocalService) and AppContainer apps: read only.
    std::wstring sddl = win::acl::user_dir(sid);
    sharpcam_result r = win::create_dir_with_sddl(dir, sddl.c_str());
    if (r != SHARPCAM_OK) return r;

    // The folder may have been pre-created by someone else (Users can add sub folders): only trust our own.
    HANDLE h = CreateFileW(dir.c_str(), READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(map_error(GetLastError()), "cannot open '%ls' (error %lu)", dir.c_str(), GetLastError());
    BY_HANDLE_FILE_INFORMATION info{};
    bool plain_dir = GetFileInformationByHandle(h, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                     !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    bool trusted = false;
    if (plain_dir && GetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &sd) == ERROR_SUCCESS) {
        PSID user = nullptr;
        if (ConvertStringSidToSidW(sid.c_str(), &user)) {
            trusted = EqualSid(owner, user) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid) || IsWellKnownSid(owner, WinLocalSystemSid);
            LocalFree(user);
        }
    }
    if (sd) LocalFree(sd);
    CloseHandle(h);
    if (!trusted) {
        return fail(SHARPCAM_ERR_ACCESS_DENIED, "'%ls' is not owned by the current user or is a link, refusing to use it", dir.c_str());
    }
    out_dir = dir;
    return SHARPCAM_OK;
}

// ---- producer ---------------------------------------------------------------------------------------------------

Producer::~Producer() { close(); }

sharpcam_result Producer::create(const std::wstring& dir, const std::string& uuid, const Params& p) {
    close();
    std::wstring wuuid = widen_ascii(uuid);
    if (!valid_uuid_text(wuuid)) return fail(SHARPCAM_ERR_INVALID_ARG, "invalid device id");
    if (p.max_width < 2 || p.max_height < 2 || (p.max_width & 1) || (p.max_height & 1)) {
        return fail(SHARPCAM_ERR_INVALID_ARG, "max_width / max_height must be even and non zero");
    }

    shm_file_ = shm_path(dir, wuuid);
    readers_file_ = readers_path(dir, wuuid);

    DWORD err = 0;
    HANDLE readers = open_file(readers_file_, GENERIC_READ | GENERIC_WRITE, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, err);
    if (readers == INVALID_HANDLE_VALUE) return fail(map_error(err), "cannot open '%ls' (error %lu)", readers_file_.c_str(), err);
    readers_ = readers;
    if (!lock_byte(readers, kProducerLockOffset)) {
        close();
        return fail(SHARPCAM_ERR_BUSY, "a camera with this id is already running");
    }

    if (p.max_width > 16384 || p.max_height > 16384) {
        close();
        return fail(SHARPCAM_ERR_INVALID_ARG, "max_width x max_height is too large");
    }
    const uint64_t capacity = align_up(static_cast<uint64_t>(p.max_width) * p.max_height * 3 / 2, kPage);
    if (capacity > kMaxSlotCapacity) {
        close();
        return fail(SHARPCAM_ERR_INVALID_ARG, "max_width x max_height is too large");
    }
    const uint64_t header_size = align_up(sizeof(Header), kPage);
    const uint64_t total = header_size + capacity * kSlots;

    HANDLE file = open_file(shm_file_, GENERIC_READ | GENERIC_WRITE, OPEN_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, err);
    if (file == INVALID_HANDLE_VALUE) {
        close();
        return fail(map_error(err), "cannot open '%ls' (error %lu)", shm_file_.c_str(), err);
    }
    file_ = file;

    // Fixed capacity: only ever grow the file, never shrink it under a mapped reader.
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        err = GetLastError();
        close();
        return fail(map_error(err), "GetFileSizeEx failed (error %lu)", err);
    }
    if (static_cast<uint64_t>(size.QuadPart) < total) {
        LARGE_INTEGER to;
        to.QuadPart = static_cast<LONGLONG>(total);
        if (!SetFilePointerEx(file, to, nullptr, FILE_BEGIN) || !SetEndOfFile(file)) {
            err = GetLastError();
            close();
            return fail(map_error(err), "cannot size the shared memory file (error %lu)", err);
        }
    }

    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, static_cast<DWORD>(total >> 32), static_cast<DWORD>(total & 0xFFFFFFFFull), nullptr);
    if (!mapping) {
        err = GetLastError();
        close();
        return fail(map_error(err), "CreateFileMapping failed (error %lu)", err);
    }
    mapping_ = mapping;
    void* view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, static_cast<SIZE_T>(total));
    if (!view) {
        err = GetLastError();
        close();
        return fail(map_error(err), "MapViewOfFile failed (error %lu)", err);
    }
    base_ = static_cast<uint8_t*>(view);
    map_size_ = static_cast<size_t>(total);

    // A fresh header every time: stale readers simply see "no frame yet" until the first push.
    std::memset(base_, 0, static_cast<size_t>(header_size));
    Header* h = reinterpret_cast<Header*>(base_);
    h->layout_version = kLayoutVersion;
    h->header_size = static_cast<uint32_t>(header_size);
    h->slot_count = kSlots;
    h->slot_capacity = capacity;
    for (uint32_t i = 0; i < kSlots; ++i) h->slot_offset[i] = header_size + capacity * i;
    h->max_width = p.max_width;
    h->max_height = p.max_height;
    h->def_width = p.def_width;
    h->def_height = p.def_height;
    h->fps_num = p.fps_num ? p.fps_num : 30;
    h->fps_den = p.fps_den ? p.fps_den : 1;
    h->magic.store(kMagic, std::memory_order_release);  // published last
    header_ = h;
    next_frame_id_ = 1;
    owned_ = true;
    return SHARPCAM_OK;
}

void Producer::close() {
    if (header_) header_->producer_closed.store(1, std::memory_order_release);
    if (base_) UnmapViewOfFile(base_);
    if (mapping_) CloseHandle(mapping_);
    if (file_) CloseHandle(file_);
    if (readers_) {
        unlock_byte(readers_, kProducerLockOffset);
        CloseHandle(readers_);
    }
    base_ = nullptr;
    header_ = nullptr;
    mapping_ = file_ = readers_ = nullptr;
    map_size_ = 0;
    if (owned_) {
        // Best effort: a reader that still maps the file keeps it alive until it lets go. Only a producer that
        // completed create() owns the files (a create() that lost to another producer must not touch them).
        DeleteFileW(shm_file_.c_str());
        DeleteFileW(readers_file_.c_str());
    }
    owned_ = false;
    shm_file_.clear();
    readers_file_.clear();
}

bool Producer::begin(uint32_t width, uint32_t height, Slot& slot) {
    if (!header_) return false;
    const uint64_t need = static_cast<uint64_t>(width) * height * 3 / 2;
    if (need > header_->slot_capacity) return false;

    const size_t padded = static_cast<size_t>(align_up(need, sizeof(uint32_t)));
    if (staging_.size() < padded) staging_.resize(padded, 0);

    slot.y = staging_.data();
    slot.uv = staging_.data() + static_cast<size_t>(width) * height;
    slot.y_stride = width;
    slot.uv_stride = width;
    slot.width = width;
    slot.height = height;
    slot.data_size = static_cast<uint32_t>(need);
    return true;
}

void Producer::commit(const Slot& slot, uint64_t timestamp_ns) {
    if (!header_ || slot.data_size == 0 || slot.data_size > header_->slot_capacity) return;

    const uint32_t latest = header_->latest.load(std::memory_order_relaxed);
    const uint32_t idx = latest % kSlots;  // round-robin across kSlots (readers stay on latest - 1)
    SlotHeader& sh = header_->slot[idx];
    const uint64_t seq = sh.seq.load(std::memory_order_relaxed);
    sh.seq.store(seq + 1, std::memory_order_relaxed);  // odd: write in progress
    std::atomic_thread_fence(std::memory_order_release);

    sh.width.store(slot.width, std::memory_order_relaxed);
    sh.height.store(slot.height, std::memory_order_relaxed);
    sh.format.store(kFormatNv12, std::memory_order_relaxed);
    sh.stride_y.store(slot.y_stride, std::memory_order_relaxed);
    sh.stride_uv.store(slot.uv_stride, std::memory_order_relaxed);
    sh.data_size.store(slot.data_size, std::memory_order_relaxed);
    sh.frame_id.store(next_frame_id_++, std::memory_order_relaxed);
    sh.timestamp_ns.store(timestamp_ns, std::memory_order_relaxed);

    // Atomic 32-bit word stores eliminate C++20 data races with concurrent read-only readers
    // (pure MOV on x86/x64, never emits read-modify-write instructions on PAGE_READONLY views).
    auto* dst_words = reinterpret_cast<std::atomic<uint32_t>*>(base_ + header_->slot_offset[idx]);
    const size_t full_words = slot.data_size / sizeof(uint32_t);
    const size_t rem = slot.data_size % sizeof(uint32_t);
    for (size_t i = 0; i < full_words; ++i) {
        uint32_t word;
        std::memcpy(&word, staging_.data() + i * sizeof(uint32_t), sizeof(uint32_t));
        dst_words[i].store(word, std::memory_order_relaxed);
    }
    if (rem != 0) {
        uint32_t tail = 0;
        std::memcpy(&tail, staging_.data() + full_words * sizeof(uint32_t), rem);
        dst_words[full_words].store(tail, std::memory_order_relaxed);
    }

    sh.seq.store(seq + 2, std::memory_order_release);  // even again: the slot is stable
    header_->latest.store(idx + 1, std::memory_order_release);
    header_->frames_written.fetch_add(1, std::memory_order_relaxed);
}

uint32_t Producer::count_readers() const {
    if (!readers_) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < kReaderSlots; ++i) {
        if (lock_byte(readers_, i)) {
            unlock_byte(readers_, i);  // free slot: give it back immediately
        } else if (GetLastError() == ERROR_LOCK_VIOLATION) {
            ++n;
        }
    }
    return n;
}

// ---- reader -----------------------------------------------------------------------------------------------------

Reader::~Reader() { close(); }

uint32_t Reader::open(const std::wstring& dir, const std::wstring& uuid) {
    close();
    if (!valid_uuid_text(uuid)) return ERROR_INVALID_PARAMETER;

    DWORD err = 0;
    HANDLE file = open_file(shm_path(dir, uuid), GENERIC_READ, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, err);
    if (file == INVALID_HANDLE_VALUE) return err ? err : ERROR_INVALID_DATA;
    file_ = file;

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || static_cast<uint64_t>(size.QuadPart) < sizeof(Header)) {
        close();
        return ERROR_INVALID_DATA;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) {
        err = GetLastError();
        close();
        return err;
    }
    mapping_ = mapping;
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        err = GetLastError();
        close();
        return err;
    }
    header_ = static_cast<const Header*>(view);
    map_size_ = static_cast<size_t>(size.QuadPart);

    const Header* h = header_;
    bool ok = h->magic.load(std::memory_order_acquire) == kMagic && h->layout_version == kLayoutVersion && h->slot_count == kSlots &&
              h->header_size >= sizeof(Header) && h->slot_capacity > 0 && h->slot_capacity <= kMaxSlotCapacity;
    for (uint32_t i = 0; ok && i < kSlots; ++i) ok = h->slot_offset[i] + h->slot_capacity <= map_size_;
    if (!ok) {
        close();
        return ERROR_INVALID_DATA;
    }

    // Claim a counted reader slot. Reading works without one (all slots taken / no lock file).
    HANDLE readers = open_file(readers_path(dir, uuid), GENERIC_READ, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, err);
    if (readers != INVALID_HANDLE_VALUE) {
        readers_ = readers;
        for (uint32_t i = 0; i < kReaderSlots; ++i) {
            if (lock_byte(readers, i)) {
                slot_ = static_cast<int>(i);
                break;
            }
        }
    }
    return 0;
}

void Reader::close() {
    if (header_) UnmapViewOfFile(header_);
    if (mapping_) CloseHandle(mapping_);
    if (file_) CloseHandle(file_);
    if (readers_) CloseHandle(readers_);  // the kernel releases the byte lock with the handle
    header_ = nullptr;
    mapping_ = file_ = readers_ = nullptr;
    map_size_ = 0;
    slot_ = -1;
}

bool Reader::producer_closed() const { return header_ && header_->producer_closed.load(std::memory_order_acquire) != 0; }

Reader::Poll Reader::poll(uint8_t* dst, size_t cap, FrameInfo& info, uint64_t& last_frame_id) {
    if (!header_) return Poll::NoFrame;
    const uint8_t* base = reinterpret_cast<const uint8_t*>(header_);

    for (int attempt = 0; attempt < 8; ++attempt) {
        const uint32_t latest = header_->latest.load(std::memory_order_acquire);
        if (latest == 0) return Poll::NoFrame;
        if (latest > kSlots) return Poll::Unchanged;
        const SlotHeader& sh = header_->slot[latest - 1];

        const uint64_t s1 = sh.seq.load(std::memory_order_acquire);
        if (s1 & 1) continue;  // being written, another slot is current

        const uint64_t frame_id = sh.frame_id.load(std::memory_order_relaxed);
        if (frame_id == last_frame_id) return Poll::Unchanged;

        const uint32_t w = sh.width.load(std::memory_order_relaxed);
        const uint32_t h = sh.height.load(std::memory_order_relaxed);
        const uint32_t sy = sh.stride_y.load(std::memory_order_relaxed);
        const uint32_t suv = sh.stride_uv.load(std::memory_order_relaxed);
        const uint32_t fmt = sh.format.load(std::memory_order_relaxed);
        const uint64_t off = header_->slot_offset[latest - 1];
        const uint64_t ysize = static_cast<uint64_t>(sy) * h;
        const uint64_t uvsize = static_cast<uint64_t>(suv) * (h / 2);
        const uint64_t total_bytes = ysize + uvsize;
        const uint64_t word_bytes = align_up(total_bytes, sizeof(uint32_t));
        const bool sane = fmt == kFormatNv12 && w >= 2 && h >= 2 && !(w & 1) && !(h & 1) && sy >= w && suv >= w &&
                          word_bytes <= header_->slot_capacity && off + word_bytes <= map_size_ && total_bytes <= cap;
        if (!sane) {
            // Either a torn read (the retry below catches it) or a header that does not fit this mapping.
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sh.seq.load(std::memory_order_relaxed) != s1) continue;
            return Poll::Unchanged;
        }

        const uint64_t ts = sh.timestamp_ns.load(std::memory_order_relaxed);
        const auto* src_words = reinterpret_cast<const std::atomic<uint32_t>*>(base + off);
        const size_t full_words = static_cast<size_t>(total_bytes) / sizeof(uint32_t);
        const size_t rem = static_cast<size_t>(total_bytes) % sizeof(uint32_t);
        for (size_t i = 0; i < full_words; ++i) {
            const uint32_t word = src_words[i].load(std::memory_order_relaxed);
            std::memcpy(dst + i * sizeof(uint32_t), &word, sizeof(uint32_t));
        }
        if (rem != 0) {
            const uint32_t tail = src_words[full_words].load(std::memory_order_relaxed);
            std::memcpy(dst + full_words * sizeof(uint32_t), &tail, rem);
        }

        std::atomic_thread_fence(std::memory_order_acquire);
        if (sh.seq.load(std::memory_order_relaxed) != s1) continue;  // overwritten while copying

        info.width = w;
        info.height = h;
        info.stride_y = sy;
        info.stride_uv = suv;
        info.frame_id = frame_id;
        info.timestamp_ns = ts;
        last_frame_id = frame_id;
        return Poll::NewFrame;
    }
    return Poll::Unchanged;
}

}  // namespace sc::shm
