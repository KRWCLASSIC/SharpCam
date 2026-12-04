// UUID text helpers. Device ids are used as file names and registry keys, so they are validated strictly.
#pragma once

#include <cstdint>
#include <string>

namespace sc {

namespace detail {
inline int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
}  // namespace detail

// Accepts "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx", optionally wrapped in {}. Nothing else (no path characters).
inline bool parse_uuid(const char* s, uint8_t out[16]) {
    if (!s) return false;
    std::string t(s);
    if (t.size() == 38 && t.front() == '{' && t.back() == '}') t = t.substr(1, 36);
    if (t.size() != 36) return false;
    int n = 0;
    for (size_t i = 0; i < 36;) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (t[i] != '-') return false;
            ++i;
            continue;
        }
        int hi = detail::hex_val(t[i]);
        int lo = detail::hex_val(t[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[n++] = static_cast<uint8_t>(hi * 16 + lo);
        i += 2;
    }
    return n == 16;
}

// Canonical lower case text, 36 characters.
inline std::string format_uuid(const uint8_t b[16]) {
    static const char* hex = "0123456789abcdef";
    std::string s;
    s.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s.push_back('-');
        s.push_back(hex[b[i] >> 4]);
        s.push_back(hex[b[i] & 15]);
    }
    return s;
}

// Validates and canonicalises. Returns false for anything that is not a UUID.
inline bool normalize_uuid(const char* s, std::string& out) {
    uint8_t b[16];
    if (!parse_uuid(s, b)) return false;
    out = format_uuid(b);
    return true;
}

}  // namespace sc
