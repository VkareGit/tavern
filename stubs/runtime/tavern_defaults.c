// SPDX-License-Identifier: GPL-3.0-or-later
/* The default answer for a native function the game imports and the stand-ins
 * do not export (a game update added it after this set was built).
 *
 * Tavern's installer (src/launch/standins.cpp) gives each such function one of
 * the numbered exports below through a per-function entry in Mono's config,
 *   <dllmap dll="MODULE" os="!windows"><dllentry dll="tavern-defaults"
 *       name="FUNCTION" target="tavern_default_N"/></dllmap>
 * (mono-config(5), https://www.mono-project.com/docs/advanced/pinvoke/dllmap/;
 * measured on the Mono of the game's Unity player with MONO_LOG_MASK=dll),
 * while every function the stand-ins do export keeps going to the stand-in.
 *
 * Every export answers the same way, which fits every return the installer
 * sends here: 0 in RAX (0, NULL, false, an enum's 0) and 0.0 in XMM0 (float
 * and double), as the System V AMD64 ABI 3.2.3 returns a struct of one
 * INTEGER and one SSE eightbyte; a void caller reads neither. Arguments are
 * not touched. A function that returns a struct by value is never sent here.
 *
 * The first call of each export writes one line to stderr (the game's
 * Player.log under -logFile), naming the function from the installer's record
 * <game>/.tavern-stand-ins.json, found three directories above this library
 * (Bin/Hearthstone_Data/Plugins). */

#include "stub_runtime.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>

#define TAVERN_DEFAULT_SLOTS 256

struct tavern_zero {
    int64_t integer;
    double floating;
};

static int tavern_called[TAVERN_DEFAULT_SLOTS];

/* Copies the JSON string value that follows `key` at or after `from` into
 * `out`; the record is written by QJsonDocument, which escapes only quotes,
 * backslashes and control characters, none of which a module or function
 * name of the game holds. */
static int tavern_value_after(const char *from, const char *key, char *out, size_t size)
{
    const char *at = strstr(from, key);
    if (!at)
        return 0;
    at += strlen(key);
    size_t length = 0;
    while (at[length] && at[length] != '"' && at[length] != '}')
        ++length;
    if (at[length] != '"' || length + 1 > size)
        return 0;
    memcpy(out, at, length);
    out[length] = '\0';
    return 1;
}

static void tavern_describe(int slot, char *out, size_t size)
{
    snprintf(out, size, "default answer %d", slot);
    Dl_info self;
    if (!dladdr((void *)&tavern_describe, &self) || !self.dli_fname)
        return;
    char path[4096];
    const char *slash = strrchr(self.dli_fname, '/');
    if (!slash || snprintf(path, sizeof path, "%.*s/../../../.tavern-stand-ins.json", (int)(slash - self.dli_fname),
                           self.dli_fname) >= (int)sizeof path)
        return;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    static char record[1 << 20];
    static int busy;
    if (__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) {
        close(fd);
        return;
    }
    ssize_t total = 0, got;
    while (total < (ssize_t)sizeof record - 1 && (got = read(fd, record + total, sizeof record - 1 - (size_t)total)) > 0)
        total += got;
    close(fd);
    record[total < 0 ? 0 : total] = '\0';
    char answer[64];
    snprintf(answer, sizeof answer, "\"answer\": \"tavern_default_%d\"", slot);
    const char *entry = strstr(record, answer);
    char function[256], module[512];
    if (entry && tavern_value_after(entry, "\"function\": \"", function, sizeof function)
        && tavern_value_after(entry, "\"module\": \"", module, sizeof module))
        snprintf(out, size, "%s of %s", function, module);
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
}

static struct tavern_zero tavern_default(int slot)
{
    if (!__atomic_exchange_n(&tavern_called[slot], 1, __ATOMIC_RELAXED)) {
        char what[800], line[1000];
        tavern_describe(slot, what, sizeof what);
        snprintf(line, sizeof line,
                 "[tavern-stub] WARNING tavern-defaults: first call of %s, which the stand-ins do not have; "
                 "returning 0", what);
        tavern_note(line);
    }
    struct tavern_zero zero = {0, 0.0};
    return zero;
}

#define TAVERN_SLOT(n) \
    TAVERN_EXPORT struct tavern_zero tavern_default_##n(void) { return tavern_default(n); }
/* tavern_default_0 to tavern_default_255, named in decimal. */
#define TAVERN_SLOTS_10(n) TAVERN_SLOT(n##0) TAVERN_SLOT(n##1) TAVERN_SLOT(n##2) TAVERN_SLOT(n##3) TAVERN_SLOT(n##4) \
                           TAVERN_SLOT(n##5) TAVERN_SLOT(n##6) TAVERN_SLOT(n##7) TAVERN_SLOT(n##8) TAVERN_SLOT(n##9)
TAVERN_SLOT(0) TAVERN_SLOT(1) TAVERN_SLOT(2) TAVERN_SLOT(3) TAVERN_SLOT(4)
TAVERN_SLOT(5) TAVERN_SLOT(6) TAVERN_SLOT(7) TAVERN_SLOT(8) TAVERN_SLOT(9)
TAVERN_SLOTS_10(1) TAVERN_SLOTS_10(2) TAVERN_SLOTS_10(3) TAVERN_SLOTS_10(4) TAVERN_SLOTS_10(5)
TAVERN_SLOTS_10(6) TAVERN_SLOTS_10(7) TAVERN_SLOTS_10(8) TAVERN_SLOTS_10(9) TAVERN_SLOTS_10(10)
TAVERN_SLOTS_10(11) TAVERN_SLOTS_10(12) TAVERN_SLOTS_10(13) TAVERN_SLOTS_10(14) TAVERN_SLOTS_10(15)
TAVERN_SLOTS_10(16) TAVERN_SLOTS_10(17) TAVERN_SLOTS_10(18) TAVERN_SLOTS_10(19) TAVERN_SLOTS_10(20)
TAVERN_SLOTS_10(21) TAVERN_SLOTS_10(22) TAVERN_SLOTS_10(23) TAVERN_SLOTS_10(24)
TAVERN_SLOT(250) TAVERN_SLOT(251) TAVERN_SLOT(252) TAVERN_SLOT(253) TAVERN_SLOT(254) TAVERN_SLOT(255)
