/*
 * qrngctl: command line client for /dev/qrng (QNX).
 *   qrngctl status
 *   qrngctl state         (one line: state, reasons, entropy, sample gaps)
 *   qrngctl read [bytes]
 *   qrngctl fault laser|saturation|interference VALUE
 *   qrngctl fault stuck
 *   qrngctl fault stall MS (the sampler oversleeps once)
 *   qrngctl repair        (clear faults and reset)
 *   qrngctl reset
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/vs_devctl.h"
#include "../src/vs_engine.h"

static const char *dev_path(void)
{
    const char *p = getenv("QRNG_DEVICE");
    return p ? p : "/dev/qrng";
}

static const char *state_name(uint32_t s)
{
    static const char *n[] = { "STARTUP", "OK", "DEGRADED", "FAILED" };
    return s < 4 ? n[s] : "UNKNOWN";
}

/* Same names as vs_reasons_str() in src/vs_engine.c */
static void reason_names(uint32_t r, char *buf, size_t len)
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

static int get_status(vs_status_t *st)
{
    int fd = open(dev_path(), O_RDONLY);
    if (fd < 0) {
        perror(dev_path());
        return -1;
    }
    int rc = devctl(fd, DCMD_VS_GET_STATUS, st, sizeof(*st), NULL);
    close(fd);
    if (rc != EOK) {
        fprintf(stderr, "devctl: %s\n", strerror(rc));
        return -1;
    }
    return 0;
}

/* One line that fits an 80-column console */
static int cmd_state(void)
{
    vs_status_t st;
    if (get_status(&st) != 0) {
        return 1;
    }
    char why[160];
    reason_names(st.reasons, why, sizeof(why));
    printf("state %s%s%s | model %.2f, NIST %.2f bit/sample | gaps %llu\n",
           state_name(st.state), st.reasons ? ": " : "", why,
           st.h_model, st.h_mcv, (unsigned long long)st.sample_gaps);
    return 0;
}

static int cmd_status(void)
{
    vs_status_t st;
    if (get_status(&st) != 0) {
        return 1;
    }
    printf("state            %s (reasons 0x%x, faults 0x%x)\n", state_name(st.state), st.reasons, st.faults);
    printf("min-entropy      model %.2f | NIST MCV %.2f | clipping %.2f -> used %.2f bits/sample\n",
           st.h_model, st.h_mcv, st.h_clip, st.h_used);
    printf("noise            total %.4f, quantum %.4f, classical %.4f (normalised)\n",
           st.sigma_tot, st.sigma_q_est, st.sigma_c);
    printf("whiteness        rho1 %.4f (limit %.4f)\n", st.autocorr1, st.autocorr_limit);
    printf("health tests     RCT cutoff %u, APT cutoff %u/%u, failures %llu/%llu\n",
           st.rct_cutoff, st.apt_cutoff, st.apt_window,
           (unsigned long long)st.rct_failures, (unsigned long long)st.apt_failures);
    printf("output           %.1f kB/s, ratio %.3f, %llu bytes produced\n",
           st.out_rate / 1000.0, st.extract_ratio, (unsigned long long)st.bytes_out);
    printf("real time        period %.0f us, lateness max %.1f us (all time %.1f), misses %llu, rt %s\n",
           st.period_us, st.lateness_max_us, st.lateness_max_all_us,
           (unsigned long long)st.deadline_misses, st.rt_policy_ok ? "yes" : "no");
    printf("continuity       ADC buffer %.0f ms, sample gaps %llu",
           st.adc_buffer_us / 1000.0, (unsigned long long)st.sample_gaps);
    if (st.sample_gaps) {
        printf(" (last: sampler %.1f ms late)", st.last_gap_us / 1000.0);
    }
    printf("\n");
    return 0;
}

static int cmd_read(long n)
{
    int fd = open(dev_path(), O_RDONLY);
    if (fd < 0) {
        perror(dev_path());
        return 1;
    }
    unsigned char buf[4096];
    if (n < 1 || n > (long)sizeof(buf)) {
        n = 32;
    }
    long got = 0;
    while (got < n) {
        ssize_t r = read(fd, buf + got, (size_t)(n - got));
        if (r < 0) {
            fprintf(stderr, "read: %s%s\n", strerror(errno),
                    errno == EIO ? " (entropy source failed: fail closed)" : "");
            close(fd);
            return 1;
        }
        got += r;
    }
    close(fd);
    for (long i = 0; i < n; i++) {
        printf("%02x", buf[i]);
    }
    printf("\n");
    memset(buf, 0, sizeof(buf));
    return 0;
}

static int control(int dcmd, void *data, size_t len)
{
    int fd = open(dev_path(), O_RDWR);
    if (fd < 0) {
        perror(dev_path());
        return 1;
    }
    int rc = devctl(fd, dcmd, data, len, NULL);
    close(fd);
    if (rc != EOK) {
        fprintf(stderr, "devctl: %s%s\n", strerror(rc),
                rc == EPERM ? " (start qrngd with -D and run as root)" : "");
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        return cmd_status();
    }
    if (strcmp(argv[1], "state") == 0) {
        return cmd_state();
    }
    if (strcmp(argv[1], "read") == 0) {
        return cmd_read(argc > 2 ? strtol(argv[2], NULL, 10) : 32);
    }
    if (strcmp(argv[1], "reset") == 0) {
        return control(DCMD_VS_RESET, NULL, 0);
    }
    if (strcmp(argv[1], "repair") == 0) {
        int rc = control(DCMD_VS_CLEAR, NULL, 0);
        return rc ? rc : control(DCMD_VS_RESET, NULL, 0);
    }
    if (strcmp(argv[1], "fault") == 0 && argc > 2) {
        vs_fault_cmd_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.value = argc > 3 ? strtod(argv[3], NULL) : 0.0;
        if (strcmp(argv[2], "laser") == 0) {
            cmd.fault = VS_FAULT_LASER;
        } else if (strcmp(argv[2], "stuck") == 0) {
            cmd.fault = VS_FAULT_STUCK;
        } else if (strcmp(argv[2], "saturation") == 0) {
            cmd.fault = VS_FAULT_SATURATION;
        } else if (strcmp(argv[2], "interference") == 0) {
            cmd.fault = VS_FAULT_INTERFERENCE;
        } else if (strcmp(argv[2], "stall") == 0) {
            cmd.fault = VS_FAULT_STALL;
        } else {
            fprintf(stderr, "unknown fault %s\n", argv[2]);
            return 2;
        }
        return control(DCMD_VS_SET_FAULT, &cmd, sizeof(cmd));
    }
    fprintf(stderr, "usage: qrngctl status|state|read [n]|fault TYPE [value]|repair|reset\n");
    return 2;
}
