// Windows: backend selection, probe, install / uninstall (registry + file copy), create.
#include "win_platform.h"

#include <cstdio>
#include <cwctype>
#include <memory>

#include "backend.h"
#include "error.h"
#include "shm.h"
#include "uuid.h"
#include "win_acl.h"
#include "win_ids.h"
#include "win_producer.h"
#include "winutil.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

namespace sc {

namespace {

constexpr uint32_t kWin11Build = 22000;

// ---- registry helpers (HKLM, the process' own registry view) -----------------------------------------------------

LSTATUS reg_set_sz(const std::wstring& subkey, const wchar_t* name, const std::wstring& value) {
    HKEY key = nullptr;
    LSTATUS s = RegCreateKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (s != ERROR_SUCCESS) return s;
    s = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return s;
}

LSTATUS reg_set_dword(const std::wstring& subkey, const wchar_t* name, DWORD value) {
    HKEY key = nullptr;
    LSTATUS s = RegCreateKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (s != ERROR_SUCCESS) return s;
    s = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return s;
}

bool reg_get_sz(const std::wstring& subkey, const wchar_t* name, std::wstring& out) {
    DWORD size = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size < 2) return false;
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_LOCAL_MACHINE, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr, buf.data(), &size) != ERROR_SUCCESS) return false;
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    out = buf;
    return true;
}

bool reg_key_exists(const std::wstring& subkey) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

bool reg_key_has_subkeys(const std::wstring& subkey) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    DWORD n = 0;
    RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &n, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    return n > 0;
}

sharpcam_result reg_check(LSTATUS s, const char* what) {
    if (s == ERROR_SUCCESS) return SHARPCAM_OK;
    return fail(win::map_error(static_cast<uint32_t>(s)), "registry: %s failed (error %ld)", what, static_cast<long>(s));
}

// ---- identity of the library in use -------------------------------------------------------------------------------

struct LibIdentity {
    std::wstring path;
    uint64_t hash = 0;
    bool ok = false;
};

const LibIdentity& this_library() {
    static const LibIdentity id = [] {
        LibIdentity i;
        i.path = win::module_path();
        if (!i.path.empty()) i.hash = win::hash_file(i.path, i.ok);
        return i;
    }();
    return id;
}

uint32_t caps_for(sharpcam_backend b) {
    if (b == SHARPCAM_BACKEND_WIN_MF) return SHARPCAM_CAP_NEEDS_INSTALL | SHARPCAM_CAP_ADMIN_INSTALL | SHARPCAM_CAP_DYNAMIC_RENAME | SHARPCAM_CAP_DYNAMIC_RESIZE;
    return SHARPCAM_CAP_NEEDS_INSTALL | SHARPCAM_CAP_ADMIN_INSTALL | SHARPCAM_CAP_DYNAMIC_RESIZE;  // DirectShow: no rename without elevation
}

std::wstring dshow_instance_key(const std::wstring& clsid) { return std::wstring(win::kRegDshowInstances) + clsid; }
std::wstring clsid_key(const std::wstring& clsid) { return std::wstring(win::kRegClasses) + clsid; }

std::wstring file_name_of(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? path : path.substr(p + 1);
}

bool same_path(const std::wstring& a, const std::wstring& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }

// ---- install helpers ----------------------------------------------------------------------------------------------

sharpcam_result copy_library(const std::string& install_dir_utf8, std::wstring& installed_path) {
    const LibIdentity& lib = this_library();
    if (!lib.ok) return fail(SHARPCAM_ERR_FAILED, "cannot read the running sharpcam library (%ls)", lib.path.c_str());

    std::wstring dir;
    if (!install_dir_utf8.empty()) {
        dir = win::widen(install_dir_utf8);
        if (dir.empty()) return fail(SHARPCAM_ERR_INVALID_ARG, "install_dir is not valid UTF-8");
        while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
        if (!shm::valid_base_dir(dir)) return fail(SHARPCAM_ERR_INVALID_ARG, "install_dir must be an absolute path without '..'");
    } else {
        wchar_t buf[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"CommonProgramFiles", buf, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return fail(SHARPCAM_ERR_FAILED, "the CommonProgramFiles environment variable is not set");
        dir = std::wstring(buf) + L"\\SharpCam";
    }
    // Administrators write, everybody else (Users, LocalService/FrameServer, AppContainer apps) reads and executes.
    if (auto r = win::create_dir_with_sddl(dir, win::acl::kInstallDir);
        r != SHARPCAM_OK) {
        return r;
    }

    const std::wstring dest = dir + L"\\" + file_name_of(lib.path);
    installed_path = dest;
    if (same_path(dest, lib.path)) return SHARPCAM_OK;  // already running from the install folder

    bool dest_ok = false;
    uint64_t dest_hash = win::hash_file(dest, dest_ok);
    if (dest_ok && dest_hash == lib.hash) return SHARPCAM_OK;  // identical copy is already there

    // Copy next to the destination first, then swap: the old file may be loaded by FrameServer or an app, and a loaded
    // DLL can be renamed but not overwritten.
    const std::wstring tmp = dest + L".new";
    if (!CopyFileW(lib.path.c_str(), tmp.c_str(), FALSE)) {
        DWORD e = GetLastError();
        return fail(win::map_error(e), "cannot copy the library to '%ls' (error %lu)", tmp.c_str(), e);
    }
    if (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES) {
        const std::wstring old = dest + L".old" + std::to_wstring(GetTickCount64());
        if (!MoveFileExW(dest.c_str(), old.c_str(), 0)) {
            DWORD e = GetLastError();
            DeleteFileW(tmp.c_str());
            return fail(win::map_error(e), "cannot replace '%ls' (error %lu)", dest.c_str(), e);
        }
        DeleteFileW(old.c_str());  // works when nothing has it loaded; otherwise it is cleaned up by the next install
    }
    if (!MoveFileExW(tmp.c_str(), dest.c_str(), 0)) {
        DWORD e = GetLastError();
        DeleteFileW(tmp.c_str());
        return fail(win::map_error(e), "cannot place the library at '%ls' (error %lu)", dest.c_str(), e);
    }
    // Sweep leftovers of earlier updates.
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((dest + L".old*").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return SHARPCAM_OK;
}

sharpcam_result register_com_class(const std::wstring& clsid, const std::wstring& display_name, const std::wstring& dll_path) {
    const std::wstring key = clsid_key(clsid);
    if (auto r = reg_check(reg_set_sz(key, nullptr, display_name), "CLSID"); r != SHARPCAM_OK) return r;
    if (auto r = reg_check(reg_set_sz(key + L"\\InprocServer32", nullptr, dll_path), "InprocServer32"); r != SHARPCAM_OK) return r;
    return reg_check(reg_set_sz(key + L"\\InprocServer32", L"ThreadingModel", L"Both"), "ThreadingModel");
}

}  // namespace

// ---- exported to the backends -------------------------------------------------------------------------------------

std::wstring clsid_text(const std::string& uuid) {
    std::wstring w = L"{" + win::widen(uuid) + L"}";
    for (auto& c : w) c = static_cast<wchar_t>(std::towupper(c));
    return w;
}

bool mf_virtual_camera_available(std::string& why) {
    HMODULE sensorgroup = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool has_create = sensorgroup && GetProcAddress(sensorgroup, "MFCreateVirtualCamera") != nullptr;
    if (sensorgroup) FreeLibrary(sensorgroup);
    if (!has_create) {
        why = "Media Foundation virtual camera support (mfsensorgroup.dll) is not available on this Windows (Media Feature Pack missing?)";
        return false;
    }
    HMODULE mfplat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mfplat) {
        why = "mfplat.dll is not available on this Windows (Media Feature Pack missing?)";
        return false;
    }
    FreeLibrary(mfplat);
    return true;
}

sharpcam_result dshow_set_friendly_name(const std::string& uuid, const std::string& name) {
    const std::wstring clsid = clsid_text(uuid);
    const std::wstring wname = win::widen(name);
    if (wname.empty()) return fail(SHARPCAM_ERR_INVALID_ARG, "name is not valid UTF-8");

    HKEY key = nullptr;
    LSTATUS s = RegOpenKeyExW(HKEY_LOCAL_MACHINE, dshow_instance_key(clsid).c_str(), 0, KEY_SET_VALUE, &key);
    if (s == ERROR_FILE_NOT_FOUND) return fail(SHARPCAM_ERR_NOT_INSTALLED, "the DirectShow device is not installed");
    if (s == ERROR_ACCESS_DENIED) return fail(SHARPCAM_ERR_ACCESS_DENIED, "renaming a DirectShow camera needs an elevated process");
    if (s != ERROR_SUCCESS) return fail(SHARPCAM_ERR_FAILED, "cannot open the device key (error %ld)", static_cast<long>(s));
    s = RegSetValueExW(key, L"FriendlyName", 0, REG_SZ, reinterpret_cast<const BYTE*>(wname.c_str()), static_cast<DWORD>((wname.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (s != ERROR_SUCCESS) return fail(win::map_error(static_cast<uint32_t>(s)), "cannot write FriendlyName (error %ld)", static_cast<long>(s));
    reg_set_sz(clsid_key(clsid), nullptr, wname);  // best effort: the CLSID's default value mirrors the name
    return SHARPCAM_OK;
}

bool device_registered(const std::string& uuid) { return reg_key_exists(std::wstring(win::kRegRoot) + L"\\Devices\\" + win::widen(uuid)); }

sharpcam_result com_register_self() {
    if (!win::is_elevated()) return fail(SHARPCAM_ERR_ACCESS_DENIED, "registering the COM server needs an elevated process");
    const std::wstring path = win::module_path();
    if (path.empty()) return fail(SHARPCAM_ERR_FAILED, "cannot determine the library path");
    return register_com_class(win::kClsidMfSourceText, L"SharpCam Virtual Camera Source", path);
}

sharpcam_result com_unregister_self() {
    if (!win::is_elevated()) return fail(SHARPCAM_ERR_ACCESS_DENIED, "unregistering the COM server needs an elevated process");
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, clsid_key(win::kClsidMfSourceText).c_str());
    return SHARPCAM_OK;
}

// ---- platform contract ----------------------------------------------------------------------------------------------

sharpcam_result platform_resolve_backend(sharpcam_backend requested, sharpcam_backend& resolved) {
    switch (requested) {
        case SHARPCAM_BACKEND_AUTO:
            resolved = win::os_build() >= kWin11Build ? SHARPCAM_BACKEND_WIN_MF : SHARPCAM_BACKEND_WIN_DSHOW;
            return SHARPCAM_OK;
        case SHARPCAM_BACKEND_WIN_MF:
        case SHARPCAM_BACKEND_WIN_DSHOW:
            resolved = requested;
            return SHARPCAM_OK;
        case SHARPCAM_BACKEND_LINUX_PIPEWIRE:
            return fail(SHARPCAM_ERR_UNSUPPORTED_OS, "the PipeWire backend does not exist on Windows");
    }
    return fail(SHARPCAM_ERR_INVALID_ARG, "unknown backend %d", static_cast<int>(requested));
}

sharpcam_result platform_probe(const Device& dev, sharpcam_backend backend, sharpcam_info& info) {
    info.caps = caps_for(backend);

    std::wstring clsid;
    if (backend == SHARPCAM_BACKEND_WIN_MF) {
        if (win::os_build() < kWin11Build) return fail(SHARPCAM_ERR_UNSUPPORTED_OS, "the Media Foundation virtual camera needs Windows 11 (build 22000+), this is build %u", win::os_build());
        std::string why;
        if (!mf_virtual_camera_available(why)) return fail(SHARPCAM_ERR_NO_BACKEND, "%s", why.c_str());
        clsid = win::kClsidMfSourceText;
    } else {
        clsid = clsid_text(dev.id);
    }

    std::wstring path;
    bool registered = reg_get_sz(clsid_key(clsid) + L"\\InprocServer32", nullptr, path);
    if (registered && backend == SHARPCAM_BACKEND_WIN_DSHOW) registered = reg_key_exists(dshow_instance_key(clsid));
    if (registered && backend == SHARPCAM_BACKEND_WIN_MF) registered = device_registered(dev.id);
    if (!registered) return fail(SHARPCAM_ERR_NOT_INSTALLED, "SharpCam is not installed for this device (run sharpcam_install elevated)");

    std::wstring version;
    if (reg_get_sz(win::kRegRoot, L"Version", version)) std::snprintf(info.installed_version, sizeof(info.installed_version), "%s", win::narrow(version).c_str());

    bool file_ok = false;
    uint64_t file_hash = win::hash_file(path, file_ok);
    if (!file_ok) return fail(SHARPCAM_ERR_NOT_INSTALLED, "the registered library '%ls' is missing, run sharpcam_install again", path.c_str());

    info.installed = 1;
    const LibIdentity& lib = this_library();
    if (lib.ok && file_hash != lib.hash) {
        info.update_required = 1;
        return fail(SHARPCAM_ERR_UPDATE_REQUIRED, "the installed library '%ls' differs from the one in use, run sharpcam_install again", path.c_str());
    }
    return SHARPCAM_OK;
}

sharpcam_result platform_install(const Device& dev, sharpcam_backend backend, const std::string& install_dir,
                                 const std::string& transport_dir) {
    if (!win::is_elevated()) return fail(SHARPCAM_ERR_ACCESS_DENIED, "sharpcam_install needs an elevated (administrator) process");
    if (backend == SHARPCAM_BACKEND_WIN_MF) {
        if (win::os_build() < kWin11Build) return fail(SHARPCAM_ERR_UNSUPPORTED_OS, "the Media Foundation virtual camera needs Windows 11 (build 22000+)");
        std::string why;
        if (!mf_virtual_camera_available(why)) return fail(SHARPCAM_ERR_NO_BACKEND, "%s", why.c_str());
    }

    std::wstring wtransport;
    if (!transport_dir.empty()) {
        wtransport = win::widen(transport_dir);
        if (wtransport.empty()) return fail(SHARPCAM_ERR_INVALID_ARG, "transport_dir is not valid UTF-8");
        while (wtransport.size() > 3 && (wtransport.back() == L'\\' || wtransport.back() == L'/')) wtransport.pop_back();
        if (!shm::valid_base_dir(wtransport)) return fail(SHARPCAM_ERR_INVALID_ARG, "transport_dir must be an absolute path without '..'");
    }

    if (auto r = shm::create_base_dir(wtransport); r != SHARPCAM_OK) return r;
    std::wstring dll;
    if (auto r = copy_library(install_dir, dll); r != SHARPCAM_OK) return r;

    const std::wstring wname = win::widen(dev.name);
    const std::wstring clsid = backend == SHARPCAM_BACKEND_WIN_MF ? std::wstring(win::kClsidMfSourceText) : clsid_text(dev.id);

    if (backend == SHARPCAM_BACKEND_WIN_MF) {
        if (auto r = register_com_class(clsid, L"SharpCam Virtual Camera Source", dll); r != SHARPCAM_OK) return r;
    } else {
        if (auto r = register_com_class(clsid, wname, dll); r != SHARPCAM_OK) return r;
        const std::wstring inst = dshow_instance_key(clsid);
        if (auto r = reg_check(reg_set_sz(inst, L"CLSID", clsid), "Instance CLSID"); r != SHARPCAM_OK) return r;
        if (auto r = reg_check(reg_set_sz(inst, L"FriendlyName", wname), "Instance FriendlyName"); r != SHARPCAM_OK) return r;
    }

    // Book keeping: the shared files go away with the last registered device.
    const LibIdentity& lib = this_library();
    reg_set_sz(win::kRegRoot, L"Version", win::widen(SHARPCAM_VERSION_STRING));
    reg_set_sz(win::kRegRoot, L"Hash", win::widen(win::hex64(lib.hash)));
    reg_set_sz(win::kRegRoot, L"Path", dll);
    const std::wstring record = std::wstring(win::kRegRoot) + L"\\Devices\\" + win::widen(dev.id);
    reg_set_dword(record, L"Backend", static_cast<DWORD>(backend));
    reg_set_sz(record, L"Name", wname);
    if (!wtransport.empty()) {
        reg_set_sz(record, L"TransportDir", wtransport);
    } else {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, record.c_str(), 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
            RegDeleteValueW(key, L"TransportDir");
            RegCloseKey(key);
        }
    }
    return SHARPCAM_OK;
}

sharpcam_result platform_uninstall(const Device& dev, sharpcam_backend backend) {
    if (!win::is_elevated()) return fail(SHARPCAM_ERR_ACCESS_DENIED, "sharpcam_uninstall needs an elevated (administrator) process");

    if (backend == SHARPCAM_BACKEND_WIN_DSHOW) {
        const std::wstring clsid = clsid_text(dev.id);
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, dshow_instance_key(clsid).c_str());
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, clsid_key(clsid).c_str());
    }
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, (std::wstring(win::kRegRoot) + L"\\Devices\\" + win::widen(dev.id)).c_str());

    if (reg_key_has_subkeys(std::wstring(win::kRegRoot) + L"\\Devices")) return SHARPCAM_OK;  // other cameras still use the shared files

    // Last device gone: drop the shared Media Foundation class, the files and the bookkeeping.
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, clsid_key(win::kClsidMfSourceText).c_str());
    std::wstring dll;
    reg_get_sz(win::kRegRoot, L"Path", dll);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, win::kRegRoot);
    if (!dll.empty()) {
        DeleteFileW(dll.c_str());  // fails while FrameServer / an app still has it loaded; harmless
        size_t p = dll.find_last_of(L"\\/");
        if (p != std::wstring::npos) RemoveDirectoryW(dll.substr(0, p).c_str());
    }
    return SHARPCAM_OK;
}

sharpcam_result platform_create(const Config& cfg, sharpcam_backend backend, std::unique_ptr<Backend>& out) {
    sharpcam_info info{};
    info.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_info);
    sharpcam_result r = platform_probe(cfg.device, backend, info);
    // An out of date copy still works as long as the shared memory layout matches; the app decides about re-installing.
    if (r != SHARPCAM_OK && r != SHARPCAM_ERR_UPDATE_REQUIRED) return r;

    sharpcam_result created = SHARPCAM_OK;
    out = backend == SHARPCAM_BACKEND_WIN_MF ? make_mf_backend(cfg, created) : make_dshow_backend(cfg, created);
    if (created != SHARPCAM_OK) out.reset();
    return created;
}

}  // namespace sc
