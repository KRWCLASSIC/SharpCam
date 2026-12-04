#include "error.h"

#include <cstdarg>
#include <cstdio>

namespace sc {

namespace {
thread_local std::string t_error;

std::string format_v(const char* fmt, va_list args) {
    va_list copy;
    va_copy(copy, args);
    int n = std::vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    if (n < 0) return std::string(fmt);
    std::string s(static_cast<size_t>(n), '\0');
    std::vsnprintf(s.data(), s.size() + 1, fmt, args);
    return s;
}
}  // namespace

void set_error(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    t_error = format_v(fmt, args);
    va_end(args);
}

std::string get_error() { return t_error; }

void clear_error() { t_error.clear(); }

sharpcam_result fail(sharpcam_result result, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    t_error = format_v(fmt, args);
    va_end(args);
    return result;
}

}  // namespace sc
