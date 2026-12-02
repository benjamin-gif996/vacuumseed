# Codelab: serve a hardware entropy source as a fail-closed device on QNX 8.0

**Time:** about 45 minutes. **You will need:** QNX SDP 8.0 (free non-commercial
licence through QNX Everywhere), a QNX 8.0 target (a virtual machine created
with `mkqnximage`, or a Raspberry Pi 5), and basic C.

Random numbers protect every key a connected device generates. If the noise
source behind them degrades, the worst outcome is not an error: it is a device
that keeps handing out predictable keys. In this codelab you write a QNX
resource manager that exposes a noise source as `/dev/noise`, tests every
sample, and **fails closed**: once a health test trips, every `read()` returns
`EIO` instead of data.

You will learn how to:

1. register a path in the QNX pathname space with `resmgr_attach()`;
2. sample a source on a strict period with a real-time thread;
3. answer `read()` safely with `MsgReply()`;
4. return an error instead of data when the source is unhealthy;
5. add a `devctl()` diagnostic interface;
6. serve several clients at once with a thread pool.

The complete program is [`codelab/noise_rm.c`](codelab/noise_rm.c), about 250
lines. Each step below points at the part of the file it explains.

## Step 1: register /dev/noise

On QNX, a driver is an ordinary process that takes ownership of a path. The
kernel routes every `open()`, `read()` or `devctl()` on that path to the process
as a message. If the driver crashes, the kernel and every other process keep
running.

```c
dispatch_t *dpp = dispatch_create();
iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
io_funcs.read = noise_read;            /* our handlers replace the defaults */
io_funcs.devctl = noise_devctl;
iofunc_attr_init(&g_attr, S_IFCHR | 0444, NULL, NULL);   /* a read-only character device */
resmgr_attach(dpp, &rattr, "/dev/noise", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &g_attr);
```

`iofunc_func_init()` fills both tables with POSIX-correct defaults, so `open`,
`close`, `stat` and permissions work without any code from you. You only
override what makes your device special.

`resmgr_attach()` needs the right to modify the pathname space, so run the
driver as root.

## Step 2: sample on time, test every sample

A hardware noise source usually delivers samples through a buffer that must be
drained on time. Late reads mean lost samples, and lost samples break the
continuity that health tests rely on. QNX gives you strict priority scheduling
to guarantee that cadence:

```c
struct sched_param sp = { .sched_priority = 40 };
pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
...
next.tv_nsec += 1000000;                                  /* 1 ms period */
clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
```

Two details matter:

- **Absolute deadlines** (`TIMER_ABSTIME`) do not drift. A relative sleep would
  add the processing time to every period.
- **Align the period with the system tick** (1 ms by default). Timers expire on
  tick boundaries, so a 1 ms or 2 ms period wakes up consistently.

Every sample goes through the **Repetition Count Test** of NIST SP 800-90B: if
the same value repeats too many times in a row, the source is assumed stuck.
The cutoff is `1 + ceil(-log2(alpha) / H)`, where `H` is the claimed
min-entropy per sample and `alpha` the accepted false-positive rate. With 8
claimed bits per byte and `alpha = 2^-40`, the cutoff is 6.

Replace `read_adc()` with your hardware. The xorshift generator in the file
only makes the tutorial runnable: it is not an entropy source.

## Step 3: answer read() without dangling buffers

The handler receives the client's request, checks it with
`iofunc_read_verify()`, and replies. A common bug is to point the reply at a
local buffer and return `_RESMGR_NPARTS(1)`: the resource manager library
sends the reply after your function returns, when that stack buffer no longer
exists. Reply yourself instead, then wipe the buffer:

```c
MsgReply(ctp->rcvid, (long)k, buf, k);   /* status = number of bytes read */
memset(buf, 0, sizeof(buf));
return _RESMGR_NOREPLY;
```

Random bytes are secrets. Wiping every copy you made is part of the job.

## Step 4: fail closed

When the health test trips, the sampler latches `failed`, drops everything it
had buffered, and stops adding data. The read handler then refuses to serve:

```c
if (failed) {
    return EIO;     /* the caller gets an error, never weak bytes */
}
```

Returning an errno from a handler makes the library reply with that error, so
the client's `read()` fails with `errno == EIO`. An application that checks the
return value of `read()` cannot end up with a weak key.

The failure is latched on purpose: a source that was stuck once must be
inspected before it is trusted again.

## Step 5: add diagnostics with devctl()

`devctl()` is the QNX way to send typed commands to a driver. Define each
command with the macros from `<devctl.h>`; they encode the direction and the
size of the data:

```c
#define DCMD_NOISE_STATUS __DIOF(_DCMD_MISC, 0x40, noise_status_t)  /* driver to client */
#define DCMD_NOISE_FREEZE __DION(_DCMD_MISC, 0x41)                  /* no data */
```

The handler lets `iofunc_devctl_default()` deal with the standard commands
first, then handles its own and replies with the header followed by the data:

```c
memcpy(_DEVCTL_DATA(msg->i), &g_st, sizeof(g_st));
msg->o.nbytes = sizeof(g_st);
return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(g_st));
```

On the client side, one call does it:

```c
devctl(fd, DCMD_NOISE_STATUS, &st, sizeof(st), NULL);
```

## Step 6: serve many clients with a thread pool

A single dispatch loop would serve one client at a time, and a slow reader
would block everyone. A thread pool keeps a few threads ready to receive
messages:

```c
pa.lo_water = 2; pa.hi_water = 4; pa.maximum = 8;
thread_pool_t *tp = thread_pool_create(&pa, POOL_FLAG_EXIT_SELF);
thread_pool_start(tp);   /* does not return: main joins the pool */
```

One rule comes with it: the library locks the device's attribute structure
while a handler runs. Never wait for data while holding that lock, or every
other client of `/dev/noise` waits too:

```c
iofunc_attr_unlock(&g_attr);
/* ... wait for samples on your own mutex and condition variable ... */
iofunc_attr_lock(&g_attr);
```

## Step 7: build, run, break it

On the host, with the SDP environment loaded (`qnxsdp-env.bat` on Windows,
`source qnxsdp-env.sh` on Linux):

```sh
qcc -Vgcc_ntox86_64 -o noise_rm noise_rm.c       # -Vgcc_ntoaarch64le for a Raspberry Pi 5
```

Copy `noise_rm` to the target, then as root:

```sh
./noise_rm &
ls -l /dev/noise                     # a character device owned by your driver
head -c 32 /dev/noise | od -An -tx1  # 32 bytes
./noise_rm status                    # OK: ... samples tested, 0 failures, cutoff 6
./noise_rm freeze                    # simulate a frozen ADC
head -c 32 /dev/noise                # head: /dev/noise: Input/output error
./noise_rm status                    # FAILED: ... samples tested, N failures, cutoff 6
```

This is the output of those commands on QNX 8.0 (x86_64, an image built with
`mkqnximage`), copied from the boot check log of the VacuumSeed repository:

```text
cr--r--r--  1 root root 0,   1 2026-12-01 23:54 /dev/noise
 75 57 7a f8 13 34 cd 5e ae f0 e9 99 e4 1c 88 b5
 f2 13 b0 0c 57 fc 74 f2 81 71 52 34 26 7a 56 53
OK: 572672 samples tested, 0 failures, cutoff 6
head: /dev/noise: Input/output error
FAILED: 881664 samples tested, 1162 failures, cutoff 6
```

The failure count keeps growing after the freeze because the sampler keeps
testing the frozen source; the driver stays failed until it is restarted.

You now have a driver that cannot silently hand out bytes from a broken source.

## Going further

- Add the **Adaptive Proportion Test** of SP 800-90B, which catches a source
  that favours one value without repeating it.
- Do not hand raw samples to applications: estimate their min-entropy and pass
  them through a **randomness extractor** first.
- Restrict control commands to callers that opened the device for writing by
  checking `ocb->ioflag & _IO_FLAG_WR` in the devctl handler.

[VacuumSeed](../README.md) does all three, and adds a physical min-entropy model
that tells quantum noise from classical noise, which no statistical test can do.
