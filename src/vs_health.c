/* SPDX-License-Identifier: MIT */
#include "vs_health.h"

#include <math.h>
#include <string.h>

uint32_t vs_rct_cutoff(double h, double alpha_log2)
{
    if (!(h > 0.0)) {
        return 2;
    }
    return 1u + (uint32_t)ceil(alpha_log2 / h);
}

/* Smallest k such that P(X <= k) >= 1 - alpha for X ~ Binomial(n, p). */
static uint32_t critbinom(unsigned n, double p, double alpha)
{
    const double target = 1.0 - alpha;
    if (p <= 0.0) {
        return 0;
    }
    if (p >= 1.0) {
        return n;
    }
    /* log pmf(0) = n log(1-p), then pmf(k+1) = pmf(k) (n-k)/(k+1) p/(1-p) */
    double log_pmf = (double)n * log1p(-p);
    double cdf = exp(log_pmf);
    const double lr = log(p) - log1p(-p);
    for (unsigned k = 0; k < n; k++) {
        if (cdf >= target) {
            return k;
        }
        log_pmf += log((double)(n - k)) - log((double)(k + 1)) + lr;
        cdf += exp(log_pmf);
    }
    return n;
}

uint32_t vs_apt_cutoff(unsigned window, double h, double alpha_log2)
{
    const double p = exp2(-h);
    const double alpha = exp2(-alpha_log2);
    return 1u + critbinom(window, p, alpha);
}

void vs_health_init(vs_health_t *t, double h_claim, double alpha_log2, unsigned apt_window)
{
    memset(t, 0, sizeof(*t));
    t->rct_cutoff = vs_rct_cutoff(h_claim, alpha_log2);
    t->apt_window = apt_window;
    t->apt_cutoff = vs_apt_cutoff(apt_window, h_claim, alpha_log2);
}

void vs_health_restart(vs_health_t *t)
{
    t->rct_started = 0;
    t->rct_count = 0;
    t->apt_index = 0;
    t->apt_count = 0;
}
