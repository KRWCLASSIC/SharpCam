// Minimal test harness: TEST(name) registers a function, CHECK(cond) records failures. No third party code.
#pragma once

#include <cstdio>
#include <vector>

namespace sctest {

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> c;
    return c;
}

inline int& failures() {
    static int n = 0;
    return n;
}

struct Register {
    Register(const char* name, void (*fn)()) { cases().push_back({name, fn}); }
};

}  // namespace sctest

#define TEST(name)                                         \
    static void test_##name();                             \
    static sctest::Register reg_##name(#name, &test_##name); \
    static void test_##name()

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::printf("    FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            ++sctest::failures();                                                      \
        }                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                                    \
    do {                                                                                                  \
        auto va = (a);                                                                                    \
        auto vb = (b);                                                                                    \
        if (!(va == vb)) {                                                                                \
            std::printf("    FAILED %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, (long long)va, (long long)vb); \
            ++sctest::failures();                                                                         \
        }                                                                                                 \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                                                         \
    do {                                                                                                              \
        long long va = (long long)(a), vb = (long long)(b);                                                           \
        if ((va > vb ? va - vb : vb - va) > (long long)(tol)) {                                                       \
            std::printf("    FAILED %s:%d: %s ~ %s (%lld vs %lld, tol %d)\n", __FILE__, __LINE__, #a, #b, va, vb, (int)(tol)); \
            ++sctest::failures();                                                                                     \
        }                                                                                                             \
    } while (0)
