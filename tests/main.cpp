#include <cstdio>

#include "check.h"

int main() {
    int ran = 0;
    for (const auto& c : sctest::cases()) {
        const int before = sctest::failures();
        std::printf("[ RUN  ] %s\n", c.name);
        c.fn();
        std::printf("[ %s ] %s\n", sctest::failures() == before ? " OK " : "FAIL", c.name);
        ++ran;
    }
    std::printf("\n%d tests, %d failed checks\n", ran, sctest::failures());
    return sctest::failures() == 0 ? 0 : 1;
}
