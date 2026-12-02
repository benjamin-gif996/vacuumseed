/*
 * Unit and integration tests for the portable core (host and QNX).
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE 1
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../src/vs_config.h"
#include "../src/vs_engine.h"
#include "../src/vs_entropy.h"
#include "../src/vs_health.h"
#include "../src/vs_source.h"
#include "../src/vs_toeplitz.h"

static int g_fail = 0;
static int g_pass = 0;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (cond) {                                                   \
            g_pass++;                                                 \
        } else {                                                      \
            g_fail++;                                                 \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);      \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
        }                                                             \
    } while (0)

static uint64_t lcg(uint64_t *x)
{
    *x = *x * 6364136223846793005ULL + 1442695040888963407ULL;
    return *x;
}

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* ------------------------------------------------------------------ Toeplitz */

static void test_toeplitz(void)
{
    CHECK(vs_toeplitz_selftest() == 0, "toeplitz power-on self-test");

    const unsigned sizes[][2] = { { 64, 8 }, { 128, 64 }, { 640, 200 }, { 6144, 4928 } };
    uint64_t x = 42;
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        const unsigned n = sizes[s][0], m = sizes[s][1];
        size_t sl = vs_toeplitz_seed_bytes(n, m);
        uint8_t *seed = malloc(sl);
        uint64_t *in = malloc(n / 8);
        uint8_t *a = malloc(m / 8), *b = malloc(m / 8);
        for (size_t i = 0; i < sl; i++) {
            seed[i] = (uint8_t)(lcg(&x) >> 56);
        }
        for (size_t i = 0; i < n / 64; i++) {
            in[i] = lcg(&x);
        }
        vs_toeplitz_t t;
        CHECK(vs_toeplitz_init(&t, n, m, seed, sl) == 0, "init n=%u m=%u", n, m);
        vs_toeplitz_extract(&t, in, m, a);
        vs_toeplitz_extract_ref(&t, in, m, b);
        CHECK(memcmp(a, b, m / 8) == 0, "fast == reference for n=%u m=%u", n, m);
        /* shorter output is a prefix (submatrix) of the longer one */
        uint8_t *c = malloc(m / 8);
        unsigned m2 = (m / 2) & ~7u;
        if (m2 >= 8) {
            vs_toeplitz_extract(&t, in, m2, c);
            CHECK(memcmp(a, c, m2 / 8) == 0, "prefix property n=%u m=%u", n, m2);
        }
        /* linearity over GF(2): T(x ^ y) = Tx ^ Ty */
        uint64_t *in2 = malloc(n / 8), *in3 = malloc(n / 8);
        uint8_t *d = malloc(m / 8), *f = malloc(m / 8);
        for (size_t i = 0; i < n / 64; i++) {
            in2[i] = lcg(&x);
            in3[i] = in[i] ^ in2[i];
        }
        vs_toeplitz_extract(&t, in2, m, d);
        vs_toeplitz_extract(&t, in3, m, f);
        int lin = 1;
        for (unsigned i = 0; i < m / 8; i++) {
            lin &= (f[i] == (uint8_t)(a[i] ^ d[i]));
        }
        CHECK(lin, "linearity n=%u m=%u", n, m);
        vs_toeplitz_free(&t);
        free(seed); free(in); free(a); free(b); free(c); free(in2); free(in3); free(d); free(f);
    }
    /* bad parameters */
    uint8_t seed[64] = { 0 };
    vs_toeplitz_t t;
    CHECK(vs_toeplitz_init(&t, 100, 8, seed, sizeof(seed)) != 0, "n not multiple of 64 rejected");
    CHECK(vs_toeplitz_init(&t, 256, 256, seed, sizeof(seed) - 1) != 0, "short seed rejected");
}

static void test_pack(void)
{
    uint16_t s[2] = { 0x0ABC, 0x0123 };
    uint64_t w[1];
    vs_pack_samples(s, 2, 12, w);
    CHECK(w[0] == (0x0ABCULL | (0x0123ULL << 12)), "pack 12-bit samples LSB first");
}

/* ------------------------------------------------------------------ health */

static void test_health_cutoffs(void)
{
    CHECK(vs_rct_cutoff(9.9, 20.0) == 4, "RCT cutoff H=9.9 alpha=2^-20");
    CHECK(vs_rct_cutoff(9.9, 40.0) == 6, "RCT cutoff H=9.9 alpha=2^-40");
    CHECK(vs_rct_cutoff(1.0, 20.0) == 21, "RCT cutoff H=1 alpha=2^-20 (SP 800-90B example)");
    /* Reference values computed independently with scipy.stats.binom.ppf */
    CHECK(vs_apt_cutoff(1024, 1.0, 20.0) == 589, "APT cutoff W=1024 H=1, got %u",
          vs_apt_cutoff(1024, 1.0, 20.0));
    CHECK(vs_apt_cutoff(512, 9.9, 20.0) == 8, "APT cutoff W=512 H=9.9 alpha=2^-20, got %u",
          vs_apt_cutoff(512, 9.9, 20.0));
    CHECK(vs_apt_cutoff(512, 9.9, 40.0) == 12, "APT cutoff W=512 H=9.9 alpha=2^-40, got %u",
          vs_apt_cutoff(512, 9.9, 40.0));
}

static void test_health_behaviour(void)
{
    vs_config_t c;
    vs_config_defaults(&c);
    vs_health_t h;
    vs_health_init(&h, 9.9, c.alpha_log2, c.apt_window);

    /* stuck-at: RCT must fire after exactly rct_cutoff identical samples */
    unsigned fired_at = 0;
    for (unsigned i = 1; i <= 100 && !fired_at; i++) {
        if (vs_health_feed(&h, 1234) & VS_HEALTH_RCT_FAIL) {
            fired_at = i;
        }
    }
    CHECK(fired_at == h.rct_cutoff, "RCT fires at sample %u (cutoff %u)", fired_at, h.rct_cutoff);

    /* healthy simulated source: no failure over 4 million samples */
    vs_health_init(&h, 9.9, c.alpha_log2, c.apt_window);
    vs_source_t src;
    vs_source_init(&src, &c, 7);
    uint16_t buf[4096];
    unsigned fails = 0;
    for (int k = 0; k < 1000; k++) {
        vs_source_read(&src, buf, 4096);
        for (int i = 0; i < 4096; i++) {
            fails |= vs_health_feed(&h, buf[i]);
        }
    }
    CHECK(fails == 0, "no false alarm on 4M healthy samples (mask %u)", fails);

    /* saturated source: APT must fire */
    vs_fault_params_t f;
    vs_fault_params_clear(&f);
    f.mask = VS_FAULT_SATURATION;
    f.gain_factor = 3.0;
    vs_source_set_faults(&src, &f);
    vs_health_restart(&h);
    fails = 0;
    for (int k = 0; k < 50; k++) {
        vs_source_read(&src, buf, 4096);
        for (int i = 0; i < 4096; i++) {
            fails |= vs_health_feed(&h, buf[i]);
        }
    }
    CHECK(fails & VS_HEALTH_APT_FAIL, "APT detects ADC saturation");
}

/* ------------------------------------------------------------------ entropy */

static void test_entropy_model(void)
{
    /* Reference values from tools/verify_model.py (scipy, independent code) */
    const double h_nom = vs_hmin_model(0.19, 0.06, 5.0, 1.0, 12);
    CHECK(fabs(h_nom - 9.9298) < 1e-3, "H_model nominal = %.4f", h_nom);
    const double h_low = vs_hmin_model(0.19 * sqrt(0.001), 0.06, 5.0, 1.0, 12);
    CHECK(fabs(h_low - 4.9473) < 1e-3, "H_model laser 0.1%% = %.4f", h_low);
    const double h_sat = vs_hmin_model(0.597, 0.06, 5.0, 1.0, 12);
    CHECK(h_sat < 3.2 && h_sat > 2.9, "H_model saturated = %.4f", h_sat);
    CHECK(vs_hmin_model(0.0, 0.06, 5.0, 1.0, 12) == 0.0, "no quantum noise, no entropy");

    /* MCV on a uniform histogram of 4096 bins x 100 */
    uint32_t *counts = calloc(4096, sizeof(uint32_t));
    for (int i = 0; i < 4096; i++) {
        counts[i] = 100;
    }
    double h = vs_hmin_mcv(counts, 4096, 409600);
    CHECK(h > 11.3 && h < 12.0, "MCV uniform 12-bit = %.3f", h);
    counts[0] = 409600 - 4095 * 100 + 100;
    free(counts);

    CHECK(vs_hmin_clipping(0, 0, 65536) > 13.0, "no clipping, bound is loose");
    CHECK(vs_hmin_clipping(3200, 3100, 65536) < 4.5, "5%% clipping limits entropy");
}

/* ------------------------------------------------------------------ engine */

static int wait_state(vs_engine_t *e, uint32_t want, int timeout_ms, vs_status_t *st)
{
    for (int t = 0; t < timeout_ms; t += 20) {
        vs_engine_get_status(e, st);
        if (st->state == want) {
            return 1;
        }
        sleep_ms(20);
    }
    vs_engine_get_status(e, st);
    return st->state == want;
}

static uint8_t *test_seed(const vs_config_t *c, size_t *len)
{
    const unsigned n_bits = c->block_samples * c->adc_bits;
    *len = vs_toeplitz_seed_bytes(n_bits, n_bits);
    uint8_t *seed = malloc(*len);
    uint64_t x = 99;
    for (size_t i = 0; seed && i < *len; i++) {
        seed[i] = (uint8_t)(lcg(&x) >> 56);
    }
    return seed;
}

static void test_engine(void)
{
    vs_config_t c;
    vs_config_defaults(&c);
    /* A generous ADC buffer, so that a slow or loaded test machine does not
     * trigger sample-gap restarts here. test_sample_gap covers them. */
    c.adc_buffer_us = 1000000;
    const unsigned n_bits = c.block_samples * c.adc_bits;
    size_t sl = vs_toeplitz_seed_bytes(n_bits, n_bits);
    uint8_t *seed = malloc(sl);
    uint64_t x = 99;
    for (size_t i = 0; i < sl; i++) {
        seed[i] = (uint8_t)(lcg(&x) >> 56);
    }
    vs_engine_t *e = vs_engine_create(&c, seed, sl, 12345, 1);
    CHECK(e != NULL, "engine create");
    if (!e) {
        free(seed);
        return;
    }
    CHECK(vs_engine_start(e) == 0, "engine start");
    vs_status_t st;
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st), "reaches OK (state %s)", vs_state_name(st.state));
    CHECK(st.h_model > 9.8 && st.h_model < 10.1, "live H_model %.3f", st.h_model);
    CHECK(st.h_mcv > 9.0, "live H_mcv %.3f", st.h_mcv);
    CHECK(fabs(st.autocorr1) < st.autocorr_limit, "white noise: rho1 %.4f", st.autocorr1);

    uint8_t key[32];
    CHECK(vs_engine_read_full(e, key, sizeof(key), 2000) == 0, "read 32 bytes when healthy");

    /* statistical sanity of 1 MiB of output */
    const size_t N = 1u << 20;
    uint8_t *out = malloc(N);
    int got = vs_engine_read_full(e, out, N, 20000);
    CHECK(got == 0, "read 1 MiB");
    if (got == 0) {
        uint64_t ones = 0;
        uint64_t freq[256] = { 0 };
        for (size_t i = 0; i < N; i++) {
            ones += (uint64_t)__builtin_popcount(out[i]);
            freq[out[i]]++;
        }
        const double bits = 8.0 * (double)N;
        const double z = ((double)ones - bits / 2.0) / sqrt(bits / 4.0);
        CHECK(fabs(z) < 5.0, "monobit z = %.2f", z);
        double chi = 0.0;
        const double exp = (double)N / 256.0;
        for (int i = 0; i < 256; i++) {
            chi += ((double)freq[i] - exp) * ((double)freq[i] - exp) / exp;
        }
        /* 255 dof: mean 255, sd 22.6. 5 sigma window */
        CHECK(chi > 142.0 && chi < 368.0, "byte chi-square = %.1f", chi);
    }
    free(out);

    /* stuck ADC: RCT trips, reads fail closed */
    CHECK(vs_engine_set_fault(e, VS_FAULT_STUCK, 0) == 0, "inject stuck");
    CHECK(wait_state(e, VS_STATE_FAILED, 3000, &st), "stuck -> FAILED");
    CHECK(st.reasons & VS_REASON_RCT, "reason RCT (0x%x)", st.reasons);
    errno = 0;
    CHECK(vs_engine_read(e, key, sizeof(key), 100) == -1 && errno == EIO, "fail closed: EIO");

    /* repair */
    vs_engine_clear_faults(e);
    vs_engine_reset(e);
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st), "recovers after reset (state %s)", vs_state_name(st.state));

    /* weak laser: statistics look fine, physics says no */
    CHECK(vs_engine_set_fault(e, VS_FAULT_LASER, 0.001) == 0, "inject laser 0.1%%");
    CHECK(wait_state(e, VS_STATE_FAILED, 8000, &st), "weak laser -> FAILED");
    CHECK(st.reasons & VS_REASON_LOW_ENTROPY, "reason low quantum entropy (0x%x)", st.reasons);
    CHECK(st.h_mcv > c.h_floor, "NIST MCV alone would not see it: %.2f bits", st.h_mcv);
    CHECK(st.h_model < c.h_floor, "physical model does: %.2f bits", st.h_model);
    vs_engine_clear_faults(e);
    vs_engine_reset(e);
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st), "recovers after laser fix");

    /* moderate laser drop: degraded, still producing */
    CHECK(vs_engine_set_fault(e, VS_FAULT_LASER, 0.1) == 0, "inject laser 10%%");
    CHECK(wait_state(e, VS_STATE_DEGRADED, 8000, &st), "laser 10%% -> DEGRADED (state %s, h %.2f)",
          vs_state_name(st.state), st.h_used);
    CHECK(vs_engine_read_full(e, key, sizeof(key), 2000) == 0, "degraded still serves");
    vs_engine_clear_faults(e);
    vs_engine_reset(e);
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st), "recovers after laser restored");

    /* 50 Hz pickup: noise no longer white */
    CHECK(vs_engine_set_fault(e, VS_FAULT_INTERFERENCE, 0.1) == 0, "inject 50 Hz");
    CHECK(wait_state(e, VS_STATE_FAILED, 8000, &st), "interference -> FAILED");
    CHECK(st.reasons & VS_REASON_CORRELATION, "reason correlation (0x%x, rho %.3f)",
          st.reasons, st.autocorr1);
    vs_engine_clear_faults(e);
    vs_engine_reset(e);
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st), "recovers after interference");

    /* saturation */
    CHECK(vs_engine_set_fault(e, VS_FAULT_SATURATION, 3.0) == 0, "inject saturation");
    CHECK(wait_state(e, VS_STATE_FAILED, 8000, &st), "saturation -> FAILED");
    vs_engine_clear_faults(e);
    vs_engine_reset(e);
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st), "recovers after saturation");

    /* invalid fault values are rejected */
    CHECK(vs_engine_set_fault(e, VS_FAULT_LASER, 0.0) == -1 && errno == EINVAL, "laser 0 rejected");
    CHECK(vs_engine_set_fault(e, 999, 1.0) == -1, "unknown fault rejected");

    vs_engine_get_status(e, &st);
    /* Timing depends on the platform: an emulator without hardware
     * virtualisation cannot keep a 2 ms period, real hardware can. The check
     * only catches a sampler that falls behind for good (over 1 % of periods). */
    const double periods = st.uptime_s * 1e6 / st.period_us;
    CHECK((double)st.deadline_misses <= 0.01 * periods + 5, "sampler deadline misses: %llu of %.0f periods",
          (unsigned long long)st.deadline_misses, periods);
    printf("  sampler: %.0f periods of %.0f us, %llu missed, worst lateness %.0f us, rt priority %s\n",
           periods, st.period_us, (unsigned long long)st.deadline_misses,
           st.lateness_max_all_us, st.rt_policy_ok ? "granted" : "not granted");
    vs_engine_destroy(e);

    /* demo controls disabled by default */
    e = vs_engine_create(&c, seed, sl, 1, 0);
    CHECK(e && vs_engine_set_fault(e, VS_FAULT_STUCK, 0) == -1 && errno == EPERM,
          "fault injection refused without demo mode");
    vs_engine_destroy(e);
    free(seed);
}

/* A sampler that wakes up later than the ADC buffer can hold has lost
 * samples: the startup tests must run again, but a latched failure stays. */
static void test_sample_gap(void)
{
    vs_config_t c;
    vs_config_defaults(&c);
    c.adc_buffer_us = 200000;   /* 200 ms: far above normal scheduling noise */
    size_t sl;
    uint8_t *seed = test_seed(&c, &sl);
    vs_engine_t *e = seed ? vs_engine_create(&c, seed, sl, 777, 1) : NULL;
    CHECK(e != NULL && vs_engine_start(e) == 0, "gap engine start");
    if (!e) {
        free(seed);
        return;
    }
    vs_status_t st;
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st), "gap engine reaches OK");
    const uint64_t g0 = st.sample_gaps;

    CHECK(vs_engine_set_fault(e, VS_FAULT_STALL, 300) == 0, "inject a 300 ms stall");
    CHECK(wait_state(e, VS_STATE_STARTUP, 3000, &st), "stall beyond the buffer -> STARTUP (state %s)",
          vs_state_name(st.state));
    CHECK(st.reasons & VS_REASON_SAMPLE_GAP, "reason sample gap (0x%x)", st.reasons);
    CHECK(st.sample_gaps == g0 + 1 && st.last_gap_us >= 290000.0, "one gap counted, %.0f us late",
          st.last_gap_us);
    uint8_t key[32];
    errno = 0;
    CHECK(vs_engine_read(e, key, sizeof(key), 0) <= 0, "no output while startup tests rerun");
    CHECK(wait_state(e, VS_STATE_OK, 8000, &st) && st.reasons == 0, "recovers after the gap (0x%x)",
          st.reasons);

    CHECK(vs_engine_set_fault(e, VS_FAULT_STALL, 50) == 0, "inject a 50 ms stall");
    sleep_ms(400);
    vs_engine_get_status(e, &st);
    CHECK(st.state == VS_STATE_OK && st.sample_gaps == g0 + 1, "stall within the buffer: no gap (state %s)",
          vs_state_name(st.state));

    CHECK(vs_engine_set_fault(e, VS_FAULT_LASER, 0.001) == 0, "gap test: weak laser");
    CHECK(wait_state(e, VS_STATE_FAILED, 8000, &st), "gap test: FAILED");
    CHECK(vs_engine_set_fault(e, VS_FAULT_STALL, 300) == 0, "stall while failed");
    sleep_ms(800);
    vs_engine_get_status(e, &st);
    CHECK(st.state == VS_STATE_FAILED && st.sample_gaps == g0 + 2, "a gap never clears a failure (state %s)",
          vs_state_name(st.state));

    CHECK(vs_engine_set_fault(e, VS_FAULT_STALL, 0.0) == -1 && errno == EINVAL, "stall 0 rejected");
    CHECK(vs_engine_set_fault(e, VS_FAULT_STALL, 5000.0) == -1 && errno == EINVAL, "stall 5 s rejected");
    vs_engine_destroy(e);
    free(seed);
}

int main(void)
{
    printf("VacuumSeed tests\n");
    test_pack();
    test_toeplitz();
    test_health_cutoffs();
    test_health_behaviour();
    test_entropy_model();
    test_engine();
    test_sample_gap();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
