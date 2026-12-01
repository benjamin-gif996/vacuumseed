/*
 * Toeplitz hashing randomness extractor (two-universal, Leftover Hash Lemma).
 * Matrix T (m x n) is defined by n + m_max - 1 seed bits s: T[i][j] = s[i - j + n - 1].
 * Output y = T x over GF(2). With H bits of min-entropy in x, an output of
 * m = H - 2 log2(1/eps) bits is eps-close to uniform.
 * Bits are packed LSB first: bit k of a buffer is (buf[k / 64] >> (k % 64)) & 1.
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_TOEPLITZ_H
#define VS_TOEPLITZ_H

#include <stddef.h>
#include <stdint.h>

typedef struct vs_toeplitz {
    unsigned  n_bits;           /* input length, multiple of 64 */
    unsigned  m_max;            /* maximum output length */
    uint64_t *seed;             /* n_bits + m_max - 1 bits, plus padding */
    size_t    seed_words;
    uint64_t *rev;              /* scratch: bit-reversed input */
} vs_toeplitz_t;

/* Seed size in bytes needed for (n_bits, m_max). */
size_t vs_toeplitz_seed_bytes(unsigned n_bits, unsigned m_max);

int  vs_toeplitz_init(vs_toeplitz_t *t, unsigned n_bits, unsigned m_max,
                      const uint8_t *seed, size_t seed_len);
void vs_toeplitz_free(vs_toeplitz_t *t);

/* in: n_bits/64 words. out: m bits, m <= m_max, m multiple of 8, ceil(m/8) bytes. */
void vs_toeplitz_extract(vs_toeplitz_t *t, const uint64_t *in, unsigned m, uint8_t *out);

/* Bit-by-bit reference implementation, for self-tests. */
void vs_toeplitz_extract_ref(const vs_toeplitz_t *t, const uint64_t *in, unsigned m, uint8_t *out);

/* Pack 'count' samples of 'bits' bits each, LSB first, into words. */
void vs_pack_samples(const uint16_t *samples, unsigned count, unsigned bits, uint64_t *out_words);

/* Power-on known-answer style self-test: fast path must match the reference. */
int  vs_toeplitz_selftest(void);

#endif /* VS_TOEPLITZ_H */
