#include "winutil.h"

#include <vector>

#include "error.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

namespace sc::win {

std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& wide) {
    if (wide.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool is_elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD size = 0;
    bool ok = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &size) && e.TokenIsElevated;
    CloseHandle(token);
    return ok;
}

uint32_t os_build() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return 0;
    auto fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
    if (!fn) return 0;
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (fn(&vi) != 0) return 0;
    return vi.dwBuildNumber;
}

namespace {
void module_anchor() {}
}  // namespace

std::wstring module_path() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&module_anchor), &module)) {
        return L"";
    }
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return L"";
        if (n < path.size()) {
            path.resize(n);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

uint64_t hash_file(const std::wstring& path, bool& ok) {
    ok = false;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint64_t hash = 1469598103934665603ull;
    std::vector<uint8_t> buf(64 * 1024);
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
            CloseHandle(h);
            return 0;
        }
        if (got == 0) break;
        for (DWORD i = 0; i < got; ++i) {
            hash ^= buf[i];
            hash *= 1099511628211ull;
        }
    }
    CloseHandle(h);
    ok = true;
    return hash;
}

std::string hex64(uint64_t v) {
    static const char* hex = "0123456789abcdef";
    std::string s(16, '0');
    for (int i = 15; i >= 0; --i) {
        s[static_cast<size_t>(i)] = hex[v & 15];
        v >>= 4;
    }
    return s;
}

int64_t now_ns() {
    static const LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    const int64_t whole = c.QuadPart / freq.QuadPart;
    const int64_t rest = c.QuadPart % freq.QuadPart;
    return whole * 1000000000ll + rest * 1000000000ll / freq.QuadPart;
}

sharpcam_result map_error(uint32_t err) {
    if (err == ERROR_ACCESS_DENIED) return SHARPCAM_ERR_ACCESS_DENIED;
    if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) return SHARPCAM_ERR_BUSY;
    return SHARPCAM_ERR_FAILED;
}

namespace {
void ensure_parent_dirs(const std::wstring& path) {
    // Walk past drive prefix (e.g. "C:\") and create intermediate folders if missing.
    size_t pos = path.size() >= 3 && path[1] == L':' ? 3 : 0;
    while ((pos = path.find_first_of(L"\\/", pos)) != std::wstring::npos) {
        std::wstring sub = path.substr(0, pos);
        if (!sub.empty()) CreateDirectoryW(sub.c_str(), nullptr);
        ++pos;
    }
}
}  // namespace

sharpcam_result create_dir_with_sddl(const std::wstring& path, const wchar_t* sddl) {
    ensure_parent_dirs(path);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) {
        return fail(SHARPCAM_ERR_FAILED, "cannot build the folder ACL (error %lu)", GetLastError());
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    BOOL ok = CreateDirectoryW(path.c_str(), &sa);
    DWORD err = ok ? 0 : GetLastError();
    LocalFree(sd);
    if (ok || err == ERROR_ALREADY_EXISTS) return SHARPCAM_OK;
    return fail(map_error(err), "cannot create the folder '%ls' (error %lu)", path.c_str(), err);
}

}  // namespace sc::win
