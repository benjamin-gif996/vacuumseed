/*
 * Event log: slog2 on QNX, stderr elsewhere.
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vs_log.h"

#ifdef __QNX__
#include <sys/slog2.h>

static slog2_buffer_t g_buf;
static int            g_ok;

int vs_log_init(const char *name)
{
    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.buffer_set_name = name;
    cfg.num_buffers = 1;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "events";
    cfg.buffer_config[0].num_pages = 4;
    g_ok = (slog2_register(&cfg, &g_buf, 0) == 0);
    return g_ok ? 0 : -1;
}

static uint8_t severity(int level)
{
    switch (level) {
    case VS_LOG_ERROR:   return SLOG2_ERROR;
    case VS_LOG_WARNING: return SLOG2_WARNING;
    case VS_LOG_NOTICE:  return SLOG2_NOTICE;
    default:             return SLOG2_INFO;
    }
}
#else
int vs_log_init(const char *name)
{
    (void)name;
    return 0;
}
#endif

void vs_log(int level, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
#ifdef __QNX__
    if (g_ok) {
        slog2c(g_buf, 0, severity(level), msg);
    }
#else
    (void)level;
#endif
    fprintf(stderr, "qrngd: %s\n", msg);
}
