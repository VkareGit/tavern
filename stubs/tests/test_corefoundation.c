// SPDX-License-Identifier: GPL-3.0-or-later
/* Behaviour test of the generated CoreFoundation stand-in.
 *
 * Built by stubs/test together with the generated src/CoreFoundation.c (with
 * AddressSanitizer and UndefinedBehaviorSanitizer), run in an empty temporary
 * directory that serves as the game directory. Prints one line per check and
 * "N passed, M failed" at the end. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void *__CFStringMakeConstantString(const char *text);
int32_t CFPreferencesAppSynchronize(void *application);
void *CFPreferencesCopyAppValue(void *key, void *application);
intptr_t CFGetTypeID(void *object);
int32_t CFStringGetTypeID(void);
int32_t CFDataGetTypeID(void);
intptr_t CFDataGetLength(void *data);
const void *CFDataGetBytePtr(void *data);
void *CFRelease(void *object);
void *CFRetain(void *object);
/* Generated defaults (not in the behaviour table). */
int8_t CFNumberGetValue(intptr_t handle, intptr_t type, void *value);
intptr_t CFStringGetLength(intptr_t handle);

static int passed, failed;

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (ok)
        passed++;
    else
        failed++;
}

/* Runs `calls` with stderr going to a file and returns what was written. */
static char captured[8192];
static const char *capture(void (*calls)(void))
{
    char path[] = "/tmp/tavern-stub-stderr-XXXXXX";
    int fd = mkstemp(path);
    int saved = dup(STDERR_FILENO);
    dup2(fd, STDERR_FILENO);
    calls();
    dup2(saved, STDERR_FILENO);
    close(saved);
    ssize_t length = pread(fd, captured, sizeof captured - 1, 0);
    captured[length > 0 ? length : 0] = '\0';
    close(fd);
    unlink(path);
    return captured;
}

static int count(const char *haystack, const char *needle)
{
    int n = 0;
    for (const char *at = haystack; (at = strstr(at, needle)); at += strlen(needle))
        n++;
    return n;
}

static void write_file(const char *name, const void *bytes, size_t length)
{
    int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, bytes, length) != (ssize_t)length) {
        perror(name);
        exit(2);
    }
    close(fd);
}

static void *token_key, *app;
static void *value;
static int32_t out_value;
static int8_t number_result;

static void lookup_token(void) { value = CFPreferencesCopyAppValue(token_key, app); }
static void call_defaults_twice(void)
{
    out_value = 0x55555555;
    number_result = CFNumberGetValue(1, 2, &out_value);
    CFNumberGetValue(1, 2, &out_value);
    CFStringGetLength(1);
}

/* DRAFT-53: CFRetain and CFRelease of one object from several threads, each
 * on a reference it owns (retain, then release its own), while the main
 * thread keeps the first one. Every change of the count must land: after the
 * threads the object is alive with its one reference, and one release frees
 * it. Run under ThreadSanitizer too (stubs/test), which reports any access
 * to the count that is not under the same synchronisation. */
enum { RACE_THREADS = 8, RACE_ROUNDS = 20000 };
static void *race_value;
static int race_lost;

static void *race(void *unused)
{
    (void)unused;
    for (int i = 0; i < RACE_ROUNDS; i++) {
        if (CFRetain(race_value) != race_value)
            __atomic_add_fetch(&race_lost, 1, __ATOMIC_RELAXED);
        if (CFGetTypeID(race_value) != CFDataGetTypeID())
            __atomic_add_fetch(&race_lost, 1, __ATOMIC_RELAXED);
        CFRelease(race_value);
    }
    return NULL;
}

static void concurrent_retain_and_release(void)
{
    unsigned char token[32];
    memset(token, 'r', sizeof token);
    write_file("token", token, sizeof token);
    race_value = CFPreferencesCopyAppValue(token_key, app);
    unlink("token");
    check(race_value != NULL, "a token value to share between threads");
    pthread_t threads[RACE_THREADS];
    for (int i = 0; i < RACE_THREADS; i++)
        pthread_create(&threads[i], NULL, race, NULL);
    for (int i = 0; i < RACE_THREADS; i++)
        pthread_join(threads[i], NULL);
    check(race_lost == 0, "concurrent retain and release: the object stayed alive while referenced");
    check(CFGetTypeID(race_value) == CFDataGetTypeID(), "after the threads the first reference still holds it");
    CFRelease(race_value);
    check(CFGetTypeID(race_value) == 0, "its last release frees it");
}

int main(void)
{
    char directory[] = "/tmp/tavern-stub-test-XXXXXX";
    if (!mkdtemp(directory) || chdir(directory) != 0) {
        perror("temporary directory");
        return 2;
    }

    token_key = __CFStringMakeConstantString("Launch Options/WTCG/WEB_TOKEN");
    app = __CFStringMakeConstantString("net.battle");
    check(token_key && app && token_key != app, "__CFStringMakeConstantString gives distinct objects");
    check(__CFStringMakeConstantString("net.battle") == app, "the same text gives the same constant string");
    check(CFGetTypeID(app) == CFStringGetTypeID(), "a constant string has the string type ID");
    check(CFStringGetTypeID() != CFDataGetTypeID() && CFDataGetTypeID() != 0, "string and data type IDs differ");
    check(CFPreferencesAppSynchronize(app) == 1, "CFPreferencesAppSynchronize succeeds");

    const char *log = capture(lookup_token);
    check(value == NULL, "no token file: the token preference has no value");
    check(strstr(log, "\"Launch Options/WTCG/WEB_TOKEN\" of \"net.battle\": no token file") != NULL,
          "no token file: one stderr line names the key");

    unsigned char token[48];
    for (size_t i = 0; i < sizeof token; i++)
        token[i] = (unsigned char)(i * 37 + 11);
    write_file("token", token, sizeof token);
    log = capture(lookup_token);
    check(value != NULL && CFGetTypeID(value) == CFDataGetTypeID(), "token file: the value is CFData");
    check(CFDataGetLength(value) == (intptr_t)sizeof token, "CFDataGetLength is the file's length");
    check(CFDataGetBytePtr(value) && memcmp(CFDataGetBytePtr(value), token, sizeof token) == 0,
          "CFDataGetBytePtr gives the file's bytes");
    check(strstr(log, "token file, 48 bytes") != NULL, "the stderr line gives the length");
    check(strstr(log, "\x0b") == NULL, "the stderr line holds no token byte");

    check(CFRetain(value) == value, "CFRetain returns its argument");
    CFRelease(value);
    check(CFGetTypeID(value) == CFDataGetTypeID(), "after retain and one release the data is still alive");
    CFRelease(value); /* freed now; a further use would be found by AddressSanitizer */
    check(CFGetTypeID(value) == 0 && CFDataGetLength(value) == 0 && CFDataGetBytePtr(value) == NULL,
          "a released object is not dereferenced any more");

    int local = 0;
    check(CFGetTypeID(&local) == 0 && CFDataGetBytePtr(&local) == NULL, "a foreign pointer is ignored");
    CFRelease(&local);
    CFRelease(NULL);
    CFRelease(app);
    check(CFGetTypeID(app) == CFStringGetTypeID(), "constant strings survive CFRelease");

    void *other = __CFStringMakeConstantString("Launch Options/WTCG/REGION");
    check(CFPreferencesCopyAppValue(other, app) == NULL, "another key has no value even with a token file");
    check(CFPreferencesCopyAppValue(token_key, __CFStringMakeConstantString("com.other")) == NULL,
          "the token key of another application has no value");
    check(CFPreferencesCopyAppValue(&local, app) == NULL, "a key not made here has no value");

    concurrent_retain_and_release();

    write_file("token", "", 0);
    check(CFPreferencesCopyAppValue(token_key, app) == NULL, "an empty token file gives no value");
    unlink("token");

    log = capture(call_defaults_twice);
    check(number_result == 0, "a generated default returns 0");
    check(out_value == 0, "a generated default zeroes its [Out] int");
    check(count(log, "WARNING CoreFoundation: first call of CFNumberGetValue") == 1,
          "a generated default writes its warning once, on the first call");
    check(count(log, "first call of CFStringGetLength") == 1, "each default has its own first-call line");
    check(count(log, "\n") == 2, "two defaults called, two lines");

    rmdir(directory);
    printf("%d passed, %d failed\n", passed, failed);
    return failed != 0;
}
