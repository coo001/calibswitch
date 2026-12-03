#!/bin/sh
# Run on the QNX 8.0 guest as root with calibswitchd already running (guest_g4_alt.sh starts it).
# Seeded random external SIGKILL of a tight-loop writer while a reader checks every pair.
# usage: sh guest_killbench.sh <trials> <reads_per_trial> <seed> [modes...]
T=${1:-1000}; R=${2:-100}; S=${3:-20261202}; shift 3 2>/dev/null
MODES=${*:-"baseline tmprename shmmutex shmrobust seqlock calibswitch"}
echo "==== killbench on $(uname -a) trials=$T reads_per_trial=$R seed=$S ===="
for M in $MODES; do ./calibtest killbench $M $T $R $S; done
echo "==== end killbench ===="
