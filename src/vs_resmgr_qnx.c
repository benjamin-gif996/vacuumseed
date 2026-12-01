/*
 * QNX 8.0 resource manager exposing the entropy engine as /dev/qrng.
 *
 *   read()   extracted random bytes; blocks up to 2 s while starting up;
 *            EIO once the source has failed (fail closed); EAGAIN with O_NONBLOCK.
 *   devctl() DCMD_VS_GET_STATUS, and with write access DCMD_VS_SET_FAULT,
 *            DCMD_VS_CLEAR, DCMD_VS_RESET (see vs_devctl.h).
 *
 * The driver is an ordinary user-space process: if it crashes, the kernel
 * and every other process keep running, and it can simply be restarted.
 * SPDX-License-Identifier: MIT
 */
#define THREAD_POOL_PARAM_T dispatch_context_t
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/stat.h>

#include "vs_devctl.h"
#include "vs_engine.h"
#include "vs_resmgr_qnx.h"

#define VS_READ_MAX 4096

static vs_engine_t            *g_engine;
static resmgr_connect_funcs_t  g_connect_funcs;
static resmgr_io_funcs_t       g_io_funcs;
static iofunc_attr_t           g_attr;

static int vs_io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int nonblock = 0;
    int status = iofunc_read_verify(ctp, msg, ocb, &nonblock);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes == 0) {
        MsgReply(ctp->rcvid, 0, NULL, 0);
        return _RESMGR_NOREPLY;
    }
    if (nbytes > VS_READ_MAX) {
        nbytes = VS_READ_MAX;
    }

    uint8_t buf[VS_READ_MAX];
    /* Never hold the attribute lock while waiting for entropy */
    iofunc_attr_unlock(&g_attr);
    ssize_t r = vs_engine_read(g_engine, buf, nbytes, nonblock ? 0 : 2000);
    iofunc_attr_lock(&g_attr);

    if (r < 0) {
        return EIO;     /* fail closed */
    }
    if (r == 0) {
        return EAGAIN;  /* still starting up, or drained */
    }
    ((iofunc_ocb_t *)ocb)->attr->flags |= IOFUNC_ATTR_ATIME;
    /* Reply from our own buffer, then wipe it */
    MsgReply(ctp->rcvid, (long)r, buf, (size_t)r);
    memset(buf, 0, sizeof(buf));
    return _RESMGR_NOREPLY;
}

static int vs_io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    (void)ctp;
    (void)msg;
    (void)ocb;
    return ENOSYS;
}

static int vs_io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }
    void *data = _DEVCTL_DATA(msg->i);
    size_t nbytes = 0;
    const int writable = (((iofunc_ocb_t *)ocb)->ioflag & _IO_FLAG_WR) != 0;

    switch (msg->i.dcmd) {
    case DCMD_VS_GET_STATUS: {
        vs_status_t st;
        vs_engine_get_status(g_engine, &st);
        memcpy(data, &st, sizeof(st));
        nbytes = sizeof(st);
        break;
    }
    case DCMD_VS_SET_FAULT: {
        if (!writable) {
            return EPERM;
        }
        const vs_fault_cmd_t *cmd = data;
        if (vs_engine_set_fault(g_engine, cmd->fault, cmd->value) != 0) {
            return errno;
        }
        break;
    }
    case DCMD_VS_CLEAR:
        if (!writable) {
            return EPERM;
        }
        if (vs_engine_clear_faults(g_engine) != 0) {
            return errno;
        }
        break;
    case DCMD_VS_RESET:
        if (!writable) {
            return EPERM;
        }
        vs_engine_reset(g_engine);
        break;
    default:
        return ENOSYS;
    }
    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.ret_val = 0;
    msg->o.nbytes = (uint32_t)nbytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + nbytes);
}

int vs_resmgr_start(vs_engine_t *e, const char *path)
{
    g_engine = e;
    dispatch_t *dpp = dispatch_create();
    if (!dpp) {
        return -1;
    }
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 4096;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &g_connect_funcs, _RESMGR_IO_NFUNCS, &g_io_funcs);
    g_io_funcs.read = vs_io_read;
    g_io_funcs.write = vs_io_write;
    g_io_funcs.devctl = vs_io_devctl;
    /* world readable entropy, control reserved to the owner (root) */
    iofunc_attr_init(&g_attr, S_IFCHR | 0644, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0,
                      &g_connect_funcs, &g_io_funcs, &g_attr) == -1) {
        return -1;
    }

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
    thread_pool_t *tp = thread_pool_create(&pa, 0);
    if (!tp) {
        return -1;
    }
    if (thread_pool_start(tp) != EOK) {
        return -1;
    }
    return 0;
}
