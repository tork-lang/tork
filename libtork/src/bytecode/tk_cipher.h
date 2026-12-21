/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Original pure-C99 ChaCha20 stream cipher (RFC 8439) for bytecode and bundle
** protection at rest (docs/internals/bytecode-format.md). Zero dependencies,
** zero lookup tables, endian-safe on 32/64-bit and wasm32 targets.
** Implemented once in tk_load.c so every caller shares one cold copy.
*/
#ifndef TK_CIPHER_H
#define TK_CIPHER_H

#include <stddef.h>
#include <stdint.h>

typedef struct tki_ChaCha {
    uint32_t state[16];
    uint8_t block[64];
    uint32_t pos;
} tki_ChaCha;

static inline void tki_cc_st32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void tki_chacha_init(tki_ChaCha *cc, const uint8_t key[32], const uint8_t nonce[12], uint32_t counter);
void tki_chacha_xor(tki_ChaCha *cc, uint8_t *dst, const uint8_t *src, size_t len);
int tki_resolve_bckey(const uint8_t *hostkey, int hashost, uint8_t out[32]);

#endif
