/* SPDX-License-Identifier: MIT */
#include "vs_entropy.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static double phi(double z)
{
    return 0.5 * erfc(-z / sqrt(2.0));
}

double vs_hmin_model(double sigma_q, double sigma_c, double e_max_sigmas,
                     double adc_range, unsigned adc_bits)
{
    if (!(sigma_q > 0.0)) {
        return 0.0;
    }
    const double delta = 2.0 * adc_range / (double)(1u << adc_bits);
    const double e_max = e_max_sigmas * sigma_c;
    const double p_central = erf(delta / (2.0 * sqrt(2.0) * sigma_q));
    const double p_edge = phi((-adc_range + delta + e_max) / sigma_q);
    double p = p_central > p_edge ? p_central : p_edge;
    if (p >= 1.0) {
        return 0.0;
    }
    return -log2(p);
}

double vs_hmin_mcv(const uint32_t *counts, unsigned nbins, uint64_t n)
{
    if (n < 2) {
        return 0.0;
    }
    uint32_t max = 0;
    for (unsigned i = 0; i < nbins; i++) {
        if (counts[i] > max) {
            max = counts[i];
        }
    }
    const double p = (double)max / (double)n;
    double pu = p + 2.576 * sqrt(p * (1.0 - p) / (double)(n - 1));
    if (pu > 1.0) {
        pu = 1.0;
    }
    return -log2(pu);
}

/* Wilson score upper bound at z = 2.576 (99%) */
static double wilson_upper(uint64_t k, uint64_t n)
{
    const double z = 2.576;
    const double nn = (double)n;
    const double ph = (double)k / nn;
    const double denom = 1.0 + z * z / nn;
    const double centre = ph + z * z / (2.0 * nn);
    const double margin = z * sqrt(ph * (1.0 - ph) / nn + z * z / (4.0 * nn * nn));
    double u = (centre + margin) / denom;
    return u > 1.0 ? 1.0 : u;
}

double vs_hmin_clipping(uint64_t clipped_low, uint64_t clipped_high, uint64_t n)
{
    if (n == 0) {
        return 0.0;
    }
    uint64_t k = clipped_low > clipped_high ? clipped_low : clipped_high;
    return -log2(wilson_upper(k, n));
}

int vs_window_init(vs_window_stats_t *w, unsigned adc_bits)
{
    memset(w, 0, sizeof(*w));
    w->nbins = 1u << adc_bits;
    w->counts = calloc(w->nbins, sizeof(uint32_t));
    return w->counts ? 0 : -1;
}

void vs_window_free(vs_window_stats_t *w)
{
    free(w->counts);
    w->counts = NULL;
}

void vs_window_reset(vs_window_stats_t *w)
{
    uint32_t *c = w->counts;
    unsigned nb = w->nbins;
    memset(c, 0, nb * sizeof(uint32_t));
    memset(w, 0, sizeof(*w));
    w->counts = c;
    w->nbins = nb;
}

double vs_window_mean(const vs_window_stats_t *w)
{
    return w->n ? w->sum / (double)w->n : 0.0;
}

double vs_window_variance(const vs_window_stats_t *w)
{
    if (w->n < 2) {
        return 0.0;
    }
    const double m = vs_window_mean(w);
    double v = (w->sumsq - (double)w->n * m * m) / (double)(w->n - 1);
    return v > 0.0 ? v : 0.0;
}

double vs_window_autocorr1(const vs_window_stats_t *w)
{
    if (w->n < 3) {
        return 0.0;
    }
    const double m = vs_window_mean(w);
    const double var = w->sumsq / (double)w->n - m * m;
    if (!(var > 0.0)) {
        return 1.0; /* constant signal: fully correlated */
    }
    const double cov = w->sum_lag1 / (double)(w->n - 1) - m * m;
    return cov / var;
}
