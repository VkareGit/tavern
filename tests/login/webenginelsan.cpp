// SPDX-License-Identifier: GPL-3.0-or-later
// LeakSanitizer and Qt WebEngine, for every test binary that shows a page
// (tst_login, tst_app, tst_realbackend). bin/check runs the tests under
// AddressSanitizer with leak detection on, and Chromium inside Qt WebEngine,
// with the system libraries it loads, keeps allocations for the life of the
// process that LeakSanitizer reports as leaks when the process ends. They
// are not ours, so a leak whose stack passes through one of these libraries
// is not reported; a leak of our own code elsewhere still fails the test.
// Without AddressSanitizer the file is empty.

#if defined(__SANITIZE_ADDRESS__)
extern "C" __attribute__((used, visibility("default"))) const char *__lsan_default_suppressions()
{
    return "leak:libQt6WebEngineCore.so\n"
           "leak:libQt6WebEngineQuick.so\n"
           "leak:libfontconfig.so\n"
           "leak:libnss3.so\n"
           "leak:libnssutil3.so\n"
           "leak:libsoftokn3.so\n";
}
#endif
