#include <cstring>
#include <vector>

#include "check.h"
#include "pixel.h"

using namespace sc::pix;

namespace {

sharpcam_frame make_frame(sharpcam_pixfmt fmt, const uint8_t* data, uint32_t w, uint32_t h, uint32_t stride = 0) {
    sharpcam_frame f{};
    f.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_frame);
    f.format = fmt;
    f.width = w;
    f.height = h;
    f.data = data;
    f.stride = stride;
    return f;
}

struct Nv12 {
    uint32_t w, h;
    std::vector<uint8_t> y, uv;
    Nv12(uint32_t w_, uint32_t h_) : w(w_), h(h_), y(w_ * h_), uv(w_ * h_ / 2) {}
};

Nv12 convert(sharpcam_pixfmt fmt, const std::vector<uint8_t>& src, uint32_t w, uint32_t h) {
    Nv12 out(w, h);
    sharpcam_frame f = make_frame(fmt, src.data(), w, h);
    to_nv12(f, out.y.data(), w, out.uv.data(), w);
    return out;
}

std::vector<uint8_t> solid_bgra(uint32_t w, uint32_t h, uint8_t b, uint8_t g, uint8_t r) {
    std::vector<uint8_t> px(w * h * 4);
    for (size_t i = 0; i < px.size(); i += 4) {
        px[i] = b;
        px[i + 1] = g;
        px[i + 2] = r;
        px[i + 3] = 255;
    }
    return px;
}

}  // namespace

TEST(bgra_solid_colors_convert_to_bt601_limited_range) {
    struct Case {
        uint8_t b, g, r;
        int y, u, v;
    };
    const Case cases[] = {
        {255, 255, 255, 235, 128, 128},  // white
        {0, 0, 0, 16, 128, 128},         // black
        {0, 0, 255, 82, 90, 240},        // red
        {0, 255, 0, 145, 54, 34},        // green
        {255, 0, 0, 41, 240, 110},       // blue
    };
    for (const Case& c : cases) {
        Nv12 n = convert(SHARPCAM_PIXFMT_BGRA, solid_bgra(4, 4, c.b, c.g, c.r), 4, 4);
        for (uint8_t y : n.y) CHECK_NEAR(y, c.y, 1);
        for (size_t i = 0; i < n.uv.size(); i += 2) {
            CHECK_NEAR(n.uv[i], c.u, 1);
            CHECK_NEAR(n.uv[i + 1], c.v, 1);
        }
    }
}

TEST(rgba_and_bgra_give_the_same_nv12) {
    std::vector<uint8_t> bgra(8 * 4 * 4), rgba(8 * 4 * 4);
    for (size_t i = 0; i < bgra.size(); i += 4) {
        uint8_t r = static_cast<uint8_t>(i * 7), g = static_cast<uint8_t>(i * 3), b = static_cast<uint8_t>(i * 11);
        bgra[i] = b; bgra[i + 1] = g; bgra[i + 2] = r; bgra[i + 3] = 255;
        rgba[i] = r; rgba[i + 1] = g; rgba[i + 2] = b; rgba[i + 3] = 255;
    }
    Nv12 a = convert(SHARPCAM_PIXFMT_BGRA, bgra, 8, 4);
    Nv12 b = convert(SHARPCAM_PIXFMT_RGBA, rgba, 8, 4);
    CHECK(a.y == b.y);
    CHECK(a.uv == b.uv);
}

TEST(nv12_to_bgra_roundtrip_is_close) {
    const uint8_t b = 40, g = 160, r = 220;
    Nv12 n = convert(SHARPCAM_PIXFMT_BGRA, solid_bgra(4, 4, b, g, r), 4, 4);
    std::vector<uint8_t> back(4 * 4 * 4);
    nv12_to_bgra(n.y.data(), 4, n.uv.data(), 4, 4, 4, back.data(), 16, false);
    for (size_t i = 0; i < back.size(); i += 4) {
        CHECK_NEAR(back[i], b, 4);
        CHECK_NEAR(back[i + 1], g, 4);
        CHECK_NEAR(back[i + 2], r, 4);
        CHECK_EQ(back[i + 3], 255);
    }
}

TEST(nv12_to_bgra_bottom_up_flips_rows) {
    // top half white, bottom half black
    Nv12 n(4, 4);
    std::memset(n.y.data(), 235, 8);
    std::memset(n.y.data() + 8, 16, 8);
    std::memset(n.uv.data(), 128, n.uv.size());
    std::vector<uint8_t> top_down(64), bottom_up(64);
    nv12_to_bgra(n.y.data(), 4, n.uv.data(), 4, 4, 4, top_down.data(), 16, false);
    nv12_to_bgra(n.y.data(), 4, n.uv.data(), 4, 4, 4, bottom_up.data(), 16, true);
    CHECK_NEAR(top_down[0], 255, 2);
    CHECK_NEAR(top_down[3 * 16], 0, 2);
    CHECK_NEAR(bottom_up[0], 0, 2);
    CHECK_NEAR(bottom_up[3 * 16], 255, 2);
}

TEST(yuy2_roundtrip_keeps_every_plane) {
    Nv12 n(8, 4);
    for (size_t i = 0; i < n.y.size(); ++i) n.y[i] = static_cast<uint8_t>(16 + i * 5 % 200);
    for (size_t i = 0; i < n.uv.size(); ++i) n.uv[i] = static_cast<uint8_t>(40 + i * 9 % 180);
    std::vector<uint8_t> yuy2(8 * 4 * 2);
    nv12_to_yuy2(n.y.data(), 8, n.uv.data(), 8, 8, 4, yuy2.data(), 16);
    Nv12 back = convert(SHARPCAM_PIXFMT_YUY2, yuy2, 8, 4);
    CHECK(back.y == n.y);
    CHECK(back.uv == n.uv);
}

TEST(nv12_input_with_padding_and_separate_planes) {
    // 4x4 NV12 stored with stride 8 and the UV plane somewhere else.
    std::vector<uint8_t> y(8 * 4, 0xEE), uv(8 * 2, 0xEE);
    for (uint32_t r = 0; r < 4; ++r) std::memset(&y[r * 8], static_cast<int>(20 + r), 4);
    for (uint32_t r = 0; r < 2; ++r) std::memset(&uv[r * 8], static_cast<int>(100 + r), 4);
    sharpcam_frame f = make_frame(SHARPCAM_PIXFMT_NV12, y.data(), 4, 4, 8);
    f.data_uv = uv.data();
    f.stride_uv = 8;
    Nv12 out(4, 4);
    to_nv12(f, out.y.data(), 4, out.uv.data(), 4);
    for (uint32_t r = 0; r < 4; ++r) for (uint32_t x = 0; x < 4; ++x) CHECK_EQ(out.y[r * 4 + x], 20 + r);
    for (uint32_t r = 0; r < 2; ++r) for (uint32_t x = 0; x < 4; ++x) CHECK_EQ(out.uv[r * 4 + x], 100 + r);
}

TEST(validate_frame_rejects_bad_input) {
    std::vector<uint8_t> buf(64 * 4);
    CHECK(validate_frame(make_frame(SHARPCAM_PIXFMT_BGRA, buf.data(), 8, 8)) == nullptr);
    CHECK(validate_frame(make_frame(SHARPCAM_PIXFMT_BGRA, buf.data(), 7, 8)) != nullptr);   // odd width
    CHECK(validate_frame(make_frame(SHARPCAM_PIXFMT_BGRA, buf.data(), 8, 0)) != nullptr);   // no height
    CHECK(validate_frame(make_frame(SHARPCAM_PIXFMT_BGRA, nullptr, 8, 8)) != nullptr);      // no data
    CHECK(validate_frame(make_frame(SHARPCAM_PIXFMT_BGRA, buf.data(), 8, 8, 16)) != nullptr);  // stride < width * 4
    CHECK(validate_frame(make_frame(SHARPCAM_PIXFMT_YUY2, buf.data(), 8, 8, 8)) != nullptr);   // stride < width * 2
    CHECK(validate_frame(make_frame(static_cast<sharpcam_pixfmt>(99), buf.data(), 8, 8)) != nullptr);
}

TEST(fit_same_size_is_a_copy) {
    Nv12 a(4, 4), b(4, 4);
    for (size_t i = 0; i < a.y.size(); ++i) a.y[i] = static_cast<uint8_t>(i + 30);
    for (size_t i = 0; i < a.uv.size(); ++i) a.uv[i] = static_cast<uint8_t>(i + 60);
    nv12_fit({a.y.data(), 4, a.uv.data(), 4, 4, 4}, {b.y.data(), 4, b.uv.data(), 4, 4, 4});
    CHECK(a.y == b.y);
    CHECK(a.uv == b.uv);
}

TEST(fit_letterboxes_to_keep_the_aspect_ratio) {
    // 4x4 white into 8x4: a 4 wide picture centred, 2 black columns each side.
    Nv12 src(4, 4), dst(8, 4);
    std::memset(src.y.data(), 235, src.y.size());
    std::memset(src.uv.data(), 90, src.uv.size());
    nv12_fit({src.y.data(), 4, src.uv.data(), 4, 4, 4}, {dst.y.data(), 8, dst.uv.data(), 8, 8, 4});
    for (uint32_t r = 0; r < 4; ++r) {
        CHECK_EQ(dst.y[r * 8 + 0], 16);
        CHECK_EQ(dst.y[r * 8 + 1], 16);
        CHECK_EQ(dst.y[r * 8 + 2], 235);
        CHECK_EQ(dst.y[r * 8 + 5], 235);
        CHECK_EQ(dst.y[r * 8 + 6], 16);
        CHECK_EQ(dst.y[r * 8 + 7], 16);
    }
    CHECK_EQ(dst.uv[0], 128);  // black border has neutral chroma
    CHECK_EQ(dst.uv[2], 90);   // picture keeps its chroma
}

TEST(fit_scales_up_with_nearest_neighbour) {
    Nv12 src(2, 2), dst(4, 4);
    src.y = {10, 20, 30, 40};
    src.uv = {100, 150};
    nv12_fit({src.y.data(), 2, src.uv.data(), 2, 2, 2}, {dst.y.data(), 4, dst.uv.data(), 4, 4, 4});
    const uint8_t expect[16] = {10, 10, 20, 20, 10, 10, 20, 20, 30, 30, 40, 40, 30, 30, 40, 40};
    for (int i = 0; i < 16; ++i) CHECK_EQ(dst.y[i], expect[i]);
    for (uint32_t r = 0; r < 2; ++r) {
        CHECK_EQ(dst.uv[r * 4 + 0], 100);
        CHECK_EQ(dst.uv[r * 4 + 1], 150);
        CHECK_EQ(dst.uv[r * 4 + 2], 100);
        CHECK_EQ(dst.uv[r * 4 + 3], 150);
    }
}

TEST(black_is_limited_range_black) {
    Nv12 n(4, 4);
    nv12_black(n.y.data(), 4, n.uv.data(), 4, 4, 4);
    for (uint8_t v : n.y) CHECK_EQ(v, 16);
    for (uint8_t v : n.uv) CHECK_EQ(v, 128);
}
