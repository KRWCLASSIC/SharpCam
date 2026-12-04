// Exercises the exported C ABI of the built library (struct layout, argument validation, error reporting).
#include <cstddef>
#include <cstring>
#include <string>

#include "check.h"
#include "sharpcam/sharpcam.h"

// ---- struct layout: this is the ABI other languages bind to ----------------------------------------------------------
namespace {
constexpr size_t kPtr = sizeof(void*);
constexpr size_t align_to(size_t v, size_t a) { return (v + a - 1) / a * a; }
}  // namespace

static_assert(offsetof(sharpcam_device_desc, struct_size) == 0, "struct_size must be the first field");
static_assert(offsetof(sharpcam_info, struct_size) == 0, "struct_size must be the first field");
static_assert(offsetof(sharpcam_config, struct_size) == 0, "struct_size must be the first field");
static_assert(offsetof(sharpcam_frame, struct_size) == 0, "struct_size must be the first field");
static_assert(offsetof(sharpcam_install_options, struct_size) == 0, "struct_size must be the first field");
static_assert(offsetof(sharpcam_device_desc, id) == align_to(4, kPtr), "layout of sharpcam_device_desc changed");
static_assert(sizeof(sharpcam_device_desc) == align_to(4, kPtr) + 3 * kPtr, "size of sharpcam_device_desc changed");
static_assert(offsetof(sharpcam_info, library_version) == 20, "layout of sharpcam_info changed");
static_assert(sizeof(sharpcam_info) == 20 + 32 + 32, "size of sharpcam_info changed");
static_assert(offsetof(sharpcam_frame, data) == align_to(16, kPtr), "layout of sharpcam_frame changed");
static_assert(sizeof(int) == 4 && sizeof(SHARPCAM_BACKEND_AUTO) == 4, "enums are 32 bit");
// The same table is checked by the managed side at load time (SharpCamRuntime.EnsureLoaded).
static_assert(sizeof(sharpcam_device_desc) == (kPtr == 8 ? 32 : 16), "size of sharpcam_device_desc");
static_assert(sizeof(sharpcam_info) == 84, "size of sharpcam_info");
static_assert(sizeof(sharpcam_config) == (kPtr == 8 ? 72 : 48), "size of sharpcam_config");
static_assert(sizeof(sharpcam_frame) == (kPtr == 8 ? 56 : 40), "size of sharpcam_frame");
static_assert(sizeof(sharpcam_install_options) == (kPtr == 8 ? 24 : 12), "size of sharpcam_install_options");

namespace {
sharpcam_device_desc device(const char* id, const char* name) {
    sharpcam_device_desc d{};
    d.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_device_desc);
    d.id = id;
    d.friendly_name = name;
    return d;
}
constexpr const char* kId = "3f2504e0-4f89-11d3-9a0c-0305e82c3301";

std::string last_error(sharpcam_handle h = nullptr) {
    char buf[512];
    size_t n = sharpcam_last_error(h, buf, sizeof(buf));
    return std::string(buf, n < sizeof(buf) ? n : sizeof(buf) - 1);
}
}  // namespace

TEST(abi_version_matches_the_header) { CHECK_EQ(sharpcam_abi_version(), SHARPCAM_ABI_VERSION); }

TEST(result_names_are_stable) {
    CHECK(std::strcmp(sharpcam_result_name(SHARPCAM_OK), "SHARPCAM_OK") == 0);
    CHECK(std::strcmp(sharpcam_result_name(SHARPCAM_ERR_NOT_INSTALLED), "SHARPCAM_ERR_NOT_INSTALLED") == 0);
    CHECK(std::strcmp(sharpcam_result_name(static_cast<sharpcam_result>(1234)), "SHARPCAM_ERR_UNKNOWN") == 0);
}

TEST(probe_validates_its_arguments) {
    sharpcam_info info{};
    info.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_info);

    CHECK_EQ(sharpcam_probe(nullptr, SHARPCAM_BACKEND_AUTO, &info), SHARPCAM_ERR_INVALID_ARG);
    CHECK(!last_error().empty());

    sharpcam_device_desc d = device(kId, "Test");
    CHECK_EQ(sharpcam_probe(&d, SHARPCAM_BACKEND_AUTO, nullptr), SHARPCAM_ERR_INVALID_ARG);

    sharpcam_device_desc small = d;
    small.struct_size = 4;
    CHECK_EQ(sharpcam_probe(&small, SHARPCAM_BACKEND_AUTO, &info), SHARPCAM_ERR_ABI_MISMATCH);

    sharpcam_info small_info{};
    small_info.struct_size = 8;
    CHECK_EQ(sharpcam_probe(&d, SHARPCAM_BACKEND_AUTO, &small_info), SHARPCAM_ERR_ABI_MISMATCH);

    sharpcam_device_desc bad_id = device("../../evil", "Test");
    CHECK_EQ(sharpcam_probe(&bad_id, SHARPCAM_BACKEND_AUTO, &info), SHARPCAM_ERR_INVALID_ARG);

    sharpcam_device_desc no_name = device(kId, "");
    CHECK_EQ(sharpcam_probe(&no_name, SHARPCAM_BACKEND_AUTO, &info), SHARPCAM_ERR_INVALID_ARG);

    CHECK_EQ(sharpcam_probe(&d, static_cast<sharpcam_backend>(77), &info), SHARPCAM_ERR_INVALID_ARG);
}

TEST(probe_fills_info_even_when_not_ready) {
    sharpcam_info info{};
    info.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_info);
    sharpcam_device_desc d = device(kId, "Test");
    sharpcam_result r = sharpcam_probe(&d, SHARPCAM_BACKEND_AUTO, &info);
    CHECK(r == SHARPCAM_OK || r == SHARPCAM_ERR_NOT_INSTALLED || r == SHARPCAM_ERR_UPDATE_REQUIRED || r == SHARPCAM_ERR_NO_BACKEND);
    CHECK_EQ(info.struct_size, SHARPCAM_STRUCT_SIZE(sharpcam_info));
    CHECK(info.backend != SHARPCAM_BACKEND_AUTO);
    CHECK(std::strcmp(info.library_version, SHARPCAM_VERSION_STRING) == 0);
    if (r != SHARPCAM_OK) CHECK(!last_error().empty());
}

TEST(backend_of_the_other_os_is_unsupported) {
    sharpcam_info info{};
    info.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_info);
    sharpcam_device_desc d = device(kId, "Test");
#ifdef _WIN32
    CHECK_EQ(sharpcam_probe(&d, SHARPCAM_BACKEND_LINUX_PIPEWIRE, &info), SHARPCAM_ERR_UNSUPPORTED_OS);
#else
    CHECK_EQ(sharpcam_probe(&d, SHARPCAM_BACKEND_WIN_MF, &info), SHARPCAM_ERR_UNSUPPORTED_OS);
    CHECK_EQ(sharpcam_probe(&d, SHARPCAM_BACKEND_WIN_DSHOW, &info), SHARPCAM_ERR_UNSUPPORTED_OS);
#endif
}

TEST(create_validates_its_arguments) {
    sharpcam_handle h = reinterpret_cast<sharpcam_handle>(1);
    CHECK_EQ(sharpcam_create(nullptr, &h), SHARPCAM_ERR_INVALID_ARG);
    CHECK(h == nullptr);  // *out is cleared on every path

    sharpcam_config cfg{};
    cfg.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_config);
    cfg.device = device(kId, "Test");
    CHECK_EQ(sharpcam_create(&cfg, nullptr), SHARPCAM_ERR_INVALID_ARG);

    sharpcam_config small = cfg;
    small.struct_size = 8;
    CHECK_EQ(sharpcam_create(&small, &h), SHARPCAM_ERR_ABI_MISMATCH);

    sharpcam_config odd = cfg;
    odd.width = 641;
    CHECK_EQ(sharpcam_create(&odd, &h), SHARPCAM_ERR_INVALID_ARG);

    sharpcam_config too_big = cfg;
    too_big.width = 4000;
    too_big.max_width = 1920;
    CHECK_EQ(sharpcam_create(&too_big, &h), SHARPCAM_ERR_INVALID_ARG);
}

TEST(handle_functions_reject_a_null_handle) {
    sharpcam_frame f{};
    f.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_frame);
    CHECK_EQ(sharpcam_start(nullptr), SHARPCAM_ERR_INVALID_ARG);
    CHECK_EQ(sharpcam_stop(nullptr), SHARPCAM_ERR_INVALID_ARG);
    CHECK_EQ(sharpcam_rename(nullptr, "x"), SHARPCAM_ERR_INVALID_ARG);
    CHECK_EQ(sharpcam_push_frame(nullptr, &f), SHARPCAM_ERR_INVALID_ARG);
    CHECK_EQ(sharpcam_client_count(nullptr), 0u);
    sharpcam_destroy(nullptr);  // must not crash
}

TEST(install_ex_validates_struct_size) {
    sharpcam_device_desc d = device(kId, "Test");
    sharpcam_install_options small{};
    small.struct_size = 4;
    CHECK_EQ(sharpcam_install_ex(&d, SHARPCAM_BACKEND_AUTO, &small), SHARPCAM_ERR_ABI_MISMATCH);
    CHECK_EQ(sharpcam_install_ex(nullptr, SHARPCAM_BACKEND_AUTO, nullptr), SHARPCAM_ERR_INVALID_ARG);
}

TEST(last_error_truncates_into_the_callers_buffer) {
    sharpcam_probe(nullptr, SHARPCAM_BACKEND_AUTO, nullptr);
    const std::string full = last_error();
    CHECK(full.size() > 4);
    char tiny[4];
    std::memset(tiny, 'x', sizeof(tiny));
    size_t n = sharpcam_last_error(nullptr, tiny, sizeof(tiny));
    CHECK_EQ(n, full.size());  // full length is reported
    CHECK_EQ(tiny[3], '\0');   // always NUL terminated
    CHECK(std::strncmp(tiny, full.c_str(), 3) == 0);
    CHECK_EQ(sharpcam_last_error(nullptr, nullptr, 0), full.size());  // size query
}
