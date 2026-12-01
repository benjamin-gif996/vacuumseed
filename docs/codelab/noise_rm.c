/*
 * noise_rm.c: a fail-closed entropy device for QNX 8.0, in one file.
 * Companion code for docs/CODELAB.md.
 *
 *   qcc -Vgcc_ntox86_64 -o noise_rm noise_rm.c      (or -Vgcc_ntoaarch64le)
 *   ./noise_rm &                                     start the driver (as root)
 *   head -c 32 /dev/noise | od -An -tx1              read random bytes
 *   ./noise_rm status                                health status via devctl()
 *   ./noise_rm freeze                                simulate a frozen ADC
 *   head -c 32 /dev/noise                            fails with EIO: fail closed
 *
 * SPDX-License-Identifier: MIT
 */
#define THREAD_POOL_PARAM_T dispatch_context_t
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

/* ---- Step 5: the devctl() protocol, shared by the driver and its clients */
typedef struct {
    uint32_t failed;        /* 1 once the health test has tripped */
    uint32_t rct_cutoff;    /* repetition count test cutoff */
    uint64_t samples;
    uint64_t failures;
} noise_status_t;

#define DCMD_NOISE_STATUS __DIOF(_DCMD_MISC, 0x40, noise_status_t)
#define DCMD_NOISE_FREEZE __DION(_DCMD_MISC, 0x41)

/* ---- Shared state between the sampler thread and the read handlers */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_ready = PTHREAD_COND_INITIALIZER;
static uint8_t         g_pool[4096];
static size_t          g_pool_n;
/* NIST SP 800-90B: cutoff = 1 + ceil(40 / H) for 8 claimed bits per sample
 * and a false positive rate of 2^-40 */
static noise_status_t  g_st = { 0, 6, 0, 0 };
static volatile int    g_frozen;
static iofunc_attr_t   g_attr;

/* ---- Step 2: the "hardware". Replace read_adc() with your ADC driver.
 * xorshift is a stand-in to make the tutorial runnable, NOT an entropy source. */
static uint8_t read_adc(void)
{
    static uint64_t x = 88172645463325252ULL;
    static uint8_t last;
    if (g_frozen) {
        return last;
    }
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    last = (uint8_t)(x >> 32);
    return last;
}

/* ---- Step 2: a periodic real-time sampler running the health test */
static void *sampler(void *arg)
{
    (void)arg;
    struct sched_param sp = { .sched_priority = 40 };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    uint8_t prev = 0;
    uint32_t run = 0;

    for (;;) {
        next.tv_nsec += 1000000; /* 1 ms period, aligned with the default tick */
        if (next.tv_nsec >= 1000000000) {
            next.tv_nsec -= 1000000000;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

        uint8_t batch[256];
        int fail = 0;
        for (int i = 0; i < 256; i++) {
            batch[i] = read_adc();
            run = (batch[i] == prev) ? run + 1 : 1; /* Repetition Count Test */
            prev = batch[i];
            if (run >= g_st.rct_cutoff) {
                fail = 1;
            }
        }

        pthread_mutex_lock(&g_lock);
        g_st.samples += 256;
        if (fail) {
            g_st.failed = 1;        /* latched: fail closed */
            g_st.failures++;
            g_pool_n = 0;           /* drop everything already buffered */
        }
        if (!g_st.failed) {
            size_t room = sizeof(g_pool) - g_pool_n;
            size_t k = room < sizeof(batch) ? room : sizeof(batch);
            memcpy(g_pool + g_pool_n, batch, k);
            g_pool_n += k;
        }
        pthread_cond_broadcast(&g_ready);
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

/* ---- Step 3 and 4: read() handler, fail closed, no dangling buffers */
static int noise_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int nonblock = 0;
    int status = iofunc_read_verify(ctp, msg, ocb, &nonblock);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    uint8_t buf[4096];
    size_t want = _IO_READ_GET_NBYTES(msg);
    if (want > sizeof(buf)) {
        want = sizeof(buf);
    }

    iofunc_attr_unlock(&g_attr); /* never block while holding the attribute lock */
    pthread_mutex_lock(&g_lock);
    while (!g_st.failed && g_pool_n == 0 && !nonblock) {
        pthread_cond_wait(&g_ready, &g_lock);
    }
    const int failed = (int)g_st.failed;
    size_t k = want < g_pool_n ? want : g_pool_n;
    if (!failed) {
        memcpy(buf, g_pool, k);
        memmove(g_pool, g_pool + k, g_pool_n - k);
        g_pool_n -= k;
    }
    pthread_mutex_unlock(&g_lock);
    iofunc_attr_lock(&g_attr);

    if (failed) {
        return EIO;             /* the caller gets an error, never weak bytes */
    }
    if (k == 0) {
        return EAGAIN;
    }
    /* Reply now: buf lives on this stack frame and dies when we return */
    MsgReply(ctp->rcvid, (long)k, buf, k);
    memset(buf, 0, sizeof(buf));
    return _RESMGR_NOREPLY;
}

/* ---- Step 5: devctl() handler */
static int noise_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }
    void *data = _DEVCTL_DATA(msg->i);
    size_t nbytes = 0;
    switch (msg->i.dcmd) {
    case DCMD_NOISE_STATUS:
        pthread_mutex_lock(&g_lock);
        memcpy(data, &g_st, sizeof(g_st));
        pthread_mutex_unlock(&g_lock);
        nbytes = sizeof(g_st);
        break;
    case DCMD_NOISE_FREEZE:
        g_frozen = 1;
        break;
    default:
        return ENOSYS;
    }
    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = (uint32_t)nbytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + nbytes);
}

/* ---- Step 6: a client, in the same binary for convenience */
static int client(const char *cmd)
{
    int fd = open("/dev/noise", O_RDONLY);
    if (fd < 0) {
        perror("/dev/noise");
        return 1;
    }
    int rc;
    if (strcmp(cmd, "freeze") == 0) {
        rc = devctl(fd, DCMD_NOISE_FREEZE, NULL, 0, NULL);
    } else {
        noise_status_t st;
        rc = devctl(fd, DCMD_NOISE_STATUS, &st, sizeof(st), NULL);
        if (rc == EOK) {
            printf("%s: %llu samples tested, %llu failures, cutoff %u\n",
                   st.failed ? "FAILED" : "OK", (unsigned long long)st.samples,
                   (unsigned long long)st.failures, st.rct_cutoff);
        }
    }
    close(fd);
    if (rc != EOK) {
        fprintf(stderr, "devctl: %s\n", strerror(rc));
    }
    return rc == EOK ? 0 : 1;
}

/* ---- Step 1: register /dev/noise and serve it from a thread pool */
int main(int argc, char **argv)
{
    if (argc > 1) {
        return client(argv[1]);
    }
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;

    dispatch_t *dpp = dispatch_create();
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = noise_read;
    io_funcs.devctl = noise_devctl;
    iofunc_attr_init(&g_attr, S_IFCHR | 0444, NULL, NULL);

    if (!dpp || resmgr_attach(dpp, &rattr, "/dev/noise", _FTYPE_ANY, 0,
                              &connect_funcs, &io_funcs, &g_attr) == -1) {
        perror("resmgr_attach (run as root)");
        return 1;
    }

    pthread_t th;
    pthread_create(&th, NULL, sampler, NULL);

    thread_pool_attr_t pa;
    memset(&pa, 0, sizeof(pa));
    pa.handle = dpp;
    pa.context_alloc = dispatch_context_alloc;
    pa.block_func = dispatch_block;
    pa.unblock_func = dispatch_unblock;
    pa.handler_func = dispatch_handler;
    pa.context_free = dispatch_context_free;
    pa.lo_water = 2;
    pa.increment = 1;
    pa.hi_water = 4;
    pa.maximum = 8;
    thread_pool_t *tp = thread_pool_create(&pa, POOL_FLAG_EXIT_SELF);
    if (!tp) {
        perror("thread_pool_create");
        return 1;
    }
    thread_pool_start(tp); /* does not return: the main thread joins the pool */
    return 0;
}
