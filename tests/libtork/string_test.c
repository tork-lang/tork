/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/internals/strings.md: interning identity, hashing of every byte of long strings,
** intern table growth and shrinking, and real hash collisions with a fixed
** seed.
*/
#include "util.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tk_table.h"

#define N 300000

/* The i-th distinct test string: its number, then filler up to a length
   that varies from 8 to 80 bytes. */
static size_t mkstr(char *buf, uint32_t i)
{
    size_t len = 8 + (i * 7) % 73;
    int n = snprintf(buf, 16, "%u:", i);
    size_t j;
    for (j = (size_t)n; j < len; j++)
        buf[j] = (char)('a' + (i + j) % 26);
    return len;
}

typedef struct HashIdx {
    uint32_t hash, idx;
} HashIdx;

static int byhash(const void *a, const void *b)
{
    uint32_t x = ((const HashIdx *)a)->hash, y = ((const HashIdx *)b)->hash;
    return x < y ? -1 : x > y;
}

int main(void)
{
    Heap h = {0, 0};
    tk_State *L = tk_newstate(test_alloc, &h, NULL);
    tki_Global *g;
    tki_Table *keep;
    static char buf[400], buf2[400];
    HashIdx *hi;
    size_t len, p;
    uint32_t i, maskgrown, found = 0;
    CHECK(L != NULL);
    g = L->g;

    /* Identity, contents and every byte hashed, for every length across the
       short/long boundary. */
    for (len = 0; len < 300; len++) {
        tki_String *s1, *s2;
        for (p = 0; p < len; p++)
            buf[p] = (char)(p * 13 + len);
        memcpy(buf2, buf, len);
        s1 = tki_newlstr(L, buf, len);
        s2 = tki_newlstr(L, buf2, len);
        CHECK(s1 == s2);
        CHECK(s1->len == len && memcmp(tki_strdata(s1), buf, len) == 0 && tki_strdata(s1)[len] == 0);
        for (p = 0; p < len; p++) {
            tki_String *s3;
            buf2[p] ^= 1;
            s3 = tki_newlstr(L, buf2, len);
            CHECK(s3 != s1 && s3->hash != s1->hash);
            buf2[p] ^= 1;
        }
    }

    /* Growth: N strings stay interned and are found again after every
       resize. */
    keep = tki_newtable(L, N, 0);
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "keep")), keep);
    for (i = 0; i < N; i++) {
        len = mkstr(buf, i);
        tki_setstr(&keep->array[i], tki_newlstr(L, buf, len));
    }
    CHECK(g->strt.mask + 1 >= g->strt.count && g->strt.count >= N);
    maskgrown = g->strt.mask;
    tki_fullgc(L);
    for (i = 0; i < N; i++) {
        tki_String *s = tki_strv(&keep->array[i]);
        len = mkstr(buf, i);
        CHECK(s->len == len && memcmp(tki_strdata(s), buf, len) == 0);
        CHECK(tki_newlstr(L, buf, len) == s);
    }

    /* Collisions: among N strings some share the full 32-bit hash; they must
       still be distinct strings. */
    hi = (HashIdx *)malloc(N * sizeof *hi);
    CHECK(hi != NULL);
    for (i = 0; i < N; i++) {
        hi[i].hash = tki_strv(&keep->array[i])->hash;
        hi[i].idx = i;
    }
    qsort(hi, N, sizeof *hi, byhash);
    for (i = 1; i < N; i++) {
        if (hi[i].hash == hi[i - 1].hash) {
            tki_String *a = tki_strv(&keep->array[hi[i].idx]);
            tki_String *b = tki_strv(&keep->array[hi[i - 1].idx]);
            CHECK(a != b);
            len = mkstr(buf, hi[i].idx);
            CHECK(tki_newlstr(L, buf, len) == a);
            len = mkstr(buf, hi[i - 1].idx);
            CHECK(tki_newlstr(L, buf, len) == b);
            found++;
        }
    }
    CHECK(found > 0);
    free(hi);

    /* Dropping the strings frees them and shrinks the intern table; the same
       text interns again afterwards. */
    for (i = 0; i < N; i++)
        tki_setnil(&keep->array[i]);
    tki_fullgc(L);
    CHECK(g->strt.count < 1000);
    CHECK(g->strt.mask < maskgrown);
    for (i = 0; i < 1000; i++) {
        tki_String *s;
        len = mkstr(buf, i);
        s = tki_newlstr(L, buf, len);
        CHECK(s->len == len && tki_newlstr(L, buf, len) == s);
    }

    /* The seed changes every hash. */
    CHECK(tki_hash(1, "seeded", 6) != tki_hash(2, "seeded", 6));
    CHECK(tki_hash(1, buf, 200) != tki_hash(2, buf, 200));

    /* The scratch buffer interns its contents once. */
    memcpy(tki_sbreserve(L, 3), "abc", 3);
    tki_sbadvance(g, 3);
    for (i = 0; i < 100; i++) {
        int n = snprintf(tki_sbreserve(L, 16), 16, "%u", i);
        tki_sbadvance(g, (size_t)n);
    }
    {
        tki_String *built = tki_sbfinish(L);
        size_t n = 3;
        memcpy(buf, "abc", 3);
        for (i = 0; i < 100; i++)
            n += (size_t)snprintf(buf + n, 16, "%u", i);
        CHECK(built == tki_newlstr(L, buf, n));
    }

    tk_close(L);
    CHECK(h.live == 0 && h.blocks == 0);
    return 0;
}
