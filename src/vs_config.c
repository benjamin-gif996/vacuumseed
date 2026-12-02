/* SPDX-License-Identifier: MIT */
#include "vs_config.h"

void vs_config_defaults(vs_config_t *c)
{
    c->adc_bits        = 12;
    c->adc_range       = 1.0;
    c->sigma_q         = 0.19;
    c->sigma_c         = 0.06;
    c->e_max_sigmas    = 5.0;
    c->sample_rate     = 200000.0;
    c->period_us       = 2000;
    c->adc_buffer_us   = 16000;
    c->alpha_log2      = 40.0;
    c->apt_window      = 512;
    c->est_window      = 65536;
    c->h_floor         = 6.0;
    c->degraded_ratio  = 0.9;
    c->autocorr_sigmas = 6.0;
    c->block_samples   = 512;
    c->eps_log2        = 64;
    c->prio_sampler    = 40;
    c->prio_extractor  = 20;
    c->prio_service    = 10;
}

unsigned vs_config_batch(const vs_config_t *c)
{
    double b = c->sample_rate * (double)c->period_us / 1e6;
    if (b < 1.0) {
        b = 1.0;
    }
    return (unsigned)b;
}
