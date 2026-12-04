// Pixel format converters. Everything the transport and the backends exchange is NV12; other formats are
// converted on the way in (producer side) or on the way out (DirectShow RGB32 / YUY2 output).
// Colour matrix: BT.601, limited range.
#pragma once

#include <cstddef>
#include <cstdint>

#include "sharpcam/sharpcam.h"

namespace sc::pix {

// Bytes of a packed NV12 image (stride == width).
inline size_t nv12_size(uint32_t w, uint32_t h) { return static_cast<size_t>(w) * h * 3 / 2; }

// Checks a pushed frame (even non-zero size, plane pointers, strides). Returns nullptr when valid, else a reason.
const char* validate_frame(const sharpcam_frame& f);

// Converts any accepted input into NV12 planes of the same width/height.
void to_nv12(const sharpcam_frame& f, uint8_t* y, uint32_t y_stride, uint8_t* uv, uint32_t uv_stride);

// NV12 -> YUY2 (chroma rows are duplicated).
void nv12_to_yuy2(const uint8_t* y, uint32_t y_stride, const uint8_t* uv, uint32_t uv_stride, uint32_t w, uint32_t h,
                  uint8_t* dst, uint32_t dst_stride);

// NV12 -> BGRA (alpha = 255). bottom_up writes the rows in reverse order (classic Windows DIB).
void nv12_to_bgra(const uint8_t* y, uint32_t y_stride, const uint8_t* uv, uint32_t uv_stride, uint32_t w, uint32_t h,
                  uint8_t* dst, uint32_t dst_stride, bool bottom_up);

// Fills an NV12 image with black.
void nv12_black(uint8_t* y, uint32_t y_stride, uint8_t* uv, uint32_t uv_stride, uint32_t w, uint32_t h);

struct Nv12View {
    const uint8_t* y;
    uint32_t y_stride;
    const uint8_t* uv;
    uint32_t uv_stride;
    uint32_t w;
    uint32_t h;
};

struct Nv12Target {
    uint8_t* y;
    uint32_t y_stride;
    uint8_t* uv;
    uint32_t uv_stride;
    uint32_t w;
    uint32_t h;
};

// Copies src into dst. Equal sizes are a plain copy; otherwise the image is scaled (nearest neighbour) to fit,
// keeping the aspect ratio, and the rest of dst is black.
void nv12_fit(const Nv12View& src, const Nv12Target& dst);

}  // namespace sc::pix
