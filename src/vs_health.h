/*
 * NIST SP 800-90B section 4.4 continuous health tests on raw samples:
 *   Repetition Count Test (RCT)   cutoff C = 1 + ceil(-log2(alpha) / H)
 *   Adaptive Proportion Test (APT) cutoff C = 1 + CRITBINOM(W, 2^-H, 1 - alpha)
 * H is the claimed min-entropy per sample, alpha the false positive rate.
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_HEALTH_H
#define VS_HEALTH_H

#include <stdint.h>

enum {
    VS_HEALTH_RCT_FAIL = 1u << 0,
    VS_HEALTH_APT_FAIL = 1u << 1,
};

typedef struct vs_health {
    /* RCT */
    uint32_t rct_cutoff;
    uint16_t rct_value;
    uint32_t rct_count;
    int      rct_started;
    /* APT */
    uint32_t apt_window;
    uint32_t apt_cutoff;
    uint16_t apt_value;
    uint32_t apt_count;
    uint32_t apt_index;         /* position in the current window, 0 = new window */
    /* counters */
    uint64_t rct_failures;
    uint64_t apt_failures;
} vs_health_t;

uint32_t vs_rct_cutoff(double h, double alpha_log2);
uint32_t vs_apt_cutoff(unsigned window, double h, double alpha_log2);

void vs_health_init(vs_health_t *t, double h_claim, double alpha_log2, unsigned apt_window);
void vs_health_restart(vs_health_t *t);

/* Feed one raw sample. Returns 0 on pass, or a VS_HEALTH_* failure mask. */
static inline unsigned vs_health_feed(vs_health_t *t, uint16_t x)
{
    unsigned fail = 0;

    /* Repetition Count Test */
    if (t->rct_started && x == t->rct_value) {
        if (++t->rct_count >= t->rct_cutoff) {
            fail |= VS_HEALTH_RCT_FAIL;
            t->rct_failures++;
            t->rct_count = 1;
        }
    } else {
        t->rct_value = x;
        t->rct_count = 1;
        t->rct_started = 1;
    }

    /* Adaptive Proportion Test */
    if (t->apt_index == 0) {
        t->apt_value = x;
        t->apt_count = 1;
        t->apt_index = 1;
    } else {
        if (x == t->apt_value && ++t->apt_count >= t->apt_cutoff) {
            fail |= VS_HEALTH_APT_FAIL;
            t->apt_failures++;
            t->apt_count = 0; /* report once per window */
            t->apt_value = (uint16_t)~x;
        }
        if (++t->apt_index >= t->apt_window) {
            t->apt_index = 0;
        }
    }
    return fail;
}

#endif /* VS_HEALTH_H */
