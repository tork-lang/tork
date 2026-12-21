/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Shared helpers for the libtork unit tests: a check macro, a checking host
** allocator, and a deterministic random generator.
*/
#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tk_state.h"

#define CHECK(c) \
    do { \
        if (!(c)) { \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1); \
        } \
    } while (0)

/* Host allocator that records each block's size and checks that the runtime
   passes the right old size back, so accounting bugs fail loudly. */
typedef struct Heap {
    size_t live;   /* bytes the runtime holds */
    size_t blocks;
} Heap;

static inline void *test_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    Heap *h = (Heap *)ud;
    size_t *hdr = ptr ? (size_t *)ptr - 2 : NULL;
    if (hdr)
        CHECK(hdr[0] == osize);
    else
        CHECK(osize == 0);
    if (nsize == 0) {
        if (hdr) {
            free(hdr);
            h->live -= osize;
            h->blocks--;
        }
        return NULL;
    }
    hdr = (size_t *)realloc(hdr, nsize + 2 * sizeof(size_t));
    if (hdr == NULL)
        return NULL;
    if (ptr == NULL)
        h->blocks++;
    hdr[0] = nsize;
    h->live = h->live - osize + nsize;
    return hdr + 2;
}

/* xorshift64*: the same sequence on every run. */
static uint64_t rng_state = 0x9E3779B97F4A7C15ull;

static inline uint32_t rnd(void)
{
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1Dull) >> 32);
}

#define rndbelow(n) (rnd() % (uint32_t)(n))

#define REGISTRY(L) ((tki_Table *)(L)->g->registry.u.obj)

#endif
