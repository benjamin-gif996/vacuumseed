/* SPDX-License-Identifier: MIT */
#include "vs_source.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* xoshiro256** by Blackman and Vigna (public domain). Used ONLY to simulate
 * the physical noise. It is never used as a source of output randomness. */
static inline uint64_t rotl(uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

static uint64_t xoshiro_next(uint64_t s[4])
{
    const uint64_t result = rotl(s[1] * 5, 7) * 9;
    const uint64_t t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 45);
    return result;
}

static uint64_t splitmix64(uint64_t *x)
{
    uint64_t z = (*x += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static double uniform01(vs_source_t *s)
{
    /* 53 random bits in (0, 1) */
    return ((double)(xoshiro_next(s->rng) >> 11) + 0.5) * 0x1.0p-53;
}

double vs_source_gauss(vs_source_t *s)
{
    if (s->have_spare) {
        s->have_spare = 0;
        return s->spare;
    }
    /* Box-Muller */
    double u1 = uniform01(s);
    double u2 = uniform01(s);
    double r = sqrt(-2.0 * log(u1));
    double th = 2.0 * M_PI * u2;
    s->spare = r * sin(th);
    s->have_spare = 1;
    return r * cos(th);
}

void vs_fault_params_clear(vs_fault_params_t *f)
{
    f->mask = 0;
    f->laser_factor = 1.0;
    f->gain_factor = 1.0;
    f->interference_amp = 0.0;
    f->interference_hz = 50.0;
}

void vs_source_init(vs_source_t *s, const vs_config_t *cfg, uint64_t seed)
{
    memset(s, 0, sizeof(*s));
    s->cfg = cfg;
    for (int i = 0; i < 4; i++) {
        s->rng[i] = splitmix64(&seed);
    }
    s->dt = 1.0 / cfg->sample_rate;
    s->last = (uint16_t)(1u << (cfg->adc_bits - 1));
    vs_fault_params_clear(&s->f);
}

int vs_source_open_replay(vs_source_t *s, const char *path)
{
    s->replay = fopen(path, "rb");
    return s->replay ? 0 : -1;
}

void vs_source_close(vs_source_t *s)
{
    if (s->replay) {
        fclose(s->replay);
        s->replay = NULL;
    }
}

void vs_source_set_faults(vs_source_t *s, const vs_fault_params_t *f)
{
    s->f = *f;
}

static uint16_t quantise(const vs_config_t *c, double x)
{
    const double levels = (double)(1u << c->adc_bits);
    const double delta = 2.0 * c->adc_range / levels;
    double v = floor((x + c->adc_range) / delta);
    if (v < 0.0) {
        v = 0.0;
    }
    if (v > levels - 1.0) {
        v = levels - 1.0;
    }
    return (uint16_t)v;
}

static int replay_read(vs_source_t *s, uint16_t *out)
{
    uint8_t b[2];
    if (fread(b, 1, 2, s->replay) != 2) {
        rewind(s->replay);
        if (fread(b, 1, 2, s->replay) != 2) {
            return -1;
        }
    }
    *out = (uint16_t)(b[0] | (b[1] << 8));
    *out &= (uint16_t)((1u << s->cfg->adc_bits) - 1u);
    return 0;
}

void vs_source_read(vs_source_t *s, uint16_t *out, unsigned n)
{
    const vs_config_t *c = s->cfg;
    const vs_fault_params_t *f = &s->f;
    const double sq = c->sigma_q * sqrt(f->mask & VS_FAULT_LASER ? f->laser_factor : 1.0);
    const double gain = (f->mask & VS_FAULT_SATURATION) ? f->gain_factor : 1.0;
    const double amp = (f->mask & VS_FAULT_INTERFERENCE) ? f->interference_amp : 0.0;

    for (unsigned i = 0; i < n; i++) {
        uint16_t v;
        if (f->mask & VS_FAULT_STUCK) {
            v = s->last;
        } else if (s->replay && replay_read(s, &v) == 0) {
            /* recorded sample */
        } else {
            /* quadrature of the vacuum (shot noise) + classical electronic noise */
            double x = sq * vs_source_gauss(s) + c->sigma_c * vs_source_gauss(s);
            if (amp != 0.0) {
                x += amp * sin(2.0 * M_PI * f->interference_hz * s->t);
            }
            x *= gain;
            v = quantise(c, x);
        }
        s->t += s->dt;
        if (s->t > 1e6) {
            s->t = 0.0;
        }
        s->last = v;
        out[i] = v;
    }
}
