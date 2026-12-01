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
$D/qrngd -D -a 0.0.0.0 -s $D/vacuumseed.seed &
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
echo "--- system log (slog2)"
slog2info | grep -i vacuumseed | tail -8
echo "--- process"
pidin -p qrngd
echo "--- network"
N=0
while [ $N -lt 30 ]; do
    ifconfig vtnet0 2>/dev/null | grep -q "inet " && break
    sleep 2
    N=$((N + 1))
done
ifconfig vtnet0
netstat -an | grep 8080
echo "===== done ====="
