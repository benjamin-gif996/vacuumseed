/* SPDX-License-Identifier: MIT */
#include "vs_toeplitz.h"

#include <stdlib.h>
#include <string.h>

static inline unsigned get_bit(const uint64_t *w, size_t k)
{
    return (unsigned)((w[k >> 6] >> (k & 63)) & 1u);
}

static uint64_t bitrev64(uint64_t x)
{
    x = ((x >> 1) & 0x5555555555555555ULL) | ((x & 0x5555555555555555ULL) << 1);
    x = ((x >> 2) & 0x3333333333333333ULL) | ((x & 0x3333333333333333ULL) << 2);
    x = ((x >> 4) & 0x0F0F0F0F0F0F0F0FULL) | ((x & 0x0F0F0F0F0F0F0F0FULL) << 4);
    x = ((x >> 8) & 0x00FF00FF00FF00FFULL) | ((x & 0x00FF00FF00FF00FFULL) << 8);
    x = ((x >> 16) & 0x0000FFFF0000FFFFULL) | ((x & 0x0000FFFF0000FFFFULL) << 16);
    return (x >> 32) | (x << 32);
}

size_t vs_toeplitz_seed_bytes(unsigned n_bits, unsigned m_max)
{
    return ((size_t)n_bits + m_max - 1 + 7) / 8;
}

int vs_toeplitz_init(vs_toeplitz_t *t, unsigned n_bits, unsigned m_max,
                     const uint8_t *seed, size_t seed_len)
{
    memset(t, 0, sizeof(*t));
    if (n_bits == 0 || (n_bits & 63) || m_max == 0 ||
        seed_len < vs_toeplitz_seed_bytes(n_bits, m_max)) {
        return -1;
    }
    t->n_bits = n_bits;
    t->m_max = m_max;
    /* +2 words of zero padding so windows never read out of bounds */
    t->seed_words = ((size_t)n_bits + m_max - 1 + 63) / 64 + 2;
    t->seed = calloc(t->seed_words, sizeof(uint64_t));
    t->rev = calloc(n_bits / 64, sizeof(uint64_t));
    if (!t->seed || !t->rev) {
        vs_toeplitz_free(t);
        return -1;
    }
    const size_t nbits_seed = (size_t)n_bits + m_max - 1;
    for (size_t k = 0; k < nbits_seed; k++) {
        if ((seed[k >> 3] >> (k & 7)) & 1u) {
            t->seed[k >> 6] |= 1ULL << (k & 63);
        }
    }
    return 0;
}

void vs_toeplitz_free(vs_toeplitz_t *t)
{
    free(t->seed);
    free(t->rev);
    t->seed = NULL;
    t->rev = NULL;
}

/*
 * y_i = sum_j s[i - j + n - 1] x_j. With k = n - 1 - j and r_k = x_{n-1-k}
 * (the bit-reversed input): y_i = sum_k s[i + k] r_k = parity(window_i & r),
 * where window_i is the n-bit slice of the seed starting at bit i.
 */
void vs_toeplitz_extract(vs_toeplitz_t *t, const uint64_t *in, unsigned m, uint8_t *out)
{
    const unsigned nw = t->n_bits / 64;
    for (unsigned w = 0; w < nw; w++) {
        t->rev[w] = bitrev64(in[nw - 1 - w]);
    }
    memset(out, 0, (m + 7) / 8);
    for (unsigned i = 0; i < m; i++) {
        const size_t q = i >> 6;
        const unsigned r = i & 63;
        const uint64_t *s = t->seed + q;
        uint64_t acc = 0;
        if (r == 0) {
            for (unsigned w = 0; w < nw; w++) {
                acc ^= s[w] & t->rev[w];
            }
        } else {
            for (unsigned w = 0; w < nw; w++) {
                const uint64_t win = (s[w] >> r) | (s[w + 1] << (64 - r));
                acc ^= win & t->rev[w];
            }
        }
        out[i >> 3] |= (uint8_t)(__builtin_parityll(acc) << (i & 7));
    }
}

void vs_toeplitz_extract_ref(const vs_toeplitz_t *t, const uint64_t *in, unsigned m, uint8_t *out)
{
    const unsigned n = t->n_bits;
    memset(out, 0, (m + 7) / 8);
    for (unsigned i = 0; i < m; i++) {
        unsigned y = 0;
        for (unsigned j = 0; j < n; j++) {
            y ^= get_bit(t->seed, (size_t)i - j + n - 1) & get_bit(in, j);
        }
        out[i >> 3] |= (uint8_t)(y << (i & 7));
    }
}

void vs_pack_samples(const uint16_t *samples, unsigned count, unsigned bits, uint64_t *out_words)
{
    const size_t total = (size_t)count * bits;
    memset(out_words, 0, ((total + 63) / 64) * sizeof(uint64_t));
    size_t k = 0;
    for (unsigned s = 0; s < count; s++) {
        for (unsigned b = 0; b < bits; b++, k++) {
            if ((samples[s] >> b) & 1u) {
                out_words[k >> 6] |= 1ULL << (k & 63);
            }
        }
    }
}

int vs_toeplitz_selftest(void)
{
    /* Deterministic pseudo-random seed and input (LCG): this is a structural
     * test of the fast path, not a randomness claim. */
    enum { N = 256, M = 192 };
    uint8_t seed[(N + M - 1 + 7) / 8];
    uint64_t in[N / 64];
    uint8_t a[M / 8], b[M / 8];
    uint64_t x = 0x243F6A8885A308D3ULL;
    for (size_t i = 0; i < sizeof(seed); i++) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        seed[i] = (uint8_t)(x >> 56);
    }
    for (size_t i = 0; i < N / 64; i++) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        in[i] = x;
    }
    vs_toeplitz_t t;
    if (vs_toeplitz_init(&t, N, M, seed, sizeof(seed)) != 0) {
        return -1;
    }
    vs_toeplitz_extract(&t, in, M, a);
    vs_toeplitz_extract_ref(&t, in, M, b);
    vs_toeplitz_free(&t);
    return memcmp(a, b, sizeof(a)) == 0 ? 0 : -1;
}
