// SPDX-License-Identifier: GPL-3.0-or-later
/* Field storage for the SWIG accessors of a generated stand-in
 * (stubs/stubgen.py, "Field accessors").
 *
 * SWIG's C# module wraps every member of a C struct in a pair of exported
 * functions, <module>_<struct>_<member>_set___(object, value) and
 * ..._get___(object), and every struct in new_<struct>___() and
 * delete_<struct>___(object) (SWIG 4 documentation, "SWIG and C#",
 * https://www.swig.org/Doc4.0/CSharp.html; the names in the game's import
 * listing follow it). Here each (object, member) keeps the last value set, so
 * a getter returns what its setter wrote on the same object.
 *
 *   * A NULL object is ignored by a setter and gives 0 or NULL to a getter
 *     (the SWIG setter tests its object for NULL before writing).
 *   * Integers, pointers and floating-point values are kept as their bits.
 *   * A string is copied when set: Mono's copy of a string argument lives
 *     only for the call. A getter must not return that copy: Mono frees the
 *     char * a P/Invoke returns as a string, with g_free on Unix (Mono
 *     documentation, "Interop with Native Libraries", "Strings as Return
 *     Values" and "Memory Management",
 *     https://www.mono-project.com/docs/advanced/pinvoke/), and Unity's Mono
 *     may allocate with its own allocator. So, as SWIG's generated code does,
 *     the getter passes the text to the managed string callback the game
 *     registered (SWIGRegisterStringCallback_<module>, called before the
 *     login, doc-6 F6) and returns what it gives back, which the runtime
 *     allocated itself. Without a registered callback a getter returns NULL,
 *     as the generated default did.
 *   * new_<struct>___ returns a distinct object made here, delete_<struct>___
 *     forgets every member of its object and frees it only if it was made
 *     here, so a foreign or stale pointer is never freed.
 *
 * One mutex guards everything (the game may call in from any thread). Memory
 * that cannot be allocated drops the value: the getter then returns 0, as the
 * generated default does. */
#ifndef TAVERN_STUB_FIELDS_H
#define TAVERN_STUB_FIELDS_H

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define TAVERN_FIELD_BUCKETS 1024

typedef struct tavern_field {
    struct tavern_field *next;
    const void *object;
    uint32_t member;   /* index of the accessor pair in its library */
    uint64_t bits;     /* integers, pointers, floating point */
    char *text;        /* strings: an owned copy, or NULL */
} tavern_field;

typedef struct tavern_object {
    struct tavern_object *next;
} tavern_object;

/* Every member of one object is in one bucket, so delete scans one list. */
static tavern_field *tavern_fields[TAVERN_FIELD_BUCKETS];
static tavern_object *tavern_objects;
static pthread_mutex_t tavern_fields_lock = PTHREAD_MUTEX_INITIALIZER;

static size_t tavern_field_bucket(const void *object)
{
    uint64_t key = (uint64_t)(uintptr_t)object;
    key ^= key >> 33;
    key *= UINT64_C(0xff51afd7ed558ccd);
    key ^= key >> 33;
    return (size_t)(key % TAVERN_FIELD_BUCKETS);
}

/* Under tavern_fields_lock. */
static tavern_field *tavern_field_find_locked(const void *object, uint32_t member, int create)
{
    tavern_field **head = &tavern_fields[tavern_field_bucket(object)];
    for (tavern_field *field = *head; field; field = field->next)
        if (field->object == object && field->member == member)
            return field;
    if (!create)
        return NULL;
    tavern_field *field = calloc(1, sizeof *field);
    if (!field)
        return NULL;
    field->object = object;
    field->member = member;
    field->next = *head;
    *head = field;
    return field;
}

static void tavern_field_set_bits(const void *object, uint32_t member, uint64_t bits)
{
    if (!object)
        return;
    pthread_mutex_lock(&tavern_fields_lock);
    tavern_field *field = tavern_field_find_locked(object, member, 1);
    if (field)
        field->bits = bits;
    pthread_mutex_unlock(&tavern_fields_lock);
}

static uint64_t tavern_field_get_bits(const void *object, uint32_t member)
{
    if (!object)
        return 0;
    pthread_mutex_lock(&tavern_fields_lock);
    tavern_field *field = tavern_field_find_locked(object, member, 0);
    uint64_t bits = field ? field->bits : 0;
    pthread_mutex_unlock(&tavern_fields_lock);
    return bits;
}

static void tavern_field_set_text(const void *object, uint32_t member, const char *text)
{
    if (!object)
        return;
    char *copy = text ? strdup(text) : NULL;
    if (text && !copy)
        return;
    pthread_mutex_lock(&tavern_fields_lock);
    tavern_field *field = tavern_field_find_locked(object, member, 1);
    char *old = NULL;
    if (field) {
        old = field->text;
        field->text = copy;
        copy = NULL;
    }
    pthread_mutex_unlock(&tavern_fields_lock);
    free(old);
    free(copy);
}

/* SWIG's SWIG_CSharpStringHelperCallback: managed text in, a string the
 * runtime allocated out. */
typedef char *(*tavern_string_callback)(const char *text);
static tavern_string_callback tavern_string_helper;

static void tavern_field_set_string_callback(void *callback)
{
    __atomic_store_n(&tavern_string_helper, (tavern_string_callback)callback, __ATOMIC_RELEASE);
}

/* The stored string as the runtime's own allocation (through the string
 * callback; the caller frees it), or NULL when nothing is stored or no
 * callback is registered. The callback runs outside the lock, on a copy. */
static char *tavern_field_get_text(const void *object, uint32_t member)
{
    tavern_string_callback helper = __atomic_load_n(&tavern_string_helper, __ATOMIC_ACQUIRE);
    if (!object || !helper)
        return NULL;
    pthread_mutex_lock(&tavern_fields_lock);
    tavern_field *field = tavern_field_find_locked(object, member, 0);
    char *copy = field && field->text ? strdup(field->text) : NULL;
    pthread_mutex_unlock(&tavern_fields_lock);
    if (!copy)
        return NULL;
    char *result = helper(copy);
    free(copy);
    return result;
}

static void *tavern_object_new(void)
{
    tavern_object *object = calloc(1, sizeof *object);
    if (!object)
        return NULL;
    pthread_mutex_lock(&tavern_fields_lock);
    object->next = tavern_objects;
    tavern_objects = object;
    pthread_mutex_unlock(&tavern_fields_lock);
    return object;
}

static void tavern_object_delete(const void *pointer)
{
    if (!pointer)
        return;
    tavern_field *gone = NULL;
    tavern_object *mine = NULL;
    pthread_mutex_lock(&tavern_fields_lock);
    for (tavern_field **link = &tavern_fields[tavern_field_bucket(pointer)]; *link;) {
        tavern_field *field = *link;
        if (field->object == pointer) {
            *link = field->next;
            field->next = gone;
            gone = field;
        } else {
            link = &field->next;
        }
    }
    for (tavern_object **link = &tavern_objects; *link; link = &(*link)->next) {
        if ((const void *)*link == pointer) {
            mine = *link;
            *link = mine->next;
            break;
        }
    }
    pthread_mutex_unlock(&tavern_fields_lock);
    while (gone) {
        tavern_field *next = gone->next;
        free(gone->text);
        free(gone);
        gone = next;
    }
    free(mine);
}

#endif
