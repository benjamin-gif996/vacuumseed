/*
 * Min-entropy estimators.
 *
 * 1. Physical model (conditional min-entropy given the classical noise).
 *    A sample is x = e + q with q ~ N(0, sigma_q^2) (vacuum shot noise) and
 *    e the classical noise, known to the adversary, |e| <= e_max.
 *    The ADC has 2^b bins of width delta = 2R / 2^b, edge bins saturate.
 *    The worst-case guessing probability is the max of
 *      - a central bin centred on e:   erf(delta / (2 sqrt(2) sigma_q))
 *      - an edge bin with |e| = e_max: Phi((-R + delta + e_max) / sigma_q)
 *    and H_min = -log2 of that maximum.
 *
 * 2. NIST SP 800-90B section 6.3.1 Most Common Value estimate (model free).
 *
 * 3. Empirical saturation bound from clipped samples (Wilson upper bound).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_ENTROPY_H
#define VS_ENTROPY_H

#include <stdint.h>

double vs_hmin_model(double sigma_q, double sigma_c, double e_max_sigmas,
                     double adc_range, unsigned adc_bits);

double vs_hmin_mcv(const uint32_t *counts, unsigned nbins, uint64_t n);

double vs_hmin_clipping(uint64_t clipped_low, uint64_t clipped_high, uint64_t n);

/* Running statistics over one estimation window. */
typedef struct vs_window_stats {
    uint64_t n;
    double   sum;
    double   sumsq;
    double   sum_lag1;          /* sum of x[i] * x[i-1] */
    double   prev;
    int      have_prev;
    uint64_t clip_lo;
    uint64_t clip_hi;
    uint32_t *counts;           /* 2^adc_bits bins */
    unsigned nbins;
} vs_window_stats_t;

int    vs_window_init(vs_window_stats_t *w, unsigned adc_bits);
void   vs_window_free(vs_window_stats_t *w);
void   vs_window_reset(vs_window_stats_t *w);

static inline void vs_window_add(vs_window_stats_t *w, uint16_t v)
{
    const double x = (double)v;
    w->n++;
    w->sum += x;
    w->sumsq += x * x;
    if (w->have_prev) {
        w->sum_lag1 += x * w->prev;
    }
    w->prev = x;
    w->have_prev = 1;
    w->counts[v]++;
    if (v == 0) {
        w->clip_lo++;
    } else if (v == w->nbins - 1) {
        w->clip_hi++;
    }
}

double vs_window_mean(const vs_window_stats_t *w);       /* in ADC codes */
double vs_window_variance(const vs_window_stats_t *w);   /* in ADC codes^2 */
double vs_window_autocorr1(const vs_window_stats_t *w);  /* lag-1 autocorrelation */

#endif /* VS_ENTROPY_H */
