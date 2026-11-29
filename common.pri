# SPDX-License-Identifier: GPL-3.0-or-later
# Settings every Tavern project shares. Warnings are errors in every build,
# so a warning can never pile up unnoticed between two runs of bin/check.

CONFIG += c++20 strict_c++ warn_on cmdline
# Qt's headers count as system headers; it must stand first in CONFIG, see
# mkspecs/features/tavern_system_headers.prf for why.
CONFIG = tavern_system_headers $$CONFIG
CONFIG -= debug_and_release debug_and_release_target app_bundle
QMAKE_CXXFLAGS += -Wall -Wextra -Wpedantic -Werror

# The standard library checks its own preconditions (an empty optional being
# dereferenced, an index past a container's end) and aborts instead of reading
# whatever memory is there. It costs little and turns silent corruption into a
# crash that the tests and the fuzzer can see.
DEFINES += _GLIBCXX_ASSERTIONS

# bin/check adds CONFIG+=tavern_sanitize for the second test run. Any report
# aborts the process (no recovery), so a sanitizer finding fails the test
# instead of scrolling past in the log.
tavern_sanitize {
    SANITIZE_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
    QMAKE_CXXFLAGS += $$SANITIZE_FLAGS
    QMAKE_LFLAGS += $$SANITIZE_FLAGS
}
