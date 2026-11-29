// SPDX-License-Identifier: GPL-3.0-or-later
/* Helpers shared by every generated stand-in library (stubs/stubgen.py).
 *
 * Each library is built with -fvisibility=hidden, so only functions marked
 * TAVERN_EXPORT are visible to the game; everything here stays private. */
#ifndef TAVERN_STUB_RUNTIME_H
#define TAVERN_STUB_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#define TAVERN_EXPORT __attribute__((visibility("default")))
#define TAVERN_UNUSED __attribute__((unused))

/* Writes one line to stderr with a single write(2): no stdio state, no lock,
 * safe from any thread the game calls in on. */
static inline void tavern_note(const char *line)
{
    size_t length = strlen(line);
    char buffer[512];
    if (length > sizeof buffer - 1)
        length = sizeof buffer - 1;
    memcpy(buffer, line, length);
    buffer[length] = '\n';
    ssize_t ignored = write(STDERR_FILENO, buffer, length + 1);
    (void)ignored;
}

/* Writes `line` the first time the enclosing function runs in this process. */
#define TAVERN_FIRST_CALL(line)                                         \
    do {                                                                \
        static int tavern_called_;                                      \
        if (!__atomic_exchange_n(&tavern_called_, 1, __ATOMIC_RELAXED)) \
            tavern_note(line);                                          \
    } while (0)

#endif
