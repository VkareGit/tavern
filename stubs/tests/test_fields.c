// SPDX-License-Identifier: GPL-3.0-or-later
/* Behaviour test of the stored fields of a generated stand-in
 * (stubs/stubgen.py, Field accessors; stubs/runtime/stub_fields.h).
 *
 * Built by stubs/test together with the generated library source and the
 * table stubs/tests/fields_table.py writes from its manifest, so it runs over
 * every accessor pair of the game's real import listing: with
 * AddressSanitizer, UndefinedBehaviorSanitizer and leak checking, and again
 * with ThreadSanitizer. Prints one line per check and "N passed, M failed". */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fields_table.h"

static int passed, failed;

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (ok)
        passed++;
    else
        failed++;
}

/* Stands in for the managed SWIGStringHelper: returns its own allocation,
 * which the caller frees, as Mono does with a returned string. */
static int callback_calls;
static char *string_callback(const char *text)
{
    __atomic_fetch_add(&callback_calls, 1, __ATOMIC_RELAXED);
    return strdup(text);
}

/* A value distinct per field, object and round, with high bits set so a
 * narrowing or a lost sign shows. */
static uint64_t value_for(int field, int object, int round)
{
    return UINT64_C(0x9e3779b97f4a7c15) * (uint64_t)(field + 1) ^ (uint64_t)object << 40 ^ (uint64_t)round << 20;
}

static int all_integers_back(void *object, int salt, int *mismatches)
{
    int ok = 1;
    for (int i = 0; i < FIELD_CASES; i++) {
        const field_case *c = &field_cases[i];
        if (c->kind == FIELD_STRING)
            continue;
        uint64_t want = c->expected(value_for(i, salt, 0));
        if (c->get(object) != want) {
            ok = 0;
            if (mismatches && (*mismatches)++ < 3)
                printf("      %s: got 0x%llx, wanted 0x%llx\n", c->name, (unsigned long long)c->get(object),
                       (unsigned long long)want);
        }
    }
    return ok;
}

static int all_zero(void *object)
{
    for (int i = 0; i < FIELD_CASES; i++) {
        const field_case *c = &field_cases[i];
        if (c->kind == FIELD_STRING) {
            char *text = c->get_text(object);
            int empty = text == NULL;
            free(text);
            if (!empty)
                return 0;
        } else if (c->get(object) != 0) {
            return 0;
        }
    }
    return 1;
}

/* Threads: each sets and reads back every field of its own object, and all
 * write and read the same member of one shared object at once. */
enum { THREADS = 8, ROUNDS = 40 };
static void *shared_object;
static void *worker(void *arg)
{
    int id = (int)(intptr_t)arg;
    void *mine = (void *)object_news[id % OBJECT_NEWS]();
    int ok = mine != NULL;
    for (int round = 0; round < ROUNDS && ok; round++) {
        for (int i = 0; i < FIELD_CASES; i++) {
            const field_case *c = &field_cases[i];
            if (c->kind == FIELD_STRING) {
                char text[32];
                snprintf(text, sizeof text, "t%d-r%d-f%d", id, round, i);
                c->set_text(mine, text);
                c->set_text(shared_object, text);
                char *back = c->get_text(mine);
                ok &= back && strcmp(back, text) == 0;
                free(back);
                free(c->get_text(shared_object));
            } else {
                uint64_t value = value_for(i, id, round);
                c->set(mine, value);
                c->set(shared_object, value);
                ok &= c->get(mine) == c->expected(value);
                (void)c->get(shared_object);
            }
        }
    }
    object_deletes[0](mine);
    return (void *)(intptr_t)ok;
}

int main(void)
{
    char line[256];
    int counts[3] = {0, 0, 0};
    for (int i = 0; i < FIELD_CASES; i++)
        counts[field_cases[i].kind]++;
    printf("%d stored fields (%d integer, %d pointer, %d string), %d new_, %d delete_, %d accessors skipped\n",
           FIELD_CASES, counts[FIELD_INTEGER], counts[FIELD_POINTER], counts[FIELD_STRING], OBJECT_NEWS,
           OBJECT_DELETES, FIELDS_SKIPPED);

    /* Objects: every new_ gives a distinct object. */
    void *objects[OBJECT_NEWS];
    int distinct = 1;
    for (int i = 0; i < OBJECT_NEWS; i++) {
        objects[i] = (void *)object_news[i]();
        distinct &= objects[i] != NULL;
        for (int j = 0; j < i; j++)
            distinct &= objects[i] != objects[j];
    }
    snprintf(line, sizeof line, "each of the %d new_ functions returns a new, distinct object", OBJECT_NEWS);
    check(distinct, line);
    void *a = objects[0], *b = objects[OBJECT_NEWS - 1];
    static char foreign_memory[16]; /* an object the library did not make */
    void *foreign = foreign_memory;

    check(all_zero(a), "a new object reads 0 and NULL in every field");

    /* Integers and pointers: per object. */
    for (int i = 0; i < FIELD_CASES; i++) {
        const field_case *c = &field_cases[i];
        if (c->kind == FIELD_STRING)
            continue;
        c->set(a, value_for(i, 1, 0));
        c->set(b, value_for(i, 2, 0));
        c->set(foreign, value_for(i, 3, 0));
    }
    int mismatches = 0;
    int back = all_integers_back(a, 1, &mismatches) && all_integers_back(b, 2, &mismatches)
               && all_integers_back(foreign, 3, &mismatches);
    snprintf(line, sizeof line,
             "%d integer and %d pointer fields: each getter returns what its setter wrote, per object "
             "(two made here, one foreign)", counts[FIELD_INTEGER], counts[FIELD_POINTER]);
    check(back, line);
    int same_type_exact = 1;
    for (int i = 0; i < FIELD_CASES; i++) {
        const field_case *c = &field_cases[i];
        if (c->kind == FIELD_STRING)
            continue;
        c->set(a, 1);
        same_type_exact &= c->get(a) == 1;
        c->set(a, value_for(i, 1, 0));
    }
    check(same_type_exact, "a later set replaces the value");

    /* NULL object: the setter does nothing, the getter gives 0. */
    for (int i = 0; i < FIELD_CASES; i++) {
        const field_case *c = &field_cases[i];
        if (c->kind == FIELD_STRING)
            c->set_text(NULL, "x");
        else
            c->set(NULL, value_for(i, 4, 0));
    }
    check(all_zero(NULL), "a NULL object stores nothing and reads 0 and NULL");

    /* Strings: copied in, returned through the registered callback. */
    const field_case *text_field = NULL;
    for (int i = 0; i < FIELD_CASES && !text_field; i++)
        if (field_cases[i].kind == FIELD_STRING)
            text_field = &field_cases[i];
    if (text_field) {
        text_field->set_text(a, "before the callback");
        check(text_field->get_text(a) == NULL,
              "a string getter returns NULL while no string callback is registered");
        register_string_callback((void *)string_callback);
        int strings_ok = 1;
        for (int i = 0; i < FIELD_CASES; i++) {
            const field_case *c = &field_cases[i];
            if (c->kind != FIELD_STRING)
                continue;
            char buffer[64];
            snprintf(buffer, sizeof buffer, "field %d of a", i);
            c->set_text(a, buffer);
            snprintf(buffer, sizeof buffer, "field %d of b", i);
            c->set_text(b, buffer);
            memset(buffer, 'x', sizeof buffer - 1); /* the caller's buffer is gone after the call */
            char *got_a = c->get_text(a), *got_b = c->get_text(b);
            char want_a[64], want_b[64];
            snprintf(want_a, sizeof want_a, "field %d of a", i);
            snprintf(want_b, sizeof want_b, "field %d of b", i);
            strings_ok &= got_a && got_b && strcmp(got_a, want_a) == 0 && strcmp(got_b, want_b) == 0 && got_a != got_b;
            free(got_a);
            free(got_b);
        }
        snprintf(line, sizeof line,
                 "%d string fields: the text is copied when set and handed back through the callback "
                 "(%d calls), per object", counts[FIELD_STRING], callback_calls);
        check(strings_ok && callback_calls == 2 * counts[FIELD_STRING], line);
        text_field->set_text(a, "replaced");
        text_field->set_text(a, NULL);
        check(text_field->get_text(a) == NULL, "setting NULL clears a string field (and frees the old text)");
    }

    /* delete_: forgets the object's fields, frees only objects made here. */
    object_deletes[0](a);
    check(all_zero(a) && all_integers_back(b, 2, NULL), "delete_ forgets every field of its object, not of others");
    object_deletes[OBJECT_DELETES - 1](a);
    object_deletes[0](foreign);
    check(all_zero(foreign), "delete_ of a foreign or already deleted object forgets its fields and frees nothing");

    /* Threads. */
    shared_object = (void *)object_news[0]();
    pthread_t threads[THREADS];
    for (int i = 0; i < THREADS; i++)
        pthread_create(&threads[i], NULL, worker, (void *)(intptr_t)i);
    int threads_ok = 1;
    for (int i = 0; i < THREADS; i++) {
        void *result;
        pthread_join(threads[i], &result);
        threads_ok &= result != NULL;
    }
    snprintf(line, sizeof line, "%d threads x %d rounds: own objects read back, one shared object written at once",
             THREADS, ROUNDS);
    check(threads_ok, line);

    object_deletes[0](shared_object);
    for (int i = 1; i < OBJECT_NEWS; i++)
        object_deletes[0](objects[i]);
    check(all_zero(b), "every object deleted at the end (the leak check sees the rest)");
    printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
