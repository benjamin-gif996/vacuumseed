/*
 * qrngd: VacuumSeed entropy daemon.
 * On QNX it serves /dev/qrng (resource manager); on every platform it can
 * serve the live dashboard and JSON API over HTTP.
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE 1
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vs_config.h"
#include "vs_engine.h"
#include "vs_http.h"
#include "vs_log.h"
#include "vs_seed.h"
#include "vs_toeplitz.h"
#ifdef __QNX__
#include "vs_resmgr_qnx.h"
#endif

/* Low-priority watcher: records every state change in the event log
 * (slog2 on QNX), so an operator can see when and why output stopped. */
static void *monitor_main(void *arg)
{
    vs_engine_t *e = arg;
    uint32_t last_state = UINT32_MAX, last_reasons = 0;
    const struct timespec tick = { 0, 100 * 1000000L };
    for (;;) {
        vs_status_t st;
        vs_engine_get_status(e, &st);
        if (st.state != last_state || st.reasons != last_reasons) {
            char why[256];
            vs_reasons_str(st.reasons, why, sizeof(why));
            char gap[96] = "";
            if (st.reasons & VS_REASON_SAMPLE_GAP) {
                snprintf(gap, sizeof(gap), " (sampler %.1f ms late, ADC buffer %.0f ms)",
                         st.last_gap_us / 1000.0, st.adc_buffer_us / 1000.0);
            }
            vs_log(st.state == VS_STATE_FAILED ? VS_LOG_ERROR
                   : st.state == VS_STATE_DEGRADED || gap[0] ? VS_LOG_WARNING : VS_LOG_NOTICE,
                   "state %s -> %s%s%s%s, min-entropy model %.2f, NIST %.2f, used %.2f bits/sample",
                   last_state == UINT32_MAX ? "none" : vs_state_name(last_state),
                   vs_state_name(st.state), st.reasons ? ": " : "", st.reasons ? why : "", gap,
                   st.h_model, st.h_mcv, st.h_used);
            last_state = st.state;
            last_reasons = st.reasons;
        }
        nanosleep(&tick, NULL);
    }
    return NULL;
}

/* Optional: stir extracted bytes into the operating system's random pool,
 * so every consumer of /dev/random benefits. Nothing is written while the
 * source is failed: the engine refuses to hand out bytes. */
static int g_feed_secs;

static void *feeder_main(void *arg)
{
    vs_engine_t *e = arg;
    int last = -1;                          /* -1 unknown, 0 refused, 1 accepted */
    uint8_t buf[32];
    const struct timespec period = { g_feed_secs, 0 };
    for (;;) {
        nanosleep(&period, NULL);
        if (vs_engine_read_full(e, buf, sizeof(buf), 1000) != 0) {
            continue;                       /* failed or not ready: feed nothing */
        }
        FILE *f = fopen("/dev/random", "wb");
        int ok = f && fwrite(buf, 1, sizeof(buf), f) == sizeof(buf);
        if (f && fclose(f) != 0) {
            ok = 0;
        }
        memset(buf, 0, sizeof(buf));
        if (ok != last) {
            if (ok) {
                vs_log(VS_LOG_NOTICE, "feeding /dev/random with %zu bytes every %d s", sizeof(buf), g_feed_secs);
            } else {
                vs_log(VS_LOG_WARNING, "cannot write to /dev/random: %s", strerror(errno));
            }
            last = ok;
        }
    }
    return NULL;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
        "usage: %s [options]\n"
        "  -p port      HTTP dashboard and API port (default 8080, 0 = off)\n"
        "  -a addr      HTTP bind address (default 127.0.0.1; 0.0.0.0 to reach it from the host)\n"
        "  -D           enable demo fault injection (never in production)\n"
        "  -s file      extractor seed file, created on first run (default: ephemeral)\n"
        "  -r file      replay recorded raw samples (uint16 LE) instead of the simulator\n"
#ifdef __QNX__
        "  -d path      device path (default /dev/qrng, empty to disable)\n"
#endif
        "  -u uid       drop to this user id after setup\n"
        "  -f secs      stir 32 extracted bytes into /dev/random every secs seconds\n"
        "  -B ms        ADC buffer depth (default 16): a sampler wake-up later than this\n"
        "               loses samples and reruns the startup tests\n"
        "  -h           this help\n", argv0);
}

int main(int argc, char **argv)
{
    int port = 8080;
    const char *addr = "127.0.0.1";
    const char *seed_path = NULL;
    const char *replay = NULL;
    const char *dev = "/dev/qrng";
    int demo = 0;
    long drop_uid = -1;
    long buffer_ms = -1;
    int opt;

    while ((opt = getopt(argc, argv, "p:a:Ds:r:d:u:f:B:h")) != -1) {
        switch (opt) {
        case 'p': port = atoi(optarg); break;
        case 'a': addr = optarg; break;
        case 'D': demo = 1; break;
        case 's': seed_path = optarg; break;
        case 'r': replay = optarg; break;
        case 'd': dev = optarg; break;
        case 'u': drop_uid = strtol(optarg, NULL, 10); break;
        case 'f': g_feed_secs = (int)strtol(optarg, NULL, 10); break;
        case 'B': buffer_ms = strtol(optarg, NULL, 10); break;
        default: usage(argv[0]); return opt == 'h' ? 0 : 2;
        }
    }

    /* Signals are handled synchronously by the main thread only */
    sigset_t sigs;
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &sigs, NULL);
    signal(SIGPIPE, SIG_IGN);

    vs_config_t cfg;
    vs_config_defaults(&cfg);
    if (buffer_ms >= 0) {
        if (buffer_ms * 1000 < 2L * (long)cfg.period_us || buffer_ms > 60000) {
            fprintf(stderr, "qrngd: -B must be between %u and 60000 ms\n", 2 * cfg.period_us / 1000);
            return 2;
        }
        cfg.adc_buffer_us = (unsigned)(buffer_ms * 1000);
    }
    const unsigned n_bits = cfg.block_samples * cfg.adc_bits;
    const size_t seed_len = vs_toeplitz_seed_bytes(n_bits, n_bits);
    uint8_t *seed = malloc(seed_len);
    int created = 0;
    if (!seed || vs_seed_load_or_create(seed_path, seed, seed_len, &created) != 0) {
        fprintf(stderr, "qrngd: cannot load or create the extractor seed: %s\n", strerror(errno));
        return 1;
    }
    if (!seed_path) {
        fprintf(stderr, "qrngd: warning: ephemeral extractor seed (use -s to provision one)\n");
    } else if (created) {
        fprintf(stderr, "qrngd: provisioned a new extractor seed in %s\n", seed_path);
    }

    uint64_t sim_seed = 0;
    if (vs_seed_load_or_create(NULL, (uint8_t *)&sim_seed, sizeof(sim_seed), NULL) != 0) {
        sim_seed = (uint64_t)time(NULL);
    }
    vs_engine_t *e = vs_engine_create(&cfg, seed, seed_len, sim_seed, demo);
    memset(seed, 0, seed_len);
    free(seed);
    if (!e) {
        fprintf(stderr, "qrngd: engine creation failed: %s\n", strerror(errno));
        return 1;
    }
    if (replay && vs_engine_open_replay(e, replay) != 0) {
        fprintf(stderr, "qrngd: cannot open replay file %s\n", replay);
        return 1;
    }
    if (vs_engine_start(e) != 0) {
        fprintf(stderr, "qrngd: cannot start engine threads\n");
        return 1;
    }

#ifdef __QNX__
    if (dev && dev[0]) {
        if (vs_resmgr_start(e, dev) != 0) {
            fprintf(stderr, "qrngd: cannot attach %s: %s (run as root)\n", dev, strerror(errno));
            vs_engine_destroy(e);
            return 1;
        }
        printf("qrngd: serving %s\n", dev);
    }
#else
    (void)dev;
#endif
    if (port > 0) {
        if (vs_http_start(e, addr, port, cfg.prio_service) != 0) {
            fprintf(stderr, "qrngd: cannot listen on %s:%d: %s\n", addr, port, strerror(errno));
            vs_engine_destroy(e);
            return 1;
        }
        printf("qrngd: dashboard on http://%s:%d/\n", addr, port);
    }
    if (drop_uid >= 0) {
        if (setgid((gid_t)drop_uid) != 0 || setuid((uid_t)drop_uid) != 0) {
            fprintf(stderr, "qrngd: cannot drop privileges: %s\n", strerror(errno));
            vs_engine_destroy(e);
            return 1;
        }
    }

    vs_status_t st;
    vs_engine_get_status(e, &st);
    printf("qrngd: claimed min-entropy %.1f bits/sample, RCT cutoff %u, APT cutoff %u/%u, "
           "fail-closed floor %.1f bits/sample, ADC buffer %.0f ms%s\n",
           st.h_claim, st.rct_cutoff, st.apt_cutoff, st.apt_window, st.h_floor,
           st.adc_buffer_us / 1000.0, demo ? ", DEMO fault injection ENABLED" : "");
    fflush(stdout);

    vs_log_init("vacuumseed");
    pthread_t mon;
    if (pthread_create(&mon, NULL, monitor_main, e) != 0) {
        fprintf(stderr, "qrngd: warning: no state monitor\n");
    }
    if (g_feed_secs > 0) {
        pthread_t feeder;
        if (pthread_create(&feeder, NULL, feeder_main, e) != 0) {
            fprintf(stderr, "qrngd: warning: cannot start the /dev/random feeder\n");
        }
    }

    int sig = 0;
    sigwait(&sigs, &sig);
    printf("qrngd: signal %d, shutting down\n", sig);
    vs_engine_destroy(e);
    return 0;
}
