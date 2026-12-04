#include "pixel.h"

#include <algorithm>
#include <cstring>

namespace sc::pix {

namespace {

inline uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

inline uint8_t rgb_to_y(int r, int g, int b) { return static_cast<uint8_t>(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16); }
inline uint8_t rgb_to_u(int r, int g, int b) { return clamp8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128); }
inline uint8_t rgb_to_v(int r, int g, int b) { return clamp8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128); }

// 32 bit RGB -> NV12. RI/GI/BI are the byte offsets of the channels inside a pixel.
template <int RI, int GI, int BI>
void rgb32_to_nv12(const uint8_t* src, uint32_t src_stride, uint32_t w, uint32_t h, uint8_t* y, uint32_t y_stride,
                   uint8_t* uv, uint32_t uv_stride) {
    for (uint32_t row = 0; row < h; row += 2) {
        const uint8_t* s0 = src + static_cast<size_t>(row) * src_stride;
        const uint8_t* s1 = s0 + src_stride;
        uint8_t* y0 = y + static_cast<size_t>(row) * y_stride;
        uint8_t* y1 = y0 + y_stride;
        uint8_t* c = uv + static_cast<size_t>(row / 2) * uv_stride;
        for (uint32_t x = 0; x < w; x += 2) {
            const uint8_t* p00 = s0 + x * 4;
            const uint8_t* p01 = p00 + 4;
            const uint8_t* p10 = s1 + x * 4;
            const uint8_t* p11 = p10 + 4;
            y0[x] = rgb_to_y(p00[RI], p00[GI], p00[BI]);
            y0[x + 1] = rgb_to_y(p01[RI], p01[GI], p01[BI]);
            y1[x] = rgb_to_y(p10[RI], p10[GI], p10[BI]);
            y1[x + 1] = rgb_to_y(p11[RI], p11[GI], p11[BI]);
            int r = (p00[RI] + p01[RI] + p10[RI] + p11[RI] + 2) >> 2;
            int g = (p00[GI] + p01[GI] + p10[GI] + p11[GI] + 2) >> 2;
            int b = (p00[BI] + p01[BI] + p10[BI] + p11[BI] + 2) >> 2;
            c[x] = rgb_to_u(r, g, b);
            c[x + 1] = rgb_to_v(r, g, b);
        }
    }
}

void yuy2_to_nv12(const uint8_t* src, uint32_t src_stride, uint32_t w, uint32_t h, uint8_t* y, uint32_t y_stride,
                  uint8_t* uv, uint32_t uv_stride) {
    for (uint32_t row = 0; row < h; row += 2) {
        const uint8_t* s0 = src + static_cast<size_t>(row) * src_stride;
        const uint8_t* s1 = s0 + src_stride;
        uint8_t* y0 = y + static_cast<size_t>(row) * y_stride;
        uint8_t* y1 = y0 + y_stride;
        uint8_t* c = uv + static_cast<size_t>(row / 2) * uv_stride;
        for (uint32_t x = 0; x < w; x += 2) {
            const uint8_t* a = s0 + x * 2;  // Y0 U Y1 V
            const uint8_t* b = s1 + x * 2;
            y0[x] = a[0];
            y0[x + 1] = a[2];
            y1[x] = b[0];
            y1[x + 1] = b[2];
            c[x] = static_cast<uint8_t>((a[1] + b[1] + 1) >> 1);
            c[x + 1] = static_cast<uint8_t>((a[3] + b[3] + 1) >> 1);
        }
    }
}

void copy_nv12(const uint8_t* sy, uint32_t sys, const uint8_t* suv, uint32_t suvs, uint32_t w, uint32_t h, uint8_t* y,
               uint32_t y_stride, uint8_t* uv, uint32_t uv_stride) {
    for (uint32_t r = 0; r < h; ++r) std::memcpy(y + static_cast<size_t>(r) * y_stride, sy + static_cast<size_t>(r) * sys, w);
    for (uint32_t r = 0; r < h / 2; ++r) std::memcpy(uv + static_cast<size_t>(r) * uv_stride, suv + static_cast<size_t>(r) * suvs, w);
}

}  // namespace

const char* validate_frame(const sharpcam_frame& f) {
    if (f.width == 0 || f.height == 0) return "frame width/height must not be 0";
    if ((f.width & 1) || (f.height & 1)) return "frame width and height must be even";
    if (!f.data) return "frame data is NULL";
    switch (f.format) {
        case SHARPCAM_PIXFMT_NV12:
            if (f.stride && f.stride < f.width) return "NV12 stride is smaller than the width";
            if (f.data_uv && f.stride_uv && f.stride_uv < f.width) return "NV12 UV stride is smaller than the width";
            return nullptr;
        case SHARPCAM_PIXFMT_YUY2:
            if (f.stride && f.stride < f.width * 2) return "YUY2 stride is smaller than width * 2";
            return nullptr;
        case SHARPCAM_PIXFMT_BGRA:
        case SHARPCAM_PIXFMT_RGBA:
            if (f.stride && f.stride < f.width * 4) return "32 bit stride is smaller than width * 4";
            return nullptr;
    }
    return "unknown pixel format";
}

void to_nv12(const sharpcam_frame& f, uint8_t* y, uint32_t y_stride, uint8_t* uv, uint32_t uv_stride) {
    const uint32_t w = f.width, h = f.height;
    switch (f.format) {
        case SHARPCAM_PIXFMT_NV12: {
            uint32_t s = f.stride ? f.stride : w;
            const uint8_t* suv = f.data_uv ? f.data_uv : f.data + static_cast<size_t>(s) * h;
            uint32_t suvs = f.data_uv ? (f.stride_uv ? f.stride_uv : s) : s;
            copy_nv12(f.data, s, suv, suvs, w, h, y, y_stride, uv, uv_stride);
            break;
        }
        case SHARPCAM_PIXFMT_YUY2:
            yuy2_to_nv12(f.data, f.stride ? f.stride : w * 2, w, h, y, y_stride, uv, uv_stride);
            break;
        case SHARPCAM_PIXFMT_BGRA:
            rgb32_to_nv12<2, 1, 0>(f.data, f.stride ? f.stride : w * 4, w, h, y, y_stride, uv, uv_stride);
            break;
        case SHARPCAM_PIXFMT_RGBA:
            rgb32_to_nv12<0, 1, 2>(f.data, f.stride ? f.stride : w * 4, w, h, y, y_stride, uv, uv_stride);
            break;
    }
}

void nv12_to_yuy2(const uint8_t* y, uint32_t y_stride, const uint8_t* uv, uint32_t uv_stride, uint32_t w, uint32_t h,
                  uint8_t* dst, uint32_t dst_stride) {
    for (uint32_t row = 0; row < h; ++row) {
        const uint8_t* sy = y + static_cast<size_t>(row) * y_stride;
        const uint8_t* sc = uv + static_cast<size_t>(row / 2) * uv_stride;
        uint8_t* d = dst + static_cast<size_t>(row) * dst_stride;
        for (uint32_t x = 0; x < w; x += 2) {
            d[x * 2 + 0] = sy[x];
            d[x * 2 + 1] = sc[x];
            d[x * 2 + 2] = sy[x + 1];
            d[x * 2 + 3] = sc[x + 1];
        }
    }
}

void nv12_to_bgra(const uint8_t* y, uint32_t y_stride, const uint8_t* uv, uint32_t uv_stride, uint32_t w, uint32_t h,
                  uint8_t* dst, uint32_t dst_stride, bool bottom_up) {
    for (uint32_t row = 0; row < h; ++row) {
        const uint8_t* sy = y + static_cast<size_t>(row) * y_stride;
        const uint8_t* sc = uv + static_cast<size_t>(row / 2) * uv_stride;
        uint8_t* d = dst + static_cast<size_t>(bottom_up ? (h - 1 - row) : row) * dst_stride;
        for (uint32_t x = 0; x < w; ++x) {
            int c = (static_cast<int>(sy[x]) - 16) * 298;
            int u = static_cast<int>(sc[x & ~1u]) - 128;
            int v = static_cast<int>(sc[(x & ~1u) + 1]) - 128;
            d[x * 4 + 0] = clamp8((c + 516 * u + 128) >> 8);
            d[x * 4 + 1] = clamp8((c - 100 * u - 208 * v + 128) >> 8);
            d[x * 4 + 2] = clamp8((c + 409 * v + 128) >> 8);
            d[x * 4 + 3] = 255;
        }
    }
}

void nv12_black(uint8_t* y, uint32_t y_stride, uint8_t* uv, uint32_t uv_stride, uint32_t w, uint32_t h) {
    for (uint32_t r = 0; r < h; ++r) std::memset(y + static_cast<size_t>(r) * y_stride, 16, w);
    for (uint32_t r = 0; r < h / 2; ++r) std::memset(uv + static_cast<size_t>(r) * uv_stride, 128, w);
}

void nv12_fit(const Nv12View& src, const Nv12Target& dst) {
    if (src.w == dst.w && src.h == dst.h) {
        copy_nv12(src.y, src.y_stride, src.uv, src.uv_stride, dst.w, dst.h, dst.y, dst.y_stride, dst.uv, dst.uv_stride);
        return;
    }

    // Largest even-sized rectangle with the source aspect ratio that fits into dst.
    uint64_t out_w = dst.w, out_h = dst.h;
    if (static_cast<uint64_t>(src.w) * dst.h > static_cast<uint64_t>(src.h) * dst.w) {
        out_h = static_cast<uint64_t>(src.h) * dst.w / src.w;
    } else {
        out_w = static_cast<uint64_t>(src.w) * dst.h / src.h;
    }
    out_w &= ~1ull;
    out_h &= ~1ull;
    nv12_black(dst.y, dst.y_stride, dst.uv, dst.uv_stride, dst.w, dst.h);
    if (out_w == 0 || out_h == 0) return;

    const uint32_t x0 = static_cast<uint32_t>((dst.w - out_w) / 2) & ~1u;
    const uint32_t y0 = static_cast<uint32_t>((dst.h - out_h) / 2) & ~1u;
    const uint64_t xstep = (static_cast<uint64_t>(src.w) << 16) / out_w;
    const uint64_t ystep = (static_cast<uint64_t>(src.h) << 16) / out_h;

    for (uint32_t r = 0; r < out_h; ++r) {
        uint32_t sr = static_cast<uint32_t>((r * ystep) >> 16);
        const uint8_t* sy = src.y + static_cast<size_t>(sr) * src.y_stride;
        uint8_t* dy = dst.y + static_cast<size_t>(y0 + r) * dst.y_stride + x0;
        for (uint32_t x = 0; x < out_w; ++x) dy[x] = sy[(x * xstep) >> 16];
    }
    for (uint32_t r = 0; r < out_h / 2; ++r) {
        uint32_t sr = static_cast<uint32_t>((r * 2 * ystep) >> 16) / 2;
        const uint8_t* sc = src.uv + static_cast<size_t>(sr) * src.uv_stride;
        uint8_t* dc = dst.uv + static_cast<size_t>(y0 / 2 + r) * dst.uv_stride + x0;
        for (uint32_t x = 0; x < out_w; x += 2) {
            uint32_t sx = static_cast<uint32_t>((x * xstep) >> 16) & ~1u;
            dc[x] = sc[sx];
            dc[x + 1] = sc[sx + 1];
        }
    }
}

}  // namespace sc::pix
