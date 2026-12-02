/*
 * Raw entropy source: a simulated balanced-homodyne front end measuring the
 * vacuum quadrature, digitised by an ADC, with injectable physical faults.
 * A replay mode streams recorded raw samples (uint16 little endian).
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_SOURCE_H
#define VS_SOURCE_H

#include <stdint.h>
#include <stdio.h>
#include "vs_config.h"

/* Injectable faults (demo and test only). */
enum {
    VS_FAULT_LASER        = 1u << 0, /* local-oscillator power drops: value = power factor (0,1] */
    VS_FAULT_STUCK        = 1u << 1, /* ADC output frozen */
    VS_FAULT_SATURATION   = 1u << 2, /* amplifier gain too high: value = gain factor */
    VS_FAULT_INTERFERENCE = 1u << 3, /* 50 Hz pickup: value = amplitude (normalised units) */
    VS_FAULT_STALL        = 1u << 4, /* the sampler oversleeps once: value = delay in ms.
                                        Handled by the engine, not by the source. */
};

typedef struct vs_fault_params {
    unsigned mask;
    double   laser_factor;      /* default 1.0 */
    double   gain_factor;       /* default 1.0 */
    double   interference_amp;  /* default 0.0 */
    double   interference_hz;   /* default 50.0 */
} vs_fault_params_t;

typedef struct vs_source {
    const vs_config_t *cfg;
    uint64_t rng[4];            /* xoshiro256** state (simulation only) */
    int      have_spare;
    double   spare;
    double   t;                 /* simulated time in seconds */
    double   dt;
    uint16_t last;
    vs_fault_params_t f;
    FILE    *replay;            /* optional recorded samples */
} vs_source_t;

void     vs_fault_params_clear(vs_fault_params_t *f);
void     vs_source_init(vs_source_t *s, const vs_config_t *cfg, uint64_t seed);
int      vs_source_open_replay(vs_source_t *s, const char *path);
void     vs_source_close(vs_source_t *s);
void     vs_source_set_faults(vs_source_t *s, const vs_fault_params_t *f);
void     vs_source_read(vs_source_t *s, uint16_t *out, unsigned n);

/* Exposed for tests: standard normal deviate from the simulation PRNG. */
double   vs_source_gauss(vs_source_t *s);

#endif /* VS_SOURCE_H */
