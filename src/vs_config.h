/*
 * VacuumSeed: fail-closed quantum entropy service for QNX 8.0
 * Configuration of the noise model, health tests, extraction and scheduling.
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_CONFIG_H
#define VS_CONFIG_H

#include <stdint.h>

typedef struct vs_config {
    /* ADC front end. Input range is [-adc_range, +adc_range]. */
    unsigned adc_bits;          /* resolution in bits (12) */
    double   adc_range;         /* half range, normalised units (1.0) */

    /* Calibrated noise model, same units as adc_range.
     * sigma_q: vacuum shot noise std at nominal local-oscillator power.
     * sigma_c: classical electronic noise std, measured with the LO off.
     * The adversary is assumed to know the classical noise, bounded by
     * e_max = e_max_sigmas * sigma_c. */
    double   sigma_q;           /* 0.19 */
    double   sigma_c;           /* 0.06 */
    double   e_max_sigmas;      /* 5 */

    /* Sampling cadence. batch = sample_rate * period_us / 1e6 */
    double   sample_rate;       /* simulated samples per second (200000) */
    unsigned period_us;         /* sampler period, multiple of the tick (2000) */
    unsigned adc_buffer_us;     /* ADC buffer depth: a later wake-up loses samples (16000) */

    /* NIST SP 800-90B continuous health tests */
    double   alpha_log2;        /* -log2 of the false positive rate (40: 24/7 use) */
    unsigned apt_window;        /* adaptive proportion test window (512) */

    /* Online min-entropy estimation */
    unsigned est_window;        /* samples per estimation window (65536) */
    double   h_floor;           /* fail closed below this, bits/sample (6.0) */
    double   degraded_ratio;    /* DEGRADED below ratio * h_claim (0.9) */
    double   autocorr_sigmas;   /* lag-1 autocorrelation alarm, in 1/sqrt(N) units (6) */

    /* Randomness extraction (Toeplitz hashing) */
    unsigned block_samples;     /* raw samples per extracted block (512) */
    unsigned eps_log2;          /* statistical distance 2^-eps_log2 per block (64) */

    /* Real-time priorities (QNX: 1..255, Linux SCHED_FIFO: 1..99) */
    int      prio_sampler;      /* 40 */
    int      prio_extractor;    /* 20 */
    int      prio_service;      /* 10: HTTP and stress threads */
} vs_config_t;

void vs_config_defaults(vs_config_t *c);

/* Samples per sampler period. */
unsigned vs_config_batch(const vs_config_t *c);

#endif /* VS_CONFIG_H */
