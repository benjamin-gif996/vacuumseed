#!/bin/sh
# VacuumSeed boot check, run on the QNX 8.0 target at startup.
# The local/snippets/post_start.custom of the mkqnximage VM sends its output
# to the serial port, which the hypervisor records in a file on the host.
D=/data/vacuumseed
echo "===== VacuumSeed boot check ====="
date
uname -a
echo "--- unit and integration tests"
$D/vs_tests
echo "vs_tests exit code: $?"
echo "--- start qrngd with demo controls"
$D/qrngd -D -f 5 -a 0.0.0.0 -s $D/vacuumseed.seed &
sleep 4
ls -l /dev/qrng
$D/qrngctl status
echo "--- 32 random bytes from /dev/qrng"
$D/qrngctl read 32
echo "--- fault: laser at 0.1 %"
$D/qrngctl fault laser 0.001
sleep 3
$D/qrngctl status
$D/qrngctl read 32
echo "read exit code: $?"
echo "--- repair"
$D/qrngctl repair
sleep 3
$D/qrngctl status
echo "--- real time under load: two busy loops at the default priority"
(while :; do :; done) &
B1=$!
(while :; do :; done) &
B2=$!
sleep 10
$D/qrngctl status
kill $B1 $B2
echo "--- timing fault: the sampler oversleeps 50 ms, longer than its ADC buffer"
$D/qrngctl fault stall 50
sleep 2
$D/qrngctl status
echo "--- probe: can /dev/qrng feed the QNX random service?"
head -c 64 /dev/qrng > /dev/random && echo "write to /dev/random: ok" || echo "write to /dev/random: refused"
echo "--- system log (slog2)"
slog2info | grep -i vacuumseed | tail -12
echo "--- process"
pidin -p qrngd
echo "--- codelab: /dev/noise (docs/CODELAB.md, step 7)"
$D/noise_rm &
sleep 2
ls -l /dev/noise
head -c 32 /dev/noise | od -An -tx1
$D/noise_rm status
$D/noise_rm freeze
sleep 1
head -c 32 /dev/noise
$D/noise_rm status
echo "--- network"
has_ip() { ifconfig | grep "inet " | grep -v "127.0.0.1" | grep -qv "169.254"; }
N=0
while [ $N -lt 30 ]; do
    has_ip && break
    sleep 2
    N=$((N + 1))
done
if ! has_ip && ifconfig vtnet0 > /dev/null 2>&1; then
    # No DHCP answer (QEMU user networking): use QEMU's default guest address
    ifconfig vtnet0 alias 10.0.2.15 netmask 255.255.255.0
    route add default 10.0.2.2 > /dev/null 2>&1
fi
ifconfig | grep "inet " | grep -v "127.0.0.1"
netstat -an | grep 8080
echo "===== done ====="
