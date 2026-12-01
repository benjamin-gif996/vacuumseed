/* SPDX-License-Identifier: MIT */
#ifndef VS_RESMGR_QNX_H
#define VS_RESMGR_QNX_H

#include "vs_engine.h"

/* Register 'path' (e.g. /dev/qrng) in the QNX pathname space and serve it
 * from a resource manager thread pool. Returns 0 on success. */
int vs_resmgr_start(vs_engine_t *e, const char *path);

#endif /* VS_RESMGR_QNX_H */
