// The folder / ACL flow of sharpcam_install and the producer, run against a scratch %ProgramData%. Verifies what the
// design relies on: FrameServer (LocalService) and AppContainer apps can read the producer's files, other users cannot
// write them, the SDDL strings parse, and a foreign pre-created folder is refused.
#include <windows.h>
// order matters
#include <aclapi.h>
#include <sddl.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "check.h"
#include "shm.h"
#include "win_acl.h"

namespace {

struct ScratchProgramData {
    std::wstring root;
    std::wstring previous;
    ScratchProgramData() {
        wchar_t buf[MAX_PATH] = {};
        GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH);
        previous = buf;
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        root = std::wstring(tmp) + L"sharpcam-acl-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        CreateDirectoryW(root.c_str(), nullptr);
        SetEnvironmentVariableW(L"ProgramData", root.c_str());
    }
    ~ScratchProgramData() {
        SetEnvironmentVariableW(L"ProgramData", previous.c_str());
        // the test removes its own files; whatever is left is a leftover in %TEMP%
    }
};

// Does the DACL of `path` contain an ALLOW ace for `sid_text` that grants at least all bits of `mask`?
bool grants(const std::wstring& path, const wchar_t* sid_text, DWORD mask) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    PACL dacl = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS) return false;
    PSID want = nullptr;
    bool found = false;
    if (ConvertStringSidToSidW(sid_text, &want)) {
        for (DWORD i = 0; dacl && i < dacl->AceCount && !found; ++i) {
            void* ace = nullptr;
            if (!GetAce(dacl, i, &ace)) break;
            auto* header = static_cast<ACE_HEADER*>(ace);
            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
            auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
            if (EqualSid(reinterpret_cast<PSID>(&allowed->SidStart), want) && (allowed->Mask & mask) == mask) found = true;
        }
        LocalFree(want);
    }
    LocalFree(sd);
    return found;
}

constexpr DWORD kReadExecute = 0x1200a9;
constexpr const wchar_t* kLocalService = L"S-1-5-19";
constexpr const wchar_t* kAllAppPackages = L"S-1-15-2-1";
constexpr const wchar_t* kUsers = L"S-1-5-32-545";

void cleanup(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (std::wstring(fd.cFileName) != L"." && std::wstring(fd.cFileName) != L"..") DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

}  // namespace

TEST(acl_sddl_strings_are_valid) {
    std::wstring sid;
    CHECK(sc::shm::current_user_sid(sid));
    for (const std::wstring& sddl : {std::wstring(sc::win::acl::kBaseDir), sc::win::acl::user_dir(sid), std::wstring(sc::win::acl::kInstallDir)}) {
        PSECURITY_DESCRIPTOR sd = nullptr;
        BOOL ok = ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr);
        CHECK(ok);
        if (sd) LocalFree(sd);
    }
}

TEST(acl_user_folder_flow_gives_framserver_and_app_packages_read_access) {
    ScratchProgramData pd;
    std::wstring sid;
    CHECK(sc::shm::current_user_sid(sid));

    // sharpcam_install's part (here without elevation, in the scratch folder)
    CHECK_EQ(sc::shm::create_base_dir(), SHARPCAM_OK);
    const std::wstring base = sc::shm::base_dir();
    CHECK(grants(base, kLocalService, kReadExecute));
    CHECK(grants(base, kAllAppPackages, kReadExecute));
    CHECK(grants(base, kUsers, kReadExecute | FILE_ADD_SUBDIRECTORY));

    // the producer's part
    std::wstring dir;
    CHECK_EQ(sc::shm::ensure_user_dir(dir), SHARPCAM_OK);
    CHECK(dir == base + L"\\" + sid);
    CHECK(grants(dir, sid.c_str(), FILE_ALL_ACCESS));
    CHECK(grants(dir, kLocalService, kReadExecute));
    CHECK(grants(dir, kAllAppPackages, kReadExecute));
    CHECK(!grants(dir, kUsers, FILE_WRITE_DATA));  // other users get nothing here

    std::wstring again;
    CHECK_EQ(sc::shm::ensure_user_dir(again), SHARPCAM_OK);  // existing folder: owner / link checks pass
    CHECK(again == dir);

    // the files created inside inherit it: the producer writes, FrameServer reads
    sc::shm::Params p;
    p.max_width = 64;
    p.max_height = 64;
    sc::shm::Producer prod;
    CHECK_EQ(prod.create(dir, "3f2504e0-4f89-11d3-9a0c-0305e82c3303", p), SHARPCAM_OK);
    const std::wstring shm = sc::shm::shm_path(dir, L"3f2504e0-4f89-11d3-9a0c-0305e82c3303");
    const std::wstring readers = sc::shm::readers_path(dir, L"3f2504e0-4f89-11d3-9a0c-0305e82c3303");
    CHECK(grants(shm, sid.c_str(), FILE_GENERIC_READ | FILE_GENERIC_WRITE));
    CHECK(grants(shm, kLocalService, kReadExecute));
    CHECK(!grants(shm, kLocalService, FILE_WRITE_DATA));  // readers can never write the frames
    CHECK(grants(shm, kAllAppPackages, kReadExecute));
    CHECK(grants(readers, kLocalService, kReadExecute));  // LockFileEx only needs read access
    prod.close();
    cleanup(dir);
    RemoveDirectoryW(base.c_str());
    RemoveDirectoryW(pd.root.c_str());
}

TEST(acl_foreign_sid_folder_is_not_reused_as_ours) {
    ScratchProgramData pd;
    CHECK_EQ(sc::shm::create_base_dir(), SHARPCAM_OK);
    const std::wstring base = sc::shm::base_dir();

    // Someone pre-creates our <sid> folder as a junction to a place they control (users may add sub folders to the base
    // folder, and a junction needs no privilege). It must be refused, not followed.
    std::wstring sid;
    sc::shm::current_user_sid(sid);
    const std::wstring dir = base + L"\\" + sid;
    const std::wstring elsewhere = pd.root + L"\\elsewhere";
    CreateDirectoryW(elsewhere.c_str(), nullptr);
    const std::wstring command = L"cmd /c mklink /J \"" + dir + L"\" \"" + elsewhere + L"\" >nul";
    CHECK_EQ(_wsystem(command.c_str()), 0);
    CHECK((GetFileAttributesW(dir.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0);

    std::wstring out;
    CHECK(sc::shm::ensure_user_dir(out) != SHARPCAM_OK);

    RemoveDirectoryW(dir.c_str());  // removes the junction, not its target
    RemoveDirectoryW(elsewhere.c_str());
    RemoveDirectoryW(base.c_str());
    RemoveDirectoryW(pd.root.c_str());
}
