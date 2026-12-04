// Every folder SharpCam creates on Windows and the access it gives to whom. One place, so code and tests agree.
//
//   SY system, BA administrators, BU users, LS LocalService (the FrameServer account), AC ALL APPLICATION PACKAGES
//   0x1200a9 = read + execute (FILE_GENERIC_READ | FILE_GENERIC_EXECUTE),  0x1200ad = the same + FILE_ADD_SUBDIRECTORY
#pragma once

#include <string>

namespace sc::win::acl {

// %ProgramData%\SharpCam (created by sharpcam_install): everybody may traverse it, users may add their own <sid> folder.
// Nothing inherits: each user folder carries its own DACL.
inline constexpr wchar_t kBaseDir[] = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200ad;;;BU)(A;;0x1200a9;;;LS)(A;;0x1200a9;;;AC)";

// %ProgramData%\SharpCam\<sid>: the producer (that user) has full control, FrameServer and AppContainer apps read only.
// The ACEs inherit, so the .shm / .readers files created inside are producer read/write, readers read only.
inline std::wstring user_dir(const std::wstring& user_sid) {
    return L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + user_sid + L")(A;OICI;0x1200a9;;;LS)(A;OICI;0x1200a9;;;AC)";
}

// The folder the library is copied to (default %CommonProgramFiles%\SharpCam): administrators write, everybody reads.
inline constexpr wchar_t kInstallDir[] = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)(A;OICI;0x1200a9;;;LS)(A;OICI;0x1200a9;;;AC)";

}  // namespace sc::win::acl
