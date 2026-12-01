/*
 * Event log. On QNX the events go to the system logger (slog2), where
 * slog2info shows them next to the rest of the system; elsewhere to stderr.
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_LOG_H
#define VS_LOG_H

enum { VS_LOG_ERROR, VS_LOG_WARNING, VS_LOG_NOTICE, VS_LOG_INFO };

/* Register the log under the given buffer set name. Returns 0 on success. */
int  vs_log_init(const char *name);
void vs_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#endif /* VS_LOG_H */
