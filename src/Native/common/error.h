// Thread-local last-error store shared by every part of the library.
#pragma once

#include <string>

#include "sharpcam/sharpcam.h"

#if defined(__GNUC__) || defined(__clang__)
#  define SC_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#  define SC_PRINTF(a, b)
#endif

namespace sc {

// Stores a message in the calling thread's error slot.
void set_error(const char* fmt, ...) SC_PRINTF(1, 2);

// The calling thread's last message ("" when none).
std::string get_error();

// Forgets the calling thread's last message (every API entry point starts clean).
void clear_error();

// set_error + return the given code, so failures read `return fail(SHARPCAM_ERR_X, "...")`.
sharpcam_result fail(sharpcam_result result, const char* fmt, ...) SC_PRINTF(2, 3);

}  // namespace sc
