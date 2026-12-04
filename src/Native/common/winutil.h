// Small Windows helpers shared by the shm transport, the installer and the backends. No windows.h in this header.
#pragma once

#include <cstdint>
#include <string>

#include "sharpcam/sharpcam.h"

namespace sc::win {

std::wstring widen(const std::string& utf8);
std::string narrow(const std::wstring& wide);

// True when the process runs elevated (UAC administrator token).
bool is_elevated();

// Windows build number (RtlGetVersion, not affected by manifest version lies). 0 on failure.
uint32_t os_build();

// Full path of the module that contains this code (sharpcam.dll), "" on failure.
std::wstring module_path();

// FNV-1a 64 over a file's bytes; ok=false when the file cannot be read.
uint64_t hash_file(const std::wstring& path, bool& ok);
std::string hex64(uint64_t v);

// Monotonic nanoseconds (QueryPerformanceCounter).
int64_t now_ns();

// Maps a Win32 error to the closest result code.
sharpcam_result map_error(uint32_t win32_error);

// Creates a directory with an explicit protected DACL given as SDDL; an existing directory is not an error.
sharpcam_result create_dir_with_sddl(const std::wstring& path, const wchar_t* sddl);

}  // namespace sc::win
