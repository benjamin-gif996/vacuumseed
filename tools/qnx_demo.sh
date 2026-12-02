#!/bin/sh
# VacuumSeed console demo for QNX 8.0: a paced walkthrough of the service,
# made for screen recordings. Run it as root while qrngd runs with -D, for
# example after tools/qnx_boot_check.sh. Every line fits an 80-column console.
# STEP sets the pause after each command, in seconds (default 4).
# SPDX-License-Identifier: MIT
PATH=/data/vacuumseed:$PATH
STEP=${STEP:-4}

say() { echo; echo "# $*"; sleep 1; }
cmd() { echo "$ $1"; sleep 1; eval "$1"; sleep "$STEP"; }

printf '\033[2J\033[H'
echo "VacuumSeed on QNX 8.0: quantum random numbers that fail closed"
cmd "uname -a"

say "The driver is a resource manager: an ordinary process serving /dev/qrng"
cmd "ls -l /dev/qrng"
cmd "qrngctl read 32"

say "Sampler: SCHED_FIFO priority 40, every 2 ms. Extractor: priority 20"
cmd "pidin -p qrngd | head -4"

say "Dim the laser to 0.1 %: almost only classical noise is left"
cmd "qrngctl fault laser 0.001; sleep 2; qrngctl state"
cmd "qrngctl read 32"

say "The QNX system logger records when and why"
cmd "slog2info | grep vacuumseed | tail -1"

say "Repair the source: the startup tests run again"
cmd "qrngctl repair; sleep 1; qrngctl state"

say "Now break the timing: the sampler oversleeps 50 ms, its ADC buffer is 16 ms"
cmd "qrngctl fault stall 50; sleep 0.1; qrngctl state"
cmd "qrngctl state"

say "Keys flow again"
cmd "qrngctl read 32"
echo
echo "# github.com/benjamin-gif996/vacuumseed"
