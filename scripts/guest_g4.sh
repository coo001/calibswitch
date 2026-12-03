#!/bin/sh
# Run on the QNX 8.0 guest as root, from the directory holding the binaries.
# Produces the G4 evidence: control-loop error with mixed pairs (baseline vs
# CalibSwitch), ionotify generation-change pulses, privilege drop, range checks.
# usage: sh guest_g4.sh [ticks] [period_us] [user]
TICKS=${1:-3000}; PERIOD=${2:-2000}; RUSER=${3:-qnxuser}
echo "==== CalibSwitch G4 on $(uname -a) ===="
slay -f calibswitchd >/dev/null 2>&1; sleep 1
echo "---- A. start daemon as root, register path, then drop to $RUSER"
./calibswitchd -q -u $RUSER &
sleep 2
ls -l /dev/calibswitch; pidin -p calibswitchd -F "%a %N uid=%U" 2>/dev/null || pidin -p calibswitchd
cat /dev/calibswitch
echo "---- B. out-of-range values are refused, current generation unchanged"
./calibtest commit 15000 0;  echo "exit=$?"
./calibtest commit 0 250000; echo "exit=$?"
cat /dev/calibswitch
echo "---- C1. control loop, baseline two files, writer runs 200 updates"
./calibtest init-baseline
./calibtest writer baseline 200 20000 0 &
W=$!
./ctrlloop baseline $TICKS $PERIOD 30
wait $W
echo "---- C2. control loop, baseline two files, writer SIGKILLed mid-update at update 50"
./calibtest init-baseline
./calibtest writer baseline 200 20000 50 &
W=$!
./ctrlloop baseline $TICKS $PERIOD 30
wait $W
echo "---- D1. control loop, CalibSwitch per-open snapshot, writer runs 200 commits"
./calibtest writer calibswitch 200 20000 0 &
W=$!
./ctrlloop calibswitch $TICKS $PERIOD 30
wait $W
echo "---- D2. control loop, CalibSwitch, writer SIGKILLed after stage at commit 50"
./calibtest writer calibswitch 200 20000 50 &
W=$!
./ctrlloop calibswitch $TICKS $PERIOD 30
wait $W
cat /dev/calibswitch
echo "---- E. control loop, CalibSwitch + ionotify (fd kept open, re-open only on pulse)"
./calibtest writer calibswitch 200 20000 0 &
W=$!
./ctrlloop notify $TICKS $PERIOD 30
wait $W
cat /dev/calibswitch
echo "---- F. daemon still serving after privilege drop"
pidin -p calibswitchd -F "%a %N uid=%U" 2>/dev/null
echo "==== end G4 ===="
