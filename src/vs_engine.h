/*
 * The entropy engine: a periodic real-time sampler thread (source, health
 * tests, online min-entropy estimation) feeding an extractor thread
 * (Toeplitz hashing) that fills an output pool. Fails closed.
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_ENGINE_H
#define VS_ENGINE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "vs_config.h"
#include "vs_source.h"

typedef enum {
    VS_STATE_STARTUP  = 0,  /* startup tests running, no output */
    VS_STATE_OK       = 1,
    VS_STATE_DEGRADED = 2,  /* entropy below nominal: output rate reduced */
    VS_STATE_FAILED   = 3,  /* fail closed: no output until reset */
} vs_state_t;

/* Latched failure reasons */
enum {
    VS_REASON_RCT         = 1u << 0,
    VS_REASON_APT         = 1u << 1,
    VS_REASON_LOW_ENTROPY = 1u << 2,  /* quantum noise share too small */
    VS_REASON_CORRELATION = 1u << 3,  /* classical pickup: noise not white */
    VS_REASON_SATURATION  = 1u << 4,  /* ADC clipping limits entropy */
    VS_REASON_SELFTEST    = 1u << 5,  /* power-on extractor self-test failed */
    VS_REASON_SAMPLE_GAP  = 1u << 6,  /* sampler overran the ADC buffer: samples lost,
                                         startup tests rerun (not latched) */
};

#define VS_HIST_BINS 64

typedef struct vs_status {
    uint32_t state;
    uint32_t reasons;
    uint32_t faults;
    uint32_t demo_enabled;
    uint32_t rt_policy_ok;
    uint32_t stress;
    uint32_t rct_cutoff;
    uint32_t apt_cutoff;
    uint32_t apt_window;
    uint32_t est_window;
    double   h_claim;           /* claimed min-entropy at calibration, bits/sample */
    double   h_model;           /* physical model, last window */
    double   h_mcv;             /* NIST SP 800-90B MCV estimate, last window */
    double   h_clip;            /* saturation bound, last window */
    double   h_used;            /* min of the three, drives extraction */
    double   h_floor;
    double   sigma_tot;         /* measured total noise, normalised units */
    double   sigma_q_est;       /* inferred quantum noise */
    double   sigma_c;           /* calibrated classical noise */
    double   sigma_q_cal;       /* calibrated quantum noise at nominal LO power */
    double   mean;              /* normalised units */
    double   autocorr1;
    double   autocorr_limit;
    double   clip_fraction;
    double   extract_ratio;     /* output bits per raw bit, last block */
    double   out_rate;          /* extracted bytes per second, last window */
    double   period_us;
    double   adc_buffer_us;     /* wake-ups later than this lose samples */
    double   lateness_last_us;
    double   lateness_max_us;   /* worst wake-up lateness, last window */
    double   lateness_max_all_us;
    double   last_gap_us;       /* lateness of the last wake-up that lost samples */
    double   uptime_s;
    uint64_t samples;
    uint64_t windows;
    uint64_t rct_failures;
    uint64_t apt_failures;
    uint64_t bytes_out;
    uint64_t bytes_read;
    uint64_t blocks_dropped;
    uint64_t deadline_misses;   /* wake-ups more than one period late */
    uint64_t sample_gaps;       /* wake-ups late enough to lose samples */
    uint32_t hist[VS_HIST_BINS];
} vs_status_t;

typedef struct vs_engine vs_engine_t;

vs_engine_t *vs_engine_create(const vs_config_t *cfg, const uint8_t *seed, size_t seed_len,
                              uint64_t sim_seed, int demo_enabled);
int  vs_engine_open_replay(vs_engine_t *e, const char *path);
int  vs_engine_start(vs_engine_t *e);
void vs_engine_stop(vs_engine_t *e);
void vs_engine_destroy(vs_engine_t *e);

void vs_engine_get_status(vs_engine_t *e, vs_status_t *st);
const char *vs_state_name(uint32_t state);
void vs_reasons_str(uint32_t reasons, char *buf, size_t len);

/* Demo fault injection. Returns -1 with errno = EPERM if demo mode is off. */
int  vs_engine_set_fault(vs_engine_t *e, unsigned fault, double value);
int  vs_engine_clear_faults(vs_engine_t *e);
int  vs_engine_set_stress(vs_engine_t *e, int on);

/* Clear latched failures and re-run startup tests. */
void vs_engine_reset(vs_engine_t *e);

/* Read up to n random bytes. Waits up to timeout_ms for data.
 * Returns bytes read (> 0), 0 if none available (try again), or -1 with
 * errno = EIO when the source has failed (fail closed). */
ssize_t vs_engine_read(vs_engine_t *e, void *buf, size_t n, int timeout_ms);

/* Read exactly n bytes or fail. Returns 0 on success, -1 with errno set. */
int vs_engine_read_full(vs_engine_t *e, void *buf, size_t n, int timeout_ms);

#endif /* VS_ENGINE_H */
