// Windows shared memory transport: roundtrip, reader accounting, ownership and a seqlock stress test.
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "shm.h"

namespace {

constexpr const char* kUuid = "3f2504e0-4f89-11d3-9a0c-0305e82c3301";
const std::wstring kWUuid = L"3f2504e0-4f89-11d3-9a0c-0305e82c3301";

// A private scratch folder per test run; the producer deletes its own files when it closes.
struct TempDir {
    std::wstring path;
    TempDir() {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        path = std::wstring(tmp) + L"sharpcam-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        CreateDirectoryW(path.c_str(), nullptr);
    }
    ~TempDir() {
        // best effort; files were removed by the producers
        RemoveDirectoryW(path.c_str());
    }
};

sc::shm::Params small_params() {
    sc::shm::Params p;
    p.max_width = 256;
    p.max_height = 256;
    p.def_width = 64;
    p.def_height = 48;
    return p;
}

// Writes a w x h frame whose Y bytes are `y` and UV bytes are `uv`.
void push(sc::shm::Producer& prod, uint32_t w, uint32_t h, uint8_t y, uint8_t uv) {
    sc::shm::Producer::Slot s;
    CHECK(prod.begin(w, h, s));
    std::memset(s.y, y, static_cast<size_t>(w) * h);
    std::memset(s.uv, uv, static_cast<size_t>(w) * h / 2);
    prod.commit(s, 1234);
}

}  // namespace

TEST(shm_frame_roundtrip_and_resolution_change) {
    TempDir dir;
    sc::shm::Producer prod;
    CHECK_EQ(prod.create(dir.path, kUuid, small_params()), SHARPCAM_OK);

    sc::shm::Reader reader;
    CHECK_EQ(reader.open(dir.path, kWUuid), 0u);
    CHECK_EQ(reader.header()->def_width, 64u);

    std::vector<uint8_t> buf(256 * 256 * 3 / 2);
    sc::shm::FrameInfo info;
    uint64_t last = 0;
    CHECK(reader.poll(buf.data(), buf.size(), info, last) == sc::shm::Reader::Poll::NoFrame);

    push(prod, 64, 48, 0x11, 0x22);
    CHECK(reader.poll(buf.data(), buf.size(), info, last) == sc::shm::Reader::Poll::NewFrame);
    CHECK_EQ(info.width, 64u);
    CHECK_EQ(info.height, 48u);
    CHECK_EQ(info.timestamp_ns, 1234u);
    CHECK_EQ(buf[0], 0x11);
    CHECK_EQ(buf[64 * 48 - 1], 0x11);
    CHECK_EQ(buf[64 * 48], 0x22);
    CHECK(reader.poll(buf.data(), buf.size(), info, last) == sc::shm::Reader::Poll::Unchanged);  // latched: same frame again

    push(prod, 128, 96, 0x33, 0x44);  // hot resolution change
    CHECK(reader.poll(buf.data(), buf.size(), info, last) == sc::shm::Reader::Poll::NewFrame);
    CHECK_EQ(info.width, 128u);
    CHECK_EQ(info.height, 96u);
    CHECK_EQ(buf[128 * 96 - 1], 0x33);
    CHECK_EQ(buf[128 * 96], 0x44);
}

TEST(shm_rejects_frames_larger_than_the_capacity) {
    TempDir dir;
    sc::shm::Producer prod;
    CHECK_EQ(prod.create(dir.path, kUuid, small_params()), SHARPCAM_OK);
    sc::shm::Producer::Slot s;
    CHECK(!prod.begin(512, 512, s));
    CHECK(prod.begin(256, 256, s));  // exactly the maximum fits
    prod.commit(s, 0);
}

TEST(shm_counts_live_readers) {
    TempDir dir;
    sc::shm::Producer prod;
    CHECK_EQ(prod.create(dir.path, kUuid, small_params()), SHARPCAM_OK);
    CHECK_EQ(prod.count_readers(), 0u);

    auto a = std::make_unique<sc::shm::Reader>();
    auto b = std::make_unique<sc::shm::Reader>();
    CHECK_EQ(a->open(dir.path, kWUuid), 0u);
    CHECK(a->counted());
    CHECK_EQ(prod.count_readers(), 1u);
    CHECK_EQ(b->open(dir.path, kWUuid), 0u);
    CHECK_EQ(prod.count_readers(), 2u);
    a.reset();  // the kernel releases the byte lock with the handle, exactly like a crashed reader process
    CHECK_EQ(prod.count_readers(), 1u);
    b.reset();
    CHECK_EQ(prod.count_readers(), 0u);
    // probing must give every free slot back: a new reader still gets one
    sc::shm::Reader c;
    CHECK_EQ(c.open(dir.path, kWUuid), 0u);
    CHECK(c.counted());
}

TEST(shm_second_producer_for_the_same_id_is_busy) {
    TempDir dir;
    sc::shm::Producer first;
    CHECK_EQ(first.create(dir.path, kUuid, small_params()), SHARPCAM_OK);
    push(first, 64, 48, 0x55, 0x66);

    {
        sc::shm::Producer second;
        CHECK_EQ(second.create(dir.path, kUuid, small_params()), SHARPCAM_ERR_BUSY);
    }
    // the loser must not have deleted or damaged the winner's files
    sc::shm::Reader reader;
    CHECK_EQ(reader.open(dir.path, kWUuid), 0u);
    std::vector<uint8_t> buf(256 * 256 * 3 / 2);
    sc::shm::FrameInfo info;
    uint64_t last = 0;
    CHECK(reader.poll(buf.data(), buf.size(), info, last) == sc::shm::Reader::Poll::NewFrame);
    CHECK_EQ(buf[0], 0x55);
}

TEST(shm_reader_sees_producer_close) {
    TempDir dir;
    sc::shm::Reader reader;
    {
        sc::shm::Producer prod;
        CHECK_EQ(prod.create(dir.path, kUuid, small_params()), SHARPCAM_OK);
        CHECK_EQ(reader.open(dir.path, kWUuid), 0u);
        CHECK(!reader.producer_closed());
    }
    CHECK(reader.producer_closed());  // the consumers use this to reconnect to a restarted producer
}

TEST(shm_reader_open_fails_while_no_producer_exists) {
    TempDir dir;
    sc::shm::Reader reader;
    CHECK(reader.open(dir.path, kWUuid) != 0u);
    CHECK(reader.open(dir.path, L"..\\..\\evil") != 0u);  // never builds a path from an unvalidated name
}

TEST(shm_seqlock_never_returns_a_torn_frame) {
    TempDir dir;
    sc::shm::Producer prod;
    CHECK_EQ(prod.create(dir.path, kUuid, small_params()), SHARPCAM_OK);

    std::atomic<bool> stop{false};
    std::atomic<uint32_t> written{0};
    std::thread writer([&] {
        const uint32_t sizes[3][2] = {{64, 64}, {96, 48}, {32, 32}};  // the size changes every frame
        uint32_t n = 0;
        while (!stop.load()) {
            const auto& sz = sizes[n % 3];
            const uint8_t y = static_cast<uint8_t>(n);
            push(prod, sz[0], sz[1], y, static_cast<uint8_t>(~y));
            written.store(++n);
        }
    });

    sc::shm::Reader reader;
    CHECK_EQ(reader.open(dir.path, kWUuid), 0u);
    std::vector<uint8_t> buf(256 * 256 * 3 / 2);
    uint64_t last = 0;
    uint32_t seen = 0, torn = 0;
    const ULONGLONG until = GetTickCount64() + 1500;
    while (GetTickCount64() < until) {
        sc::shm::FrameInfo info;
        if (reader.poll(buf.data(), buf.size(), info, last) != sc::shm::Reader::Poll::NewFrame) continue;
        ++seen;
        const size_t ysize = static_cast<size_t>(info.width) * info.height;
        const uint8_t y = buf[0];
        const uint8_t uv = buf[ysize];
        bool ok = uv == static_cast<uint8_t>(~y);
        for (size_t i = 0; ok && i < ysize; ++i) ok = buf[i] == y;
        for (size_t i = 0; ok && i < ysize / 2; ++i) ok = buf[ysize + i] == uv;
        if (!ok) ++torn;
    }
    stop = true;
    writer.join();
    std::printf("    seqlock: %u frames written, %u read, %u torn\n", written.load(), seen, torn);
    CHECK(seen > 10);
    CHECK_EQ(torn, 0u);
}

TEST(shm_text_validation_blocks_path_tricks) {
    CHECK(sc::shm::valid_sid_text(L"S-1-5-21-1004336348-1177238915-682003330-1001"));
    CHECK(sc::shm::valid_sid_text(L"S-1-5-18"));
    CHECK(!sc::shm::valid_sid_text(L""));
    CHECK(!sc::shm::valid_sid_text(L"S-1-5-21\\..\\x"));
    CHECK(!sc::shm::valid_sid_text(L"S-1-5-21/x"));
    CHECK(!sc::shm::valid_sid_text(L"..\\S-1-5-18"));
    CHECK(!sc::shm::valid_sid_text(L"S-1-5-18-"));
    CHECK(!sc::shm::valid_sid_text(L"S-1-5--18"));
    CHECK(!sc::shm::valid_sid_text(std::wstring(300, L'1')));
    CHECK(sc::shm::valid_uuid_text(L"3f2504e0-4f89-11d3-9a0c-0305e82c3301"));
    CHECK(!sc::shm::valid_uuid_text(L"3f2504e0-4f89-11d3-9a0c-0305e82c33.."));
    CHECK(!sc::shm::valid_uuid_text(L"..\\..\\3f2504e0-4f89-11d3-9a0c-0305e82c"));
    CHECK(!sc::shm::valid_uuid_text(L"3f2504e0-4f89-11d3-9a0c-0305e82c3301\\x"));
}
