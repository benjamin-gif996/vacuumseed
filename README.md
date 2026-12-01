# VacuumSeed

Health-tested, quantum-grade randomness for QNX 8.0, served as `/dev/qrng`.
VacuumSeed checks its entropy source against physics every 2 ms, and when the
physics breaks it stops issuing random numbers instead of silently issuing weak keys.

![Dashboard](docs/dashboard.png)

## The problem

Vehicles, medical devices and industrial controllers generate secret keys all the
time: V2X certificates, TLS sessions for over-the-air updates, secure boot,
and soon post-quantum key pairs. Every one of those keys is only as good as the
random numbers behind it. Embedded systems are known to boot with too little
entropy, and a hardware noise source can degrade without anyone noticing:
a weak laser, a frozen ADC, mains pickup, a saturated amplifier.

The usual defence is a set of statistical health tests. They are necessary, but
they cannot tell quantum noise from classical noise: classical electronic noise
looks perfectly random to a statistical test, yet an attacker who can model it
can predict it.

## What VacuumSeed does

VacuumSeed models a quantum random number generator based on balanced homodyne
detection of the vacuum, the physical setup used by many QRNGs, and runs the
complete chain a certifiable entropy service needs, in real time, on QNX:

1. **Raw source.** ADC samples of the measured vacuum quadrature: quantum shot
   noise plus classical electronic noise. In this repository the front end is
   simulated, with injectable physical faults, and recorded data can be
   replayed with `-r`.
2. **NIST SP 800-90B continuous health tests** on every raw sample: the
   Repetition Count Test and the Adaptive Proportion Test, with cutoffs derived
   from the claimed entropy and a false-positive rate of 2^-40 for 24/7 use.
3. **Three independent min-entropy estimates** on every window of 65,536 samples:
   - the **physical model**: conditional min-entropy given the classical noise,
     the quantity that actually matters to an adversary;
   - the **NIST SP 800-90B Most Common Value estimate**, model free;
   - a **saturation bound** from clipped samples.

   The smallest one drives extraction. A whiteness check (lag-1
   autocorrelation) catches classical pickup that would otherwise inflate the
   estimate.
4. **Toeplitz hashing extractor** (two-universal, Leftover Hash Lemma): each
   block of 512 samples yields `512 x H_min - 128` bits, so the output is
   within 2^-64 of uniform. The output rate adapts to the measured entropy.
5. **Fail closed.** Any health-test failure, entropy below the floor, or
   correlated noise latches the service into `FAILED`. Reads of `/dev/qrng`
   then return `EIO` until an operator repairs the source and the startup tests
   pass again.

## Why QNX

- **Deterministic sampling.** The sampler runs as a periodic `SCHED_FIFO`
  thread at priority 40 with absolute-time wake-ups. A physical ADC must be
  drained on time or samples are lost, and lost samples break the continuity
  of the health tests. The dashboard shows the worst wake-up delay and missed
  periods live, and the "Load every CPU" control lets you check that the
  sampler keeps its period while low-priority threads saturate every core.
- **A driver that is just a process.** `/dev/qrng` is a QNX resource manager in
  user space. If it crashes, the kernel and every other process keep running,
  and the service restarts and reruns its startup tests.
- **A standard device.** Any application gets keys with `open` and `read`.
  Diagnostics and control go through `devctl()`, with control commands
  reserved to callers that opened the device for writing (root by default).

## The demo

Start the daemon with demo controls, open the dashboard, and break the physics:

| Fault | What changes physically | What catches it | Result |
|---|---|---|---|
| Dim the laser to 10 % | less quantum noise | physical model | `DEGRADED`, output rate drops |
| Dim the laser to 0.1 % | almost only classical noise left | physical model, while the NIST estimate still says about 8 bits per sample | `FAILED`, keys refused |
| Freeze the ADC | constant samples | NIST repetition test | `FAILED` within 6 samples |
| Add 50 Hz mains pickup | noise no longer white | whiteness check | `FAILED` |
| Overdrive the amplifier | ADC clips at both ends | NIST proportion test, saturation bound | `FAILED` |
| Load every CPU | low-priority busy loops on all cores | sampler timing readouts | period kept |

The second row is the point of the project: statistical tests alone would keep
issuing keys from a source that has lost almost all of its quantum noise.

## Build

### Host (Linux or macOS), for development and tests

```sh
make
make test
./build/host/qrngd -D -s vacuumseed.seed
# open http://127.0.0.1:8080/
```

### QNX 8.0

Install QNX SDP 8.0 (free non-commercial licence through QNX Everywhere), then
in a terminal where the SDP environment is loaded (`qnxsdp-env.sh` on Linux,
`qnxsdp-env.bat` on Windows):

```sh
make QNX=1 ARCH=x86_64        # or ARCH=aarch64le for a Raspberry Pi 5
```

This builds `build/qnx-x86_64/qrngd`, `qrngctl` and `vs_tests`. Copy them to the
target (a QNX 8.0 virtual machine created with `mkqnximage`, or a Raspberry Pi 5),
then on the target, as root:

```sh
./vs_tests                                   # unit and integration tests on QNX
./qrngd -D -a 0.0.0.0 -s /tmp/vacuumseed.seed &
./qrngctl status
./qrngctl read 32                            # 32 random bytes from /dev/qrng
./qrngctl fault laser 0.001                  # break the physics
./qrngctl read 32                            # read: Input/output error (fail closed)
./qrngctl repair
```

Then open `http://<target-ip>:8080/` from the host.

`qrngd` options: `-p port` (0 disables HTTP), `-a address`, `-D` demo fault
injection, `-s seed file`, `-r replay file`, `-d device path`, `-u uid` to drop
privileges after setup.

## Evidence of QNX use

- `src/vs_resmgr_qnx.c`: the `/dev/qrng` resource manager: `resmgr_attach`,
  `iofunc_func_init`, `iofunc_read_verify`, `iofunc_devctl_default`, a dispatch
  thread pool (`thread_pool_create`), `MsgReply` from the driver's own buffer,
  `EIO` when failed.
- `src/vs_devctl.h` and `tools/qrngctl.c`: the `devctl()` protocol
  (`__DIOF`, `__DIOT`, `__DION`) and its command-line client.
- `src/vs_engine.c`: the periodic `SCHED_FIFO` sampler and the lower-priority
  extractor, `clock_nanosleep` with `TIMER_ABSTIME`, lateness accounting.
- `Makefile`: `make QNX=1` builds with `qcc -Vgcc_ntox86_64` or `-Vgcc_ntoaarch64le`.

## Tests

`make test` runs 71 checks: the fast Toeplitz extractor against a bit-by-bit
reference, linearity and the prefix property; health-test cutoffs against
values computed independently with SciPy (`tools/verify_model.py`); detection
of every fault; fail-closed reads; recovery; statistical sanity of 1 MiB of
output; and refusal of fault injection without demo mode.

`tools/verify_model.py` recomputes the physical min-entropy by brute force over
the classical offset and every ADC bin, independently of the C code.

## Limitations

- The optical front end is simulated. A real QRNG would replace `vs_source.c`
  with a driver for its ADC, built with the QNX Driver Development Kit; the rest
  of the chain is unchanged. The simulation PRNG is never used as output.
- The extractor seed comes from the operating system's random number generator
  at provisioning and is stored with owner-only permissions.
- This is a hackathon project, not a certified product. A real deployment would
  need a full SP 800-90B (or AIS 31) assessment of the physical source.

## Licence

MIT, see `LICENSE`.
