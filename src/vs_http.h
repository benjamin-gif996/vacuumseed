/*
 * Minimal HTTP/1.1 server for the live dashboard and a small JSON API.
 *   GET  /                     dashboard
 *   GET  /api/status           engine status (JSON)
 *   GET  /api/random?bytes=N   N random bytes as hex (503 when failed: fail closed)
 *   POST /api/fault?type=T&value=V   demo only: laser|stuck|saturation|interference
 *   POST /api/repair           demo only: clear faults and reset
 *   POST /api/reset            clear latched failures, rerun startup tests
 *   POST /api/stress?on=0|1    demo only: CPU load at low priority
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_HTTP_H
#define VS_HTTP_H

#include "vs_engine.h"

int vs_http_start(vs_engine_t *e, const char *bind_addr, int port, int prio);

/* Serialise a status as JSON. Returns length, or -1 if buf is too small. */
int vs_status_json(const vs_status_t *st, char *buf, size_t len);

extern const char vs_web_index_html[];

#endif /* VS_HTTP_H */
