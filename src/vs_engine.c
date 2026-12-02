/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE 1
#include "vs_engine.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vs_entropy.h"
#include "vs_health.h"
#include "vs_toeplitz.h"

#define VS_QUEUE_BLOCKS   64
#define VS_POOL_BYTES     (256u * 1024u)
#define VS_MAX_STRESS     8

typedef struct vs_block {
    uint16_t *samples;
    double    h;          /* min-entropy per sample when the block was captured */
    int       tainted;    /* captured while not healthy: never extracted */
} vs_block_t;

struct vs_engine {
    vs_config_t      cfg;
    pthread_mutex_t  lock;
    pthread_cond_t   data_cv;     /* output pool or state changed */
    pthread_cond_t   block_cv;    /* block queue changed */
    volatile int     running;
    pthread_t        sampler;
    pthread_t        extractor;
    pthread_t        stress[VS_MAX_STRESS];
    int              stress_n;
    volatile int     stress_on;

    /* source and requested faults */
    vs_source_t       src;
    vs_fault_params_t faults_req;
    int               faults_dirty;
    int               demo_enabled;
    int               reset_requested;
    unsigned          stall_req_us;  /* demo: one oversleep of the sampler */

    /* sampler-only state */
    vs_health_t       health;
    vs_window_stats_t win;
    uint16_t         *batch;
    unsigned          batch_n;
    uint16_t         *cur;
    unsigned          cur_fill;
    int               cur_tainted;
    int               failed_local;
    double            h_tag;      /* entropy used to tag new blocks */
    struct timespec   win_t0;
    uint64_t          win_bytes0;

    /* block queue (lock) */
    vs_block_t        q[VS_QUEUE_BLOCKS];
    unsigned          q_head, q_tail, q_count;

    /* extractor-only state */
    vs_toeplitz_t     tz;
    uint64_t         *packed;
    uint8_t          *outbuf;
    uint16_t         *xblock;

    /* output pool (lock) */
    uint8_t          *pool;
    size_t            pool_head, pool_tail, pool_count;

    /* published status (lock) */
    vs_status_t       st;
    struct timespec   t0;
};

/* ------------------------------------------------------------------ utils */

static double ts_diff_us(const struct timespec *a, const struct timespec *b)
{
    return (double)(a->tv_sec - b->tv_sec) * 1e6 + (double)(a->tv_nsec - b->tv_nsec) / 1e3;
}

static void ts_add_ns(struct timespec *t, long ns)
{
    t->tv_nsec += ns;
    while (t->tv_nsec >= 1000000000L) {
        t->tv_nsec -= 1000000000L;
        t->tv_sec++;
    }
}

static int set_self_priority(int policy, int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), policy, &sp);
}

const char *vs_state_name(uint32_t state)
{
    switch (state) {
    case VS_STATE_STARTUP:  return "STARTUP";
    case VS_STATE_OK:       return "OK";
    case VS_STATE_DEGRADED: return "DEGRADED";
    case VS_STATE_FAILED:   return "FAILED";
    default:                return "UNKNOWN";
    }
}

void vs_reasons_str(uint32_t r, char *buf, size_t len)
{
    static const struct { uint32_t bit; const char *name; } names[] = {
        { VS_REASON_RCT,         "repetition-count-test" },
        { VS_REASON_APT,         "adaptive-proportion-test" },
        { VS_REASON_LOW_ENTROPY, "low-quantum-entropy" },
        { VS_REASON_CORRELATION, "correlated-noise" },
        { VS_REASON_SATURATION,  "adc-saturation" },
        { VS_REASON_SELFTEST,    "extractor-selftest" },
        { VS_REASON_SAMPLE_GAP,  "sample-gap" },
    };
    size_t used = 0;
    if (len == 0) {
        return;
    }
    buf[0] = '\0';
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (r & names[i].bit) {
            int n = snprintf(buf + used, len - used, "%s%s", used ? "," : "", names[i].name);
            if (n < 0 || (size_t)n >= len - used) {
                break;
            }
            used += (size_t)n;
        }
    }
}

/* ------------------------------------------------------------------ pool (lock held) */

static void pool_flush(vs_engine_t *e)
{
    e->pool_head = e->pool_tail = e->pool_count = 0;
}

static size_t pool_write(vs_engine_t *e, const uint8_t *src, size_t n)
{
    size_t room = VS_POOL_BYTES - e->pool_count;
    if (n > room) {
        n = room;
    }
    for (size_t i = 0; i < n; i++) {
        e->pool[e->pool_tail] = src[i];
        e->pool_tail = (e->pool_tail + 1) % VS_POOL_BYTES;
    }
    e->pool_count += n;
    return n;
}

static size_t pool_read(vs_engine_t *e, uint8_t *dst, size_t n)
{
    if (n > e->pool_count) {
        n = e->pool_count;
    }
    for (size_t i = 0; i < n; i++) {
        dst[i] = e->pool[e->pool_head];
        e->pool[e->pool_head] = 0; /* do not keep delivered randomness around */
        e->pool_head = (e->pool_head + 1) % VS_POOL_BYTES;
    }
    e->pool_count -= n;
    return n;
}

/* Lock held. Enter FAILED and stop all output. */
static void fail_closed(vs_engine_t *e, uint32_t reasons)
{
    e->st.reasons |= reasons;
    if (e->st.state != VS_STATE_FAILED) {
        e->st.state = VS_STATE_FAILED;
    }
    pool_flush(e);
    pthread_cond_broadcast(&e->data_cv);
}

/* ------------------------------------------------------------------ sampler */

/* Discard everything measured so far and run the startup tests again on
 * fresh samples. why: reasons to report while they run (0 or SAMPLE_GAP). */
static void restart_processing(vs_engine_t *e, uint32_t why)
{
    vs_health_restart(&e->health);
    vs_window_reset(&e->win);
    e->cur_fill = 0;
    e->cur_tainted = 0;
    e->failed_local = 0;
    e->h_tag = e->st.h_claim;
    clock_gettime(CLOCK_MONOTONIC, &e->win_t0);
    pthread_mutex_lock(&e->lock);
    if (e->st.reasons & VS_REASON_SELFTEST) {
        e->st.state = VS_STATE_FAILED; /* a failed power-on self-test is permanent */
    } else {
        e->st.state = VS_STATE_STARTUP;
        e->st.reasons = why;
    }
    pool_flush(e);
    for (unsigned i = 0; i < VS_QUEUE_BLOCKS; i++) {
        e->q[i].tainted = 1;
    }
    e->win_bytes0 = e->st.bytes_out;
    pthread_cond_broadcast(&e->data_cv);
    pthread_mutex_unlock(&e->lock);
}

static void push_block(vs_engine_t *e)
{
    pthread_mutex_lock(&e->lock);
    if (e->q_count == VS_QUEUE_BLOCKS) {
        e->st.blocks_dropped++;
    } else {
        vs_block_t *b = &e->q[e->q_tail];
        memcpy(b->samples, e->cur, e->cfg.block_samples * sizeof(uint16_t));
        b->h = e->h_tag;
        b->tainted = e->cur_tainted || e->failed_local ||
                     !(e->st.state == VS_STATE_OK || e->st.state == VS_STATE_DEGRADED);
        e->q_tail = (e->q_tail + 1) % VS_QUEUE_BLOCKS;
        e->q_count++;
        pthread_cond_signal(&e->block_cv);
    }
    pthread_mutex_unlock(&e->lock);
}

static void end_window(vs_engine_t *e)
{
    const vs_config_t *c = &e->cfg;
    const vs_window_stats_t *w = &e->win;
    const double levels = (double)(1u << c->adc_bits);
    const double delta = 2.0 * c->adc_range / levels;

    const double var_codes = vs_window_variance(w);
    /* Sheppard correction for quantisation noise */
    double var = var_codes * delta * delta - delta * delta / 12.0;
    if (var < 0.0) {
        var = 0.0;
    }
    const double sigma_tot = sqrt(var);
    double q2 = var - c->sigma_c * c->sigma_c;
    const double sigma_q_est = q2 > 0.0 ? sqrt(q2) : 0.0;

    const double h_model = vs_hmin_model(sigma_q_est, c->sigma_c, c->e_max_sigmas,
                                         c->adc_range, c->adc_bits);
    const double h_mcv = vs_hmin_mcv(w->counts, w->nbins, w->n);
    const double h_clip = vs_hmin_clipping(w->clip_lo, w->clip_hi, w->n);
    double h_used = h_model;
    if (h_mcv < h_used) {
        h_used = h_mcv;
    }
    if (h_clip < h_used) {
        h_used = h_clip;
    }
    const double rho = vs_window_autocorr1(w);
    const double rho_limit = c->autocorr_sigmas / sqrt((double)w->n);

    uint32_t hist[VS_HIST_BINS];
    const unsigned per = w->nbins / VS_HIST_BINS;
    for (unsigned b = 0; b < VS_HIST_BINS; b++) {
        uint32_t s = 0;
        for (unsigned k = 0; k < per; k++) {
            s += w->counts[b * per + k];
        }
        hist[b] = s;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const double dt = ts_diff_us(&now, &e->win_t0) / 1e6;
    e->win_t0 = now;

    pthread_mutex_lock(&e->lock);
    vs_status_t *st = &e->st;
    st->h_model = h_model;
    st->h_mcv = h_mcv;
    st->h_clip = h_clip;
    st->h_used = h_used;
    st->sigma_tot = sigma_tot;
    st->sigma_q_est = sigma_q_est;
    st->mean = (vs_window_mean(w) + 0.5) * delta - c->adc_range;
    st->autocorr1 = rho;
    st->autocorr_limit = rho_limit;
    st->clip_fraction = (double)(w->clip_lo + w->clip_hi) / (double)w->n;
    memcpy(st->hist, hist, sizeof(hist));
    st->windows++;
    st->out_rate = dt > 0.0 ? (double)(st->bytes_out - e->win_bytes0) / dt : 0.0;
    e->win_bytes0 = st->bytes_out;

    if (st->state != VS_STATE_FAILED) {
        uint32_t why = 0;
        st->reasons &= ~(uint32_t)VS_REASON_SAMPLE_GAP; /* a full window of consecutive samples */
        if (fabs(rho) > rho_limit) {
            why |= VS_REASON_CORRELATION;
        }
        if (h_used < c->h_floor) {
            if (h_clip < c->h_floor) {
                why |= VS_REASON_SATURATION;
            }
            if (h_model < c->h_floor || h_mcv < c->h_floor || !(why & VS_REASON_SATURATION)) {
                why |= VS_REASON_LOW_ENTROPY;
            }
        }
        if (why) {
            fail_closed(e, why);
        } else if (h_used < c->degraded_ratio * st->h_claim) {
            st->state = VS_STATE_DEGRADED;
        } else {
            st->state = VS_STATE_OK;
        }
    }
    e->h_tag = h_used;
    st->lateness_max_us = 0.0; /* new window */
    pthread_cond_broadcast(&e->data_cv);
    pthread_mutex_unlock(&e->lock);
}

static void *sampler_main(void *arg)
{
    vs_engine_t *e = arg;
    const vs_config_t *c = &e->cfg;
    const long period_ns = (long)c->period_us * 1000L;
    int rt = (set_self_priority(SCHED_FIFO, c->prio_sampler) == 0);

    pthread_mutex_lock(&e->lock);
    e->st.rt_policy_ok = (uint32_t)rt;
    pthread_mutex_unlock(&e->lock);

    restart_processing(e, 0);
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);

    while (e->running) {
        ts_add_ns(&next, period_ns);
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR) {
        }
        /* Demo: oversleep once, as a sampler starved of CPU time would */
        const unsigned stall_us = __atomic_exchange_n(&e->stall_req_us, 0u, __ATOMIC_ACQ_REL);
        if (stall_us) {
            struct timespec until = next;
            ts_add_ns(&until, (long)stall_us * 1000L);
            while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR) {
            }
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double late = ts_diff_us(&now, &next);
        if (late < 0.0) {
            late = 0.0;
        }

        int do_reset, gap_restart = 0;
        pthread_mutex_lock(&e->lock);
        if (e->faults_dirty) {
            vs_source_set_faults(&e->src, &e->faults_req);
            e->faults_dirty = 0;
        }
        do_reset = e->reset_requested;
        e->reset_requested = 0;
        e->st.lateness_last_us = late;
        if (late > e->st.lateness_max_us) {
            e->st.lateness_max_us = late;
        }
        if (late > e->st.lateness_max_all_us) {
            e->st.lateness_max_all_us = late;
        }
        if (late > (double)c->period_us) {
            e->st.deadline_misses++;
        }
        /* Woken up later than the ADC buffer can hold: a real ADC has
         * dropped samples, so the continuous health tests and the estimation
         * window no longer see consecutive samples. Run the startup tests
         * again. A gap never clears a latched failure. */
        if (late + (double)c->period_us > (double)c->adc_buffer_us) {
            e->st.sample_gaps++;
            e->st.last_gap_us = late;
            gap_restart = (e->st.state != VS_STATE_FAILED);
        }
        pthread_mutex_unlock(&e->lock);

        if (late > (double)c->period_us) {
            next = now; /* resynchronise, do not burst to catch up */
        }
        if (do_reset) {
            restart_processing(e, 0);
        } else if (gap_restart) {
            restart_processing(e, VS_REASON_SAMPLE_GAP);
        }

        vs_source_read(&e->src, e->batch, e->batch_n);

        unsigned fails = 0;
        for (unsigned i = 0; i < e->batch_n; i++) {
            const uint16_t v = e->batch[i];
            unsigned f = vs_health_feed(&e->health, v);
            if (f) {
                fails |= f;
                e->cur_tainted = 1;
                e->failed_local = 1;
            }
            vs_window_add(&e->win, v);
            e->cur[e->cur_fill++] = v;
            if (e->cur_fill == c->block_samples) {
                push_block(e);
                e->cur_fill = 0;
                e->cur_tainted = 0;
            }
            if (e->win.n >= c->est_window) {
                end_window(e);
                vs_window_reset(&e->win);
            }
        }

        pthread_mutex_lock(&e->lock);
        e->st.samples += e->batch_n;
        e->st.rct_failures = e->health.rct_failures;
        e->st.apt_failures = e->health.apt_failures;
        if (fails) {
            uint32_t why = 0;
            if (fails & VS_HEALTH_RCT_FAIL) {
                why |= VS_REASON_RCT;
            }
            if (fails & VS_HEALTH_APT_FAIL) {
                why |= VS_REASON_APT;
            }
            fail_closed(e, why);
        }
        pthread_mutex_unlock(&e->lock);
    }
    return NULL;
}

/* ------------------------------------------------------------------ extractor */

static void *extractor_main(void *arg)
{
    vs_engine_t *e = arg;
    const vs_config_t *c = &e->cfg;
    const unsigned n_bits = c->block_samples * c->adc_bits;
    (void)set_self_priority(SCHED_FIFO, c->prio_extractor);

    pthread_mutex_lock(&e->lock);
    while (e->running) {
        while (e->running && e->q_count == 0) {
            pthread_cond_wait(&e->block_cv, &e->lock);
        }
        if (!e->running) {
            break;
        }
        vs_block_t *b = &e->q[e->q_head];
        const double h = b->h;
        int ok = !b->tainted &&
                 (e->st.state == VS_STATE_OK || e->st.state == VS_STATE_DEGRADED);
        memcpy(e->xblock, b->samples, c->block_samples * sizeof(uint16_t));
        e->q_head = (e->q_head + 1) % VS_QUEUE_BLOCKS;
        e->q_count--;
        pthread_mutex_unlock(&e->lock);

        long m = 0;
        if (ok) {
            /* Leftover Hash Lemma: m = H_block - 2 log2(1/eps) */
            m = (long)floor((double)c->block_samples * h - 2.0 * (double)c->eps_log2);
            if (m > (long)e->tz.m_max) {
                m = (long)e->tz.m_max;
            }
            m &= ~7L;
            if (m >= 64) {
                vs_pack_samples(e->xblock, c->block_samples, c->adc_bits, e->packed);
                vs_toeplitz_extract(&e->tz, e->packed, (unsigned)m, e->outbuf);
            }
        }
        memset(e->xblock, 0, c->block_samples * sizeof(uint16_t));

        pthread_mutex_lock(&e->lock);
        if (ok && m >= 64 &&
            (e->st.state == VS_STATE_OK || e->st.state == VS_STATE_DEGRADED)) {
            size_t nbytes = (size_t)m / 8;
            pool_write(e, e->outbuf, nbytes);
            e->st.bytes_out += nbytes;
            e->st.extract_ratio = (double)m / (double)n_bits;
            pthread_cond_broadcast(&e->data_cv);
        }
        memset(e->outbuf, 0, (size_t)e->tz.m_max / 8);
    }
    pthread_mutex_unlock(&e->lock);
    return NULL;
}

/* ------------------------------------------------------------------ stress */

static void *stress_main(void *arg)
{
    vs_engine_t *e = arg;
    (void)set_self_priority(SCHED_RR, e->cfg.prio_service > 2 ? e->cfg.prio_service - 2 : 1);
    volatile uint64_t x = 1;
    while (e->stress_on && e->running) {
        for (int i = 0; i < 1000000; i++) {
            x = x * 6364136223846793005ULL + 1;
        }
    }
    return NULL;
}

int vs_engine_set_stress(vs_engine_t *e, int on)
{
    if (!e->demo_enabled) {
        errno = EPERM;
        return -1;
    }
    if (on && !e->stress_on) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (ncpu < 1) {
            ncpu = 1;
        }
        if (ncpu > VS_MAX_STRESS) {
            ncpu = VS_MAX_STRESS;
        }
        e->stress_on = 1;
        e->stress_n = 0;
        for (long i = 0; i < ncpu; i++) {
            if (pthread_create(&e->stress[e->stress_n], NULL, stress_main, e) == 0) {
                e->stress_n++;
            }
        }
    } else if (!on && e->stress_on) {
        e->stress_on = 0;
        for (int i = 0; i < e->stress_n; i++) {
            pthread_join(e->stress[i], NULL);
        }
        e->stress_n = 0;
    }
    pthread_mutex_lock(&e->lock);
    e->st.stress = (uint32_t)e->stress_on;
    pthread_mutex_unlock(&e->lock);
    return 0;
}

/* ------------------------------------------------------------------ API */

vs_engine_t *vs_engine_create(const vs_config_t *cfg, const uint8_t *seed, size_t seed_len,
                              uint64_t sim_seed, int demo_enabled)
{
    const unsigned n_bits = cfg->block_samples * cfg->adc_bits;
    if (n_bits % 64 != 0 || (1u << cfg->adc_bits) % VS_HIST_BINS != 0) {
        errno = EINVAL;
        return NULL;
    }
    vs_engine_t *e = calloc(1, sizeof(*e));
    if (!e) {
        return NULL;
    }
    e->cfg = *cfg;
    e->demo_enabled = demo_enabled;
    pthread_mutex_init(&e->lock, NULL);
    pthread_cond_init(&e->data_cv, NULL);
    pthread_cond_init(&e->block_cv, NULL);
    vs_source_init(&e->src, &e->cfg, sim_seed);
    vs_fault_params_clear(&e->faults_req);

    /* Claimed entropy from the calibrated model, rounded down to 0.1 bit */
    double h_claim = vs_hmin_model(cfg->sigma_q, cfg->sigma_c, cfg->e_max_sigmas,
                                   cfg->adc_range, cfg->adc_bits);
    h_claim = floor(h_claim * 10.0) / 10.0;
    vs_health_init(&e->health, h_claim, cfg->alpha_log2, cfg->apt_window);

    e->batch_n = vs_config_batch(cfg);
    e->batch = calloc(e->batch_n, sizeof(uint16_t));
    e->cur = calloc(cfg->block_samples, sizeof(uint16_t));
    e->xblock = calloc(cfg->block_samples, sizeof(uint16_t));
    e->packed = calloc(n_bits / 64, sizeof(uint64_t));
    e->outbuf = calloc(n_bits / 8, 1);
    e->pool = calloc(VS_POOL_BYTES, 1);
    int ok = e->batch && e->cur && e->xblock && e->packed && e->outbuf && e->pool &&
             vs_window_init(&e->win, cfg->adc_bits) == 0 &&
             vs_toeplitz_init(&e->tz, n_bits, n_bits, seed, seed_len) == 0;
    for (unsigned i = 0; ok && i < VS_QUEUE_BLOCKS; i++) {
        e->q[i].samples = calloc(cfg->block_samples, sizeof(uint16_t));
        ok = e->q[i].samples != NULL;
    }
    if (!ok) {
        vs_engine_destroy(e);
        errno = ENOMEM;
        return NULL;
    }

    vs_status_t *st = &e->st;
    st->state = VS_STATE_STARTUP;
    st->demo_enabled = (uint32_t)demo_enabled;
    st->h_claim = h_claim;
    st->h_floor = cfg->h_floor;
    st->sigma_c = cfg->sigma_c;
    st->sigma_q_cal = cfg->sigma_q;
    st->rct_cutoff = e->health.rct_cutoff;
    st->apt_cutoff = e->health.apt_cutoff;
    st->apt_window = e->health.apt_window;
    st->est_window = cfg->est_window;
    st->period_us = (double)cfg->period_us;
    st->adc_buffer_us = (double)cfg->adc_buffer_us;
    if (vs_toeplitz_selftest() != 0) {
        st->state = VS_STATE_FAILED;
        st->reasons |= VS_REASON_SELFTEST;
    }
    clock_gettime(CLOCK_MONOTONIC, &e->t0);
    return e;
}

int vs_engine_open_replay(vs_engine_t *e, const char *path)
{
    return vs_source_open_replay(&e->src, path);
}

int vs_engine_start(vs_engine_t *e)
{
    e->running = 1;
    if (pthread_create(&e->extractor, NULL, extractor_main, e) != 0) {
        e->running = 0;
        return -1;
    }
    if (pthread_create(&e->sampler, NULL, sampler_main, e) != 0) {
        vs_engine_stop(e);
        return -1;
    }
    return 0;
}

void vs_engine_stop(vs_engine_t *e)
{
    if (!e->running) {
        return;
    }
    if (e->stress_on) {
        e->stress_on = 0;
        for (int i = 0; i < e->stress_n; i++) {
            pthread_join(e->stress[i], NULL);
        }
        e->stress_n = 0;
    }
    pthread_mutex_lock(&e->lock);
    e->running = 0;
    pthread_cond_broadcast(&e->block_cv);
    pthread_cond_broadcast(&e->data_cv);
    pthread_mutex_unlock(&e->lock);
    pthread_join(e->sampler, NULL);
    pthread_join(e->extractor, NULL);
}

void vs_engine_destroy(vs_engine_t *e)
{
    if (!e) {
        return;
    }
    vs_engine_stop(e);
    for (unsigned i = 0; i < VS_QUEUE_BLOCKS; i++) {
        free(e->q[i].samples);
    }
    vs_source_close(&e->src);
    vs_window_free(&e->win);
    vs_toeplitz_free(&e->tz);
    if (e->pool) {
        memset(e->pool, 0, VS_POOL_BYTES);
    }
    free(e->batch);
    free(e->cur);
    free(e->xblock);
    free(e->packed);
    free(e->outbuf);
    free(e->pool);
    pthread_mutex_destroy(&e->lock);
    pthread_cond_destroy(&e->data_cv);
    pthread_cond_destroy(&e->block_cv);
    free(e);
}

void vs_engine_get_status(vs_engine_t *e, vs_status_t *out)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    pthread_mutex_lock(&e->lock);
    *out = e->st;
    out->faults = e->faults_req.mask;
    out->uptime_s = ts_diff_us(&now, &e->t0) / 1e6;
    pthread_mutex_unlock(&e->lock);
}

int vs_engine_set_fault(vs_engine_t *e, unsigned fault, double value)
{
    if (!e->demo_enabled) {
        errno = EPERM;
        return -1;
    }
    pthread_mutex_lock(&e->lock);
    vs_fault_params_t *f = &e->faults_req;
    switch (fault) {
    case VS_FAULT_LASER:
        if (!(value > 0.0 && value <= 1.0)) {
            goto inval;
        }
        f->laser_factor = value;
        break;
    case VS_FAULT_SATURATION:
        if (!(value >= 1.0 && value <= 100.0)) {
            goto inval;
        }
        f->gain_factor = value;
        break;
    case VS_FAULT_INTERFERENCE:
        if (!(value > 0.0 && value <= 10.0)) {
            goto inval;
        }
        f->interference_amp = value;
        break;
    case VS_FAULT_STUCK:
        break;
    case VS_FAULT_STALL:
        if (!(value >= 1.0 && value <= 1000.0)) {
            goto inval;
        }
        __atomic_store_n(&e->stall_req_us, (unsigned)(value * 1000.0), __ATOMIC_RELEASE);
        pthread_mutex_unlock(&e->lock);
        return 0; /* one shot, not a lasting source fault */
    default:
        goto inval;
    }
    f->mask |= fault;
    e->faults_dirty = 1;
    pthread_mutex_unlock(&e->lock);
    return 0;
inval:
    pthread_mutex_unlock(&e->lock);
    errno = EINVAL;
    return -1;
}

int vs_engine_clear_faults(vs_engine_t *e)
{
    if (!e->demo_enabled) {
        errno = EPERM;
        return -1;
    }
    pthread_mutex_lock(&e->lock);
    vs_fault_params_clear(&e->faults_req);
    e->faults_dirty = 1;
    pthread_mutex_unlock(&e->lock);
    return 0;
}

void vs_engine_reset(vs_engine_t *e)
{
    pthread_mutex_lock(&e->lock);
    if (!(e->st.reasons & VS_REASON_SELFTEST)) {
        e->reset_requested = 1;
    }
    pthread_mutex_unlock(&e->lock);
}

static void deadline_after_ms(struct timespec *t, int ms)
{
    clock_gettime(CLOCK_REALTIME, t);
    ts_add_ns(t, (long)ms * 1000000L);
}

ssize_t vs_engine_read(vs_engine_t *e, void *buf, size_t n, int timeout_ms)
{
    struct timespec dl;
    if (timeout_ms > 0) {
        deadline_after_ms(&dl, timeout_ms);
    }
    pthread_mutex_lock(&e->lock);
    while (e->pool_count == 0 && e->st.state != VS_STATE_FAILED && e->running && timeout_ms > 0) {
        if (pthread_cond_timedwait(&e->data_cv, &e->lock, &dl) == ETIMEDOUT) {
            break;
        }
    }
    if (e->st.state == VS_STATE_FAILED) {
        pthread_mutex_unlock(&e->lock);
        errno = EIO;
        return -1;
    }
    size_t k = pool_read(e, buf, n);
    e->st.bytes_read += k;
    pthread_mutex_unlock(&e->lock);
    return (ssize_t)k;
}

int vs_engine_read_full(vs_engine_t *e, void *buf, size_t n, int timeout_ms)
{
    struct timespec t0, now;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    size_t got = 0;
    while (got < n) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        int left = timeout_ms - (int)(ts_diff_us(&now, &t0) / 1000.0);
        if (left <= 0) {
            memset(buf, 0, got);
            errno = EAGAIN;
            return -1;
        }
        ssize_t r = vs_engine_read(e, (uint8_t *)buf + got, n - got, left);
        if (r < 0) {
            memset(buf, 0, got);
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}
