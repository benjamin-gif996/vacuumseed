/*
 * devctl() interface of the /dev/qrng QNX resource manager.
 * Reading /dev/qrng returns extracted random bytes, or fails with EIO when
 * the entropy source is unhealthy (fail closed).
 * Control commands require the device to be opened for writing (root by default).
 * SPDX-License-Identifier: MIT
 */
#ifndef VS_DEVCTL_H
#define VS_DEVCTL_H

#include <devctl.h>
#include <stdint.h>
#include "vs_engine.h"

typedef struct vs_fault_cmd {
    uint32_t fault;     /* VS_FAULT_* */
    uint32_t reserved;
    double   value;
} vs_fault_cmd_t;

#define VS_DCMD_BASE        0x56
#define DCMD_VS_GET_STATUS  __DIOF(_DCMD_MISC, VS_DCMD_BASE + 0, vs_status_t)
#define DCMD_VS_SET_FAULT   __DIOT(_DCMD_MISC, VS_DCMD_BASE + 1, vs_fault_cmd_t)
#define DCMD_VS_CLEAR       __DION(_DCMD_MISC, VS_DCMD_BASE + 2)
#define DCMD_VS_RESET       __DION(_DCMD_MISC, VS_DCMD_BASE + 3)

#endif /* VS_DEVCTL_H */
