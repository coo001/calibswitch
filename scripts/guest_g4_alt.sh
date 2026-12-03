#!/bin/sh
# Run on the QNX 8.0 guest as root, from the directory holding the binaries.
# G4 alternatives table: the same control loop and the same writer schedule for
# every calibration source. N = 200 updates every 20 ms; K = writer SIGKILLed in
# the middle of update 50, then a restarted writer does 50 more updates.
# usage: sh guest_g4_alt.sh [ticks] [period_us] [modes...]
TICKS=${1:-3000}; PERIOD=${2:-2000}; shift 2 2>/dev/null
MODES=${*:-"baseline tmprename shmmutex shmrobust seqlock calibswitch"}
echo "==== CalibSwitch G4 alternatives on $(uname -a) ticks=$TICKS period_us=$PERIOD ===="
slay -f calibswitchd >/dev/null 2>&1; sleep 1
./calibswitchd -q -u qnxuser &
sleep 2
for M in $MODES; do
  [ $M = calibswitch ] || ./calibtest init $M
  echo "---- $M N: 200 updates, no kill"
  ./calibtest writer $M 200 20000 0 &
  W=$!
  ./ctrlloop $M $TICKS $PERIOD 30
  wait $W
  [ $M = calibswitch ] || ./calibtest init $M
  echo "---- $M K: SIGKILL mid-update 50, restart writer after 1 s for 50 updates"
  ( ./calibtest writer $M 200 20000 50; sleep 1; echo "[script] restarting writer"; ./calibtest writer $M 50 20000 0 ) &
  W=$!
  ./ctrlloop $M $TICKS $PERIOD 30
  wait $W
done
echo "==== end G4 alternatives ===="
