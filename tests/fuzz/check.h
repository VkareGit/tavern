// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What every harness uses to state an invariant: a broken promise stops the
// run the way a crash does, so libFuzzer saves the input that broke it.

#include <cstdio>

#define FUZZ_CHECK(condition)                                                                                    \
    do {                                                                                                         \
        if (!(condition)) {                                                                                      \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                   \
            __builtin_trap();                                                                                    \
        }                                                                                                        \
    } while (false)
