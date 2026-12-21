/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Accounted session storage and rollback of unpublished analysis. */
#include <stdlib.h>
#include "tkt_check.h"

#if defined(__SANITIZE_ADDRESS__)
#define TKT_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TKT_ASAN 1
#endif
#endif

/* Transaction backups snapshot raw allocations including embedded tk_State
   slabs whose free slots are user-poisoned under AddressSanitizer. */
#ifdef TKT_ASAN
#include <sanitizer/asan_interface.h>
__attribute__((no_sanitize("address")))
static void rawcopy(void *dst, const void *src, size_t n)
{
    volatile unsigned char *d = (volatile unsigned char *)dst;
    const volatile unsigned char *s = (const volatile unsigned char *)src;
    size_t i;
    for (i = 0; i < n; i++) d[i] = s[i];
}
#else
static void rawcopy(void *dst, const void *src, size_t n)
{
    memcpy(dst, src, n);
}
#endif

/* Alignment matches every compiler/runtime allocation on native and wasm32. */
typedef union KAlloc {
    struct {
        union KAlloc *next, *prev;
        union KAlloc *hashnext;
        struct Backup *backup;
        void *payload;
        size_t size;
        File *owner;
        uint8_t old, retired, immutable, separate, arena;
    } h;
    long double align;
    void *pointer;
} KAlloc;

typedef struct Backup {
    KAlloc *allocation;
    KAlloc header;
    size_t bytes;
    unsigned char *data;
    int owned;
} Backup;

typedef struct KOperation {
    K saved;
    Backup *backups;
    size_t count, bytes;
} KOperation;

static unsigned allocationhash(const void *p)
{
    uint64_t hash = (uint64_t)(uintptr_t)p * UINT64_C(0x9E3779B97F4A7C15);
    return (unsigned)(hash >> 32) & 255;
}

static KAlloc *allocation(K *k, void *p)
{
    KAlloc *a;
    for (a = (KAlloc *)k->largealloc[allocationhash(p)]; a; a = a->h.hashnext)
        if (a->h.payload == p) return a;
    return (KAlloc *)p - 1;
}

static void destroyallocation(KAlloc *a)
{
    if (a->h.separate) free(a->h.payload);
    free(a);
}

/* Exactly 8x the measured peaks documented in docs/toolchain/check.md.
   All constants fit wasm32. */
static const tkt_Limits defaults = {
    (size_t)556430896, UINT64_C(5787128), UINT64_C(376800),
    UINT64_C(47504), UINT64_C(320080)
};

static void peak(K *k)
{
    if (k->usage.current > k->usage.peak)
        k->usage.peak = k->usage.current;
}

void kabort(K *k, int error)
{
    k->operationerror = error;
    k->oom = error == TKT_OP_ALLOCATION;
    if (k->jmp)
        TKC_LONGJMP(*k->jmp, 1);
}

static int checkpoint(K *k)
{
    if (k->cancelled && k->cancelled(k->cancelud)) {
        k->operationerror = TKT_OP_CANCELLED;
        return 0;
    }
    return 1;
}

void kworkslow(K *k, int error)
{
    if (error) kabort(k, error);
    if (!checkpoint(k))
        kabort(k, k->operationerror);
}

static void unlinkalloc(K *k, KAlloc *a)
{
    if (a->h.separate) {
        KAlloc **bucket = (KAlloc **)&k->largealloc[allocationhash(a->h.payload)];
        while (*bucket != a) bucket = &(*bucket)->h.hashnext;
        *bucket = a->h.hashnext;
    }
    if (a->h.prev) a->h.prev->h.next = a->h.next;
    else k->allocations = (union KAlloc *)a->h.next;
    if (a->h.next) a->h.next->h.prev = a->h.prev;
    k->usage.current -= sizeof *a + a->h.size;
    destroyallocation(a);
}

/* Never unwinds through a runtime/compiler protected call. Its own error
   handler returns control to the operation before kabort is used. */
static void *resize(K *k, void *p, size_t n, File *owner, int immutable)
{
    KAlloc *old = p ? allocation(k, p) : NULL, *a;
    int separate = n >= 4096;
    if (n == 0) {
        if (old) {
            if (k->operation && old->h.old) old->h.retired = 1;
            else unlinkalloc(k, old);
        }
        return NULL;
    }
    if (!checkpoint(k)) return NULL;
    if (k->failafter == 0) { k->operationerror = TKT_OP_ALLOCATION; return NULL; }
    if (k->failafter != SIZE_MAX) k->failafter--;
    if (n > SIZE_MAX - sizeof *a || sizeof *a + n > k->limits.memory ||
        k->usage.current > k->limits.memory - sizeof *a - n) {
        k->operationerror = TKT_OP_MEMORY;
        return NULL;
    }
    a = (KAlloc *)malloc(sizeof *a + (separate ? 0 : n));
    if (a == NULL) { k->operationerror = TKT_OP_ALLOCATION; return NULL; }
    memset(a, 0, sizeof *a);
    a->h.separate = (uint8_t)separate;
    a->h.payload = a + 1;
    if (separate) {
        if (k->failafter == 0) { free(a); k->operationerror = TKT_OP_ALLOCATION; return NULL; }
        if (k->failafter != SIZE_MAX) k->failafter--;
        a->h.payload = malloc(n);
        if (!a->h.payload) { free(a); k->operationerror = TKT_OP_ALLOCATION; return NULL; }
        a->h.hashnext = (KAlloc *)k->largealloc[allocationhash(a->h.payload)];
        k->largealloc[allocationhash(a->h.payload)] = (union KAlloc *)a;
    }
    memset(a->h.payload, 0, n);
    a->h.next = (KAlloc *)k->allocations;
    if (a->h.next) a->h.next->h.prev = a;
    a->h.size = n;
    a->h.owner = old ? old->h.owner : owner;
    a->h.immutable = old ? old->h.immutable : (uint8_t)immutable;
    k->allocations = (union KAlloc *)a;
    k->usage.current += sizeof *a + n;
    peak(k);
    if (old) {
        memcpy(a->h.payload, p, old->h.size < n ? old->h.size : n);
        resize(k, p, 0, NULL, 0);
    }
    return a->h.payload;
}

void *krealloc(K *k, void *p, size_t n)
{
    void *q = resize(k, p, n, k->cur, 0);
    if (n && !q) kabort(k, k->operationerror);
    return q;
}
void *kalloc(K *k, size_t n) { return krealloc(k, NULL, n); }
void *kcalloc(K *k, size_t n, size_t size)
{
    void *p;
    if (size && n > SIZE_MAX / size) { kabort(k, TKT_OP_ALLOCATION); return NULL; }
    p = kalloc(k, n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
void kfree(K *k, void *p) { resize(k, p, 0, NULL, 0); }
void kowner(K *k, void *p, File *owner, int immutable)
{
    KAlloc *a = allocation(k, p);
    (void)k;
    a->h.owner = owner;
    a->h.immutable = (uint8_t)immutable;
}
void kmarkarena(K *k, void *p) { allocation(k, p)->h.arena = 1; }
void *kfilealloc(File *f, void *p, size_t n)
{
    void *q = resize(f->owner, p, n, f, 0);
    if (n && !q) kabort(f->owner, f->owner->operationerror);
    return q;
}
void *kfrontalloc(void *ud, void *p, size_t old, size_t n)
{
    File *f = (File *)ud;
    (void)old;
    return resize(f->owner, p, n, f, 1);
}
void *kvmalloc(void *ud, void *p, size_t old, size_t n)
{
    (void)old;
    return resize((K *)ud, p, n, NULL, 0);
}

void khostload(K *k, char **src, size_t len, char **chunk)
{
    size_t namesize = strlen(*chunk) + 1, external = namesize;
    char *source = NULL, *name = NULL;
    int error, overflow = 0;
    if (src) {
        if (len >= SIZE_MAX - namesize)
            overflow = 1;
        else
            external += len + 1;
    }
    if (overflow || external > SIZE_MAX - k->usage.current) {
        k->operationerror = TKT_OP_MEMORY;
    } else {
        k->usage.current += external;
        peak(k);
        if (k->usage.current > k->limits.memory) k->operationerror = TKT_OP_MEMORY;
        else {
            name = (char *)resize(k, NULL, namesize, NULL, 1);
            if (name) memcpy(name, *chunk, namesize);
            if (src && name) {
                source = (char *)resize(k, NULL, len + 1, k->cur, 1);
                if (source) { memcpy(source, *src, len); source[len] = 0; }
            }
        }
    }
    free(*chunk);
    if (src) free(*src);
    k->usage.current -= external;
    if (!name || (src && !source)) {
        error = k->operationerror ? k->operationerror : TKT_OP_ALLOCATION;
        kfree(k, name);
        kfree(k, source);
        kabort(k, error);
    }
    *chunk = name;
    if (src) *src = source;
}

static size_t backuppayload(K *k, KAlloc *a)
{
    return a->h.immutable || (a->h.owner && a->h.payload != a->h.owner && !k->nrepl) ? 0 :
           a->h.arena ? ((Chunk *)a->h.payload)->used : a->h.size;
}

int kbegin(K *k)
{
    KOperation *op;
    KAlloc *a;
    size_t count = 0, bytes = 0;
    unsigned char *data;
    k->operationerror = TKT_OP_OK;
    k->oom = 0;
    k->usage.work = k->usage.types = k->usage.dependencies = k->usage.instructions = 0;
    if (!checkpoint(k)) return 0;
    if (k->failafter == 0) { k->operationerror = TKT_OP_ALLOCATION; return 0; }
    if (k->failafter != SIZE_MAX) k->failafter--;
    if (sizeof *op > k->limits.memory || k->usage.current > k->limits.memory - sizeof *op) {
        k->operationerror = TKT_OP_MEMORY;
        return 0;
    }
    op = (KOperation *)malloc(sizeof *op);
    if (!op) { k->operationerror = TKT_OP_ALLOCATION; return 0; }
    memset(op, 0, sizeof *op);
    op->saved = *k;
    k->operationgeneration = k->generation;
    k->operation = (struct KOperation *)op;
    op->bytes = sizeof *op;
    k->usage.current += sizeof *op;
    peak(k);
    for (a = (KAlloc *)k->allocations; a; a = a->h.next) a->h.old = 1;
    for (a = (KAlloc *)k->allocations; a; a = a->h.next) {
        size_t payload = backuppayload(k, a);
        if (!checkpoint(k)) { krollback(k); return 0; }
        if (payload > SIZE_MAX - sizeof(Backup) || bytes > SIZE_MAX - sizeof(Backup) - payload) {
            k->operationerror = TKT_OP_MEMORY;
            krollback(k);
            return 0;
        }
        bytes += sizeof(Backup) + payload;
        count++;
    }
    if (bytes) {
        if (bytes > k->limits.memory || k->usage.current > k->limits.memory - bytes) {
            k->operationerror = TKT_OP_MEMORY;
            krollback(k);
            return 0;
        }
        if (k->failafter == 0) { k->operationerror = TKT_OP_ALLOCATION; krollback(k); return 0; }
        if (k->failafter != SIZE_MAX) k->failafter--;
        op->backups = (Backup *)malloc(bytes);
        if (!op->backups) { k->operationerror = TKT_OP_ALLOCATION; krollback(k); return 0; }
        op->bytes += bytes;
        k->usage.current += bytes;
        peak(k);
    }
    data = count ? (unsigned char *)op->backups + count * sizeof(Backup) : NULL;
    for (a = (KAlloc *)k->allocations; a; a = a->h.next) {
        size_t payload = backuppayload(k, a);
        Backup *b = &op->backups[op->count++];
        b->allocation = a;
        b->header = *a;
        b->bytes = payload;
        b->data = payload ? data : NULL;
        b->owned = 0;
        a->h.backup = b;
        if (payload) rawcopy(data, a->h.payload, payload);
        data += payload;
    }
    return 1;
}

void ktouch(K *k, const void *p)
{
    KOperation *op = (KOperation *)k->operation;
    KAlloc *a;
    Chunk *c;
    Backup *b;
    size_t payload;
    uintptr_t value = (uintptr_t)p;
    if (!op || !p) return;
    for (c = k->chunks; c; c = c->next)
        if (value >= (uintptr_t)c && value - (uintptr_t)c < c->used) break;
    if (c) a = allocation(k, c);
    else {
        for (a = (KAlloc *)k->allocations; a; a = a->h.next)
            if (value >= (uintptr_t)a->h.payload && value - (uintptr_t)a->h.payload < a->h.size) break;
    }
    if (!a || !a->h.old) return;
    b = a->h.backup;
    if (!b || b->bytes) return;
    if (a->h.immutable) { kabort(k, TKT_OP_INVARIANT); return; }
    payload = a->h.arena ? ((Chunk *)a->h.payload)->used : a->h.size;
    if (payload > k->limits.memory || k->usage.current > k->limits.memory - payload)
        kabort(k, TKT_OP_MEMORY);
    if (!checkpoint(k)) kabort(k, k->operationerror);
    if (k->failafter == 0) kabort(k, TKT_OP_ALLOCATION);
    if (k->failafter != SIZE_MAX) k->failafter--;
    b->data = (unsigned char *)malloc(payload);
    if (!b->data) kabort(k, TKT_OP_ALLOCATION);
    b->bytes = payload;
    b->owned = 1;
    rawcopy(b->data, a->h.payload, payload);
    k->usage.current += payload;
    peak(k);
    op->bytes += payload;
}

void krollback(K *k)
{
    KOperation *op = (KOperation *)k->operation;
    size_t i;
    KAlloc *a, *anext;
    int error = k->operationerror ? k->operationerror : TKT_OP_ALLOCATION;
    tkt_Usage usage = k->usage;
    size_t failafter = k->failafter;
    if (!op) return;
    for (a = (KAlloc *)k->allocations; a; a = anext) {
        anext = a->h.next;
        if (!a->h.old) destroyallocation(a);
    }
    for (i = 0; i < op->count; i++) {
        Backup *b = &op->backups[i];
        if (b->bytes) {
#ifdef TKT_ASAN
            ASAN_UNPOISON_MEMORY_REGION(b->allocation->h.payload, b->bytes);
#endif
            rawcopy(b->allocation->h.payload, b->data, b->bytes);
        }
        *b->allocation = b->header;
        if (b->owned) free(b->data);
    }
    free(op->backups);
    for (a = (KAlloc *)op->saved.allocations; a; a = a->h.next) a->h.old = 0;
    *k = op->saved;
    k->operation = NULL;
    k->operationerror = error;
    k->failafter = failafter;
    usage.current = k->usage.current;
    k->usage = usage;
    free(op);
}

void kcommit(K *k)
{
    KOperation *op = (KOperation *)k->operation;
    KAlloc *a, *next;
    size_t i;
    if (!op) return;
    k->operation = NULL;
    for (a = (KAlloc *)k->allocations; a; a = next) {
        next = a->h.next;
        a->h.old = 0;
        a->h.backup = NULL;
        if (a->h.retired) unlinkalloc(k, a);
    }
    for (i = 0; i < op->count; i++)
        if (op->backups[i].owned) free(op->backups[i].data);
    free(op->backups);
    k->usage.current -= op->bytes;
    free(op);
}

void kfreeall(K *k)
{
    KAlloc *a = (KAlloc *)k->allocations;
    while (a) { KAlloc *next = a->h.next; destroyallocation(a); a = next; }
    k->allocations = NULL;
}

void *kscope(K *k) { return k->allocations; }
void kdiscard(K *k, void *boundary)
{
    while ((void *)k->allocations != boundary)
        unlinkalloc(k, (KAlloc *)k->allocations);
}

int kownedby(K *k, const void *p, File *f)
{
    KAlloc *a;
    uintptr_t v = (uintptr_t)p;
    for (a = (KAlloc *)k->allocations; a; a = a->h.next)
        if (a->h.owner == f && v >= (uintptr_t)a->h.payload && v - (uintptr_t)a->h.payload < a->h.size)
            return 1;
    return 0;
}

void ksharedtype(K *k, const void *p)
{
    Chunk *c;
    File *f = k->cur;
    uintptr_t value = (uintptr_t)p;
    if (!f || f->library || f->isdefs || f->sharedwrite) return;
    for (c = k->chunks; c; c = c->next)
        if (value >= (uintptr_t)c && value - (uintptr_t)c < c->used) {
            if (c->owner && c->owner != f) f->sharedwrite = 1;
            return;
        }
}

typedef struct Region {
    uintptr_t start, end;
    File *owner;
} Region;

static int byregion(const void *a, const void *b)
{
    uintptr_t x = ((const Region *)a)->start, y = ((const Region *)b)->start;
    return x < y ? -1 : x > y;
}

/* Regions are file-owned. Preserve a superseded file only while a live
   analysis can still reference its source or types. Scanning pointer-sized
   words is conservative: it can retain a version, never free a live one. */
void kcollect(K *k)
{
    KAlloc *a, *next;
    File *f, **fp;
    Region *regions;
    size_t n = 0, i;
    int changed, dead = 0, conservative = k->nrepl != 0;
    Chunk **cp;
    for (f = k->files; f; f = f->next) {
        f->retained = !f->dead;
        dead |= f->dead;
        if (!f->dead) {
            uint32_t j;
            conservative |= f->sharedwrite;
            for (j = 0; j < f->nref && !conservative; j++)
                conservative |= f->refs[j].deffile && f->refs[j].deffile->dead;
            for (j = 0; j < f->nfact && !conservative; j++)
                conservative |= f->facts[j].causefile && f->facts[j].causefile->dead;
        }
    }
    if (!dead) return;
    if (!conservative) goto reclaim;
    for (a = (KAlloc *)k->allocations; a; a = a->h.next) n++;
    regions = (Region *)kalloc(k, n * sizeof *regions);
    kowner(k, regions, NULL, 0);
    for (a = (KAlloc *)k->allocations, i = 0; a; a = a->h.next)
        if (a->h.payload != regions) {
            regions[i].start = (uintptr_t)a->h.payload;
            regions[i].end = regions[i].start + a->h.size;
            regions[i++].owner = a->h.retired ? NULL : a->h.owner;
        }
    if (n > 1) qsort(regions, n, sizeof *regions, byregion);
    do {
        changed = 0;
        for (a = (KAlloc *)k->allocations; a; a = a->h.next) {
            size_t start = 0, end = a->h.size;
            const unsigned char *bytes = (const unsigned char *)a->h.payload;
            Chunk *c;
            if (a->h.retired || a->h.immutable || a->h.payload == regions ||
                (a->h.owner && (!a->h.owner->retained || a->h.payload == a->h.owner))) continue;
            for (c = k->chunks; c; c = c->next)
                if ((void *)c == bytes) {
                    start = (sizeof *c + 7) & ~(size_t)7;
                    end = c->used;
                    break;
                }
            for (i = start; i + sizeof(uintptr_t) <= end; i += sizeof(void *)) {
                uintptr_t p;
                size_t lo = 0, hi = n;
                memcpy(&p, bytes + i, sizeof p);
                while (lo < hi) {
                    size_t mid = lo + (hi - lo) / 2;
                    if (regions[mid].start <= p) lo = mid + 1;
                    else hi = mid;
                }
                if (lo && p < regions[lo - 1].end && regions[lo - 1].owner && !regions[lo - 1].owner->retained) {
                    regions[lo - 1].owner->retained = 1;
                    changed = 1;
                }
            }
            kwork(k, KWORK_DEPENDENCY, 1);
        }
    } while (changed);
    kfree(k, regions);
reclaim:
    /* Unlink headers before freeing their regions. File headers are freed
       last so ownership tests below never dereference a freed File. */
    for (cp = &k->chunks; *cp;)
        if ((*cp)->owner && !(*cp)->owner->retained) *cp = (*cp)->next;
        else cp = &(*cp)->next;
    for (a = (KAlloc *)k->allocations; a; a = next) {
        next = a->h.next;
        kwork(k, KWORK_DEPENDENCY, 1);
        if (!a->h.retired && a->h.owner && !a->h.owner->retained && a->h.payload != a->h.owner)
            kfree(k, a->h.payload);
    }
    for (fp = &k->files; (f = *fp) != NULL;)
        if (!f->retained) { *fp = f->next; kfree(k, f); }
        else fp = &f->next;
}

int tkt_operationerror(tkt_Checker *k) { return k->operationerror; }
const char *tkt_operationmessage(int error)
{
    static const char *const messages[] = { "success", "not enough memory", "analysis cancelled",
        "analysis memory limit exceeded", "analysis work limit exceeded", "type analysis limit exceeded",
        "dependency analysis limit exceeded", "type-function instruction limit exceeded", "compiler invariant failed",
        "required source dependency is unavailable; restore it or repair the import and check again" };
    return error >= 0 && (size_t)error < sizeof messages / sizeof messages[0] ? messages[error] : "analysis failed";
}
void tkt_limits(tkt_Checker *k, const tkt_Limits *limits) { k->limits = limits ? *limits : defaults; }
void tkt_usage(tkt_Checker *k, tkt_Usage *usage) { *usage = k->usage; }
void tkt_cancel(tkt_Checker *k, int (*cancelled)(void *), void *ud) { k->cancelled = cancelled; k->cancelud = ud; }
void tkt_effects(tkt_Checker *k, int strict) { k->strict = (uint8_t)(strict != 0); }
void tkt_failallocation(tkt_Checker *k, size_t after) { k->failafter = after; }
void tkt_revisions(tkt_Checker *k, uint64_t configuration, uint64_t definitions)
{
    if (configuration != k->configuration || definitions != k->definitions) {
        k->configuration = configuration;
        k->definitions = definitions;
        k->revisionsdirty = 1;
    }
}
